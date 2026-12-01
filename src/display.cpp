#include "display.h"

#include <Preferences.h>
#include <TFT_eSPI.h>
#include <WiFi.h>

#include <cstdio>
#include <cstring>

#include "blocklist.h"
#include "config.h"
#include "dns_server.h"

// ===================== T-Embed CC1101 pin / bus checks ======================
// TFT_eSPI on ESP32-S3 uses a direct-register fast path. Its SPI_PORT value
// must select SPI3 (HSPI) or SPI2 (FSPI); if it resolves to FSPI=0 without the
// port flag, REG_SPI_BASE() becomes 0 and the first drawing call writes to
// address 0x10 (StoreProhibited bootloop). Catch that at compile time.
#if defined(CONFIG_IDF_TARGET_ESP32S3)
  #if defined(USE_HSPI_PORT)
    static_assert(SPI_PORT == 3, "TFT_eSPI must target SPI3 (HSPI) on ESP32-S3");
  #elif defined(USE_FSPI_PORT)
    static_assert(SPI_PORT == 2, "TFT_eSPI must target SPI2 (FSPI) on ESP32-S3");
  #else
    #error "TFT_eSPI: define USE_HSPI_PORT=1 for the T-Embed CC1101 (ESP32-S3)"
  #endif
  static_assert(SPI_CMD_REG(SPI_PORT) != 0, "TFT_eSPI SPI register base is 0");
#endif

// Keep the compiler flags and config.h in sync with the CC1101 board.
static_assert(TFT_MOSI == 9, "T-Embed CC1101: TFT MOSI must be GPIO9");
static_assert(TFT_MISO == 10, "T-Embed CC1101: TFT MISO must be GPIO10");
static_assert(TFT_SCLK == 11, "T-Embed CC1101: TFT SCLK must be GPIO11");
static_assert(TFT_CS == 41, "T-Embed CC1101: TFT CS must be GPIO41");
static_assert(TFT_DC == 16, "T-Embed CC1101: TFT DC must be GPIO16");
static_assert(TFT_RST == -1, "T-Embed CC1101: TFT RST is not wired (-1)");
static_assert(TFT_BL == LCD_BACKLIGHT_PIN, "TFT_BL must match LCD_BACKLIGHT_PIN");
static_assert(LCD_POWER_PIN == 15, "T-Embed CC1101: PWR_EN must be GPIO15");
static_assert(LCD_BACKLIGHT_PIN == 21, "T-Embed CC1101: TFT_BL must be GPIO21");
static_assert(LCD_POWER_PIN != LCD_BACKLIGHT_PIN,
              "PWR_EN and TFT backlight must use different GPIOs");

namespace display {
namespace {

// ----------------------------- Constants -----------------------------------
constexpr uint8_t kLedcChannel = 7;
constexpr uint8_t kPageCount = 3;
constexpr uint8_t kMaxFields = 48;

constexpr uint16_t kBg = TFT_BLACK;
constexpr uint16_t kText = TFT_WHITE;
constexpr uint16_t kDim = TFT_LIGHTGREY;
constexpr uint16_t kAccent = TFT_CYAN;
constexpr uint16_t kOn = TFT_GREEN;
constexpr uint16_t kOff = TFT_RED;
constexpr uint16_t kSection = TFT_CYAN;

// ------------------------------ State --------------------------------------
struct Field {
  int16_t x;
  int16_t y;
  int16_t w;
  int16_t h;
  uint16_t color;
  uint8_t font;
  uint8_t align;  // 0 = left, 1 = center, 2 = right
};

TFT_eSPI g_tft;
Preferences g_prefs;

bool g_ready = false;
bool g_fullRedraw = true;
uint8_t g_page = 0;
uint8_t g_brightness = DISPLAY_BRIGHTNESS_DEFAULT;
uint8_t g_shownBrightness = 255;
uint32_t g_lastTick = 0;
const char *g_startupMessage = nullptr;
char g_startupCopy[80] = {0};

bool g_brightnessMode = false;
uint32_t g_brightnessModeUntil = 0;

Field g_fields[kMaxFields];
String g_values[kMaxFields];
String g_shown[kMaxFields];
uint8_t g_fieldCount = 0;

// ------------------------------ Helpers ------------------------------------
void applyBrightness() {
  const uint8_t duty = (uint8_t)(((uint16_t)g_brightness * 255U) / 100U);
  ledcWrite(kLedcChannel, duty);
}

void saveBrightness() {
  g_prefs.putUChar("bright", g_brightness);
}

String formatUptime(uint32_t seconds) {
  const uint32_t days = seconds / 86400UL;
  const uint32_t hours = (seconds % 86400UL) / 3600UL;
  const uint32_t minutes = (seconds % 3600UL) / 60UL;
  const uint32_t secs = seconds % 60UL;
  char buf[40];
  if (days > 0) {
    snprintf(buf, sizeof(buf), "%lud %02lu:%02lu:%02lu", (unsigned long)days,
             (unsigned long)hours, (unsigned long)minutes, (unsigned long)secs);
  } else if (hours > 0) {
    snprintf(buf, sizeof(buf), "%lu:%02lu:%02lu", (unsigned long)hours,
             (unsigned long)minutes, (unsigned long)secs);
  } else {
    snprintf(buf, sizeof(buf), "%lu:%02lu", (unsigned long)minutes, (unsigned long)secs);
  }
  return String(buf);
}

String formatAge(uint32_t ageSec) {
  char buf[32];
  if (ageSec < 60UL) {
    snprintf(buf, sizeof(buf), "%lus ago", (unsigned long)ageSec);
  } else if (ageSec < 3600UL) {
    snprintf(buf, sizeof(buf), "%lum ago", (unsigned long)(ageSec / 60UL));
  } else if (ageSec < 86400UL) {
    snprintf(buf, sizeof(buf), "%luh ago", (unsigned long)(ageSec / 3600UL));
  } else {
    snprintf(buf, sizeof(buf), "%lud ago", (unsigned long)(ageSec / 86400UL));
  }
  return String(buf);
}

String formatBytes(size_t bytes) {
  char buf[32];
  if (bytes >= 1024UL * 1024UL) {
    snprintf(buf, sizeof(buf), "%lu.%lu MB", (unsigned long)(bytes / (1024UL * 1024UL)),
             (unsigned long)((bytes % (1024UL * 1024UL)) / (1024UL * 102UL)));
  } else if (bytes >= 1024UL) {
    snprintf(buf, sizeof(buf), "%lu KB", (unsigned long)(bytes / 1024UL));
  } else {
    snprintf(buf, sizeof(buf), "%lu B", (unsigned long)bytes);
  }
  return buf;
}

String truncate(const String &text, size_t maxChars) {
  if (text.length() <= maxChars) {
    return text;
  }
  if (maxChars <= 2) {
    return text.substring(0, maxChars);
  }
  return text.substring(0, maxChars - 2) + "..";
}

// Built-in TFT_eSPI fonts are ASCII-only; replace non-printable and UTF-8
// bytes (e.g. a Cyrillic SSID) so the screen does not show random glyphs.
String asciiOnly(const String &text) {
  String out;
  out.reserve(text.length());
  for (size_t i = 0; i < text.length(); ++i) {
    const unsigned char c = (unsigned char)text[i];
    out += (c >= 0x20 && c < 0x7F) ? (char)c : '?';
  }
  return out;
}

String blocklistStateText() {
  switch (blocklist::state()) {
    case blocklist::State::Ready:
      return "ready";
    case blocklist::State::Loading:
      return "loading";
    case blocklist::State::Error:
      return "error";
    default:
      return "idle";
  }
}

// ------------------------------ Fields -------------------------------------
void resetFields() { g_fieldCount = 0; }

void addField(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t color, uint8_t font,
              uint8_t align, const String &value) {
  if (g_fieldCount >= kMaxFields) {
    return;
  }
  Field &field = g_fields[g_fieldCount];
  field.x = x;
  field.y = y;
  field.w = w;
  field.h = h;
  field.color = color;
  field.font = font;
  field.align = align;
  g_values[g_fieldCount] = value;
  ++g_fieldCount;
}

void drawField(const Field &field, const String &text) {
  g_tft.fillRect(field.x, field.y, field.w, field.h, kBg);
  g_tft.setTextColor(field.color, kBg);
  g_tft.setTextDatum((field.align == 0) ? ML_DATUM
                                       : ((field.align == 1) ? MC_DATUM : MR_DATUM));
  int16_t x = field.x;
  if (field.align == 1) {
    x = field.x + field.w / 2;
  } else if (field.align == 2) {
    x = field.x + field.w;
  }
  g_tft.drawString(text, x, field.y + field.h / 2, field.font);
}

void renderFields(bool force) {
  for (uint8_t i = 0; i < g_fieldCount; ++i) {
    if (force || g_values[i] != g_shown[i]) {
      drawField(g_fields[i], g_values[i]);
      g_shown[i] = g_values[i];
    }
  }
}

void clearShown() {
  for (uint8_t i = 0; i < kMaxFields; ++i) {
    g_shown[i] = String("\x01");
  }
}

Field g_prevFields[kMaxFields];
uint8_t g_prevFieldCount = 0;
bool g_prevValid = false;

bool layoutChanged() {
  if (!g_prevValid || g_prevFieldCount != g_fieldCount) {
    return true;
  }
  for (uint8_t i = 0; i < g_fieldCount; ++i) {
    const Field &a = g_fields[i];
    const Field &b = g_prevFields[i];
    if (a.x != b.x || a.y != b.y || a.w != b.w || a.h != b.h || a.font != b.font ||
        a.align != b.align) {
      return true;
    }
  }
  return false;
}

void rememberLayout() {
  for (uint8_t i = 0; i < g_fieldCount; ++i) {
    g_prevFields[i] = g_fields[i];
  }
  g_prevFieldCount = g_fieldCount;
  g_prevValid = true;
}

void drawHeaderLine() { g_tft.drawFastHLine(0, 24, DISPLAY_WIDTH, TFT_DARKGREY); }

void addHeader(const char *pageLabel) {
  addField(4, 2, 118, 20, kText, 2, 0, "DNS AdBlocker");
  addField(124, 2, 42, 20, kAccent, 2, 2, pageLabel);
}

void addFooter(const char *pageLabel) {
  addField(4, 300, 162, 10, TFT_DARKGREY, 1, 0, "ROTATE: PAGE");
  addField(4, 310, 162, 9, TFT_DARKGREY, 1, 0, "CLICK: BLOCK  HOLD: LIGHT");
  (void)pageLabel;
}

uint8_t counterFont(const String &value) {
  // Font 6 is much taller but only fits ~6 digits in 162 px.
  return (value.length() <= 6) ? 6 : 4;
}

// --------------------------- Page: statistics ------------------------------
void buildStatsPage() {
  resetFields();
  addHeader("1/3");

  const bool blocking = dns_server::blockingEnabled();
  const uint32_t total = (uint32_t)dns_server::stats().totalQueries;
  const uint32_t blocked = (uint32_t)dns_server::stats().blockedQueries;
  const uint32_t permille = (total > 0) ? (uint32_t)(((uint64_t)blocked * 1000ULL) / total) : 0;

  char rateText[16];
  snprintf(rateText, sizeof(rateText), "%lu.%lu%%", (unsigned long)(permille / 10UL),
           (unsigned long)(permille % 10UL));

  dns_server::RecentBlocked recent[1];
  const uint8_t recentCount = dns_server::recentBlocked(recent, 1);

  addField(4, 28, 162, 22, blocking ? kOn : kOff, 2, 0,
           blocking ? "BLOCKING ON" : "BLOCKING OFF");
  addField(4, 52, 162, 18, kText, 2, 0, "IP " + WiFi.localIP().toString());

  addField(4, 74, 162, 14, kDim, 1, 0, "TOTAL QUERIES");
  const String totalText = String(total);
  addField(4, 88, 162, 52, kText, counterFont(totalText), 1, totalText);

  addField(4, 142, 162, 14, kDim, 1, 0, "BLOCKED");
  const String blockedText = String(blocked);
  addField(4, 156, 162, 52, kOn, counterFont(blockedText), 1, blockedText);

  addField(4, 210, 162, 14, kDim, 1, 0, "BLOCK RATE");
  addField(4, 224, 162, 30, kAccent, 4, 1, rateText);

  addField(4, 258, 162, 14, kDim, 1, 0, "LAST BLOCKED");
  if (recentCount > 0) {
    addField(4, 272, 162, 12, kText, 1, 0, truncate(String(recent[0].domain), 27));
    addField(4, 285, 162, 12, kDim, 1, 0, formatAge(recent[0].ageSec));
  } else {
    addField(4, 272, 162, 12, kDim, 1, 0, "none yet");
  }

  addFooter("1/3");
}

// --------------------------- Page: recent list -----------------------------
void buildRecentPage() {
  resetFields();
  addHeader("2/3");
  addField(4, 28, 162, 14, kDim, 1, 0, "RECENTLY BLOCKED");

  dns_server::RecentBlocked recent[RECENT_BLOCKED_MAX];
  const uint8_t count = dns_server::recentBlocked(recent, RECENT_BLOCKED_MAX);

  if (count == 0) {
    addField(4, 150, 162, 20, kDim, 2, 1, "No blocked domains yet");
  } else {
    for (uint8_t i = 0; i < count; ++i) {
      const int16_t y = 44 + i * 26;
      addField(4, y, 118, 20, kText, 1, 0, truncate(String(recent[i].domain), 19));
      addField(124, y, 42, 20, kDim, 1, 2, formatAge(recent[i].ageSec));
    }
  }

  addFooter("2/3");
}

// --------------------------- Page: system -----------------------------------
void buildSystemPage() {
  resetFields();
  addHeader("3/3");

  const uint32_t uptimeSec = millis() / 1000UL;
  const size_t heapFree = ESP.getFreeHeap();
  const size_t psramFree = blocklist::psramFree();
  const size_t psramTotal = blocklist::psramTotal();

  addField(4, 28, 162, 16, kSection, 2, 0, "WI-FI");
  addField(4, 46, 162, 12, kDim, 1, 0,
           "SSID: " + truncate(asciiOnly(WiFi.SSID()), 20));
  addField(4, 60, 162, 12, kDim, 1, 0, "IP:   " + WiFi.localIP().toString());
  addField(4, 74, 162, 12, kDim, 1, 0,
           "RSSI: " + String(WiFi.RSSI()) + " dBm");

  addField(4, 94, 162, 16, kSection, 2, 0, "SYSTEM");
  addField(4, 112, 162, 12, kDim, 1, 0, "UPTIME: " + formatUptime(uptimeSec));
  addField(4, 126, 162, 12, kDim, 1, 0, "HEAP:   " + formatBytes(heapFree) + " free");
  addField(4, 140, 162, 12, kDim, 1, 0, "PSRAM:  " + formatBytes(psramFree) + " free");

  addField(4, 160, 162, 16, kSection, 2, 0, "BLOCKLIST");
  addField(4, 178, 162, 12, kDim, 1, 0,
           "DOMAINS: " + String((unsigned long)blocklist::size()));
  addField(4, 192, 162, 12, kDim, 1, 0,
           "SET RAM: " + formatBytes(blocklist::bytesUsed()));
  addField(4, 206, 162, 12, kDim, 1, 0,
           "LINES:   " + String((unsigned long)blocklist::loadedLines()) + " (" +
               String((unsigned long)blocklist::skippedLines()) + " bad)");
  addField(4, 220, 162, 12, kDim, 1, 0,
           "STATE:   " + blocklistStateText() +
               (blocklist::fileFound() ? "" : " (no file)"));

  addField(4, 240, 162, 16, kSection, 2, 0, "DNS");
  addField(4, 258, 162, 12, kDim, 1, 0,
           "PENDING: " + String((unsigned)dns_server::pendingCount()) +
               "  FAILED: " + String((unsigned long)dns_server::stats().failedResponses));

  addFooter("3/3");
}

void buildCurrentPage() {
  switch (g_page) {
    case 1:
      buildRecentPage();
      break;
    case 2:
      buildSystemPage();
      break;
    default:
      buildStatsPage();
      break;
  }
}

// --------------------------- Boot screen -----------------------------------
void buildStartupScreen() {
  resetFields();
  addField(4, 46, 162, 22, kText, 2, 1, "DNS AdBlocker");
  addField(4, 72, 162, 14, kAccent, 2, 1, "LilyGO T-Embed");
  addField(4, 120, 162, 16, kText, 2, 1, g_startupCopy);
  if (blocklist::state() == blocklist::State::Loading) {
    addField(4, 142, 162, 14, kDim, 1, 1,
             "blocklist: " + String((unsigned long)blocklist::loadedLines()) + " lines");
  }
  addField(4, 300, 162, 10, TFT_DARKGREY, 1, 1, FW_VERSION);
}

// --------------------------- Brightness screen -----------------------------
void buildBrightnessScreen() {
  resetFields();
  addField(4, 70, 162, 22, kText, 2, 1, "BRIGHTNESS");
  // Font 4 is used here because font 6 has no '%' glyph.
  addField(4, 100, 162, 40, kAccent, 4, 1, String(g_brightness) + "%");

  // Bar: outline + filled part.
  g_tft.fillRect(4, 176, 162, 20, kBg);
  g_tft.drawRect(20, 176, 130, 20, kDim);
  const int filled = (int)((g_brightness * 126L) / 100L);
  if (filled > 0) {
    g_tft.fillRect(22, 178, filled, 16, kOn);
  }
  addField(4, 220, 162, 14, kDim, 1, 1, "ROTATE TO CHANGE");
  addField(4, 240, 162, 14, kDim, 1, 1, "CLICK TO EXIT");
}

// -------------------------- Page switching ---------------------------------
void requestFullRedraw() {
  g_fullRedraw = true;
  clearShown();
}

}  // namespace

// ------------------------------ Public API ---------------------------------
bool begin() {
  // T-Embed CC1101: switch on the 3.3 V peripheral rail first (LCD, backlight
  // driver, CC1101, PN532). Digital HIGH only, no PWM on this pin.
  pinMode(LCD_POWER_PIN, OUTPUT);
  digitalWrite(LCD_POWER_PIN, HIGH);
  delay(20);

  g_prefs.begin("adblocker", false);
  g_brightness = g_prefs.getUChar("bright", DISPLAY_BRIGHTNESS_DEFAULT);
  if (g_brightness < DISPLAY_BRIGHTNESS_MIN) {
    g_brightness = DISPLAY_BRIGHTNESS_MIN;
  } else if (g_brightness > 100) {
    g_brightness = 100;
  }

  // Explicitly bring up the TFT SPI bus with the CC1101 pinout *before* any
  // TFT_eSPI call. init() also calls spi.begin(), but this makes the bus state
  // deterministic and prevents transfers reaching an uninitialised SPIClass.
  SPIClass &tftBus = TFT_eSPI::getSPIinstance();
  tftBus.begin(TFT_SCLK, TFT_MISO, TFT_MOSI, -1);

  // Only after the display controller is initialised may anything be drawn.
  g_tft.init();
  g_tft.setRotation(0);
  g_tft.fillScreen(kBg);
  g_tft.setTextWrap(false);
  g_tft.setTextColor(kText, kBg);

  setup_t tftSetup;
  g_tft.getSetup(tftSetup);
  Serial.printf("[TFT] ST7789 %dx%d, SPI_PORT=%u MOSI=%d MISO=%d SCLK=%d CS=%d DC=%d RST=%d BL=%d\n",
                (int)tftSetup.tft_width, (int)tftSetup.tft_height,
                (unsigned)SPI_PORT, (int)tftSetup.pin_tft_mosi,
                (int)tftSetup.pin_tft_miso, (int)tftSetup.pin_tft_clk,
                (int)tftSetup.pin_tft_cs, (int)tftSetup.pin_tft_dc,
                (int)tftSetup.pin_tft_rst, (int)tftSetup.pin_tft_led);
  Serial.printf("[TFT] PWR_EN GPIO%d = digital HIGH, backlight PWM on GPIO%d\n",
                LCD_POWER_PIN, LCD_BACKLIGHT_PIN);

  // Backlight dimming; TFT_eSPI already switched the pin on full brightness.
  ledcSetup(kLedcChannel, 5000, 8);
  ledcAttachPin(LCD_BACKLIGHT_PIN, kLedcChannel);
  applyBrightness();

  g_ready = true;
  requestFullRedraw();
  return true;
}

void tick() {
  if (!g_ready) {
    return;
  }
  const uint32_t now = millis();
  if (!g_fullRedraw && (uint32_t)(now - g_lastTick) < DISPLAY_REFRESH_MIN_MS) {
    return;
  }
  g_lastTick = now;

  if (g_brightnessMode) {
    if ((int32_t)(now - g_brightnessModeUntil) >= 0) {
      exitBrightnessMode();
    } else if (g_fullRedraw || g_brightness != g_shownBrightness) {
      g_tft.fillScreen(kBg);
      g_fullRedraw = false;
      buildBrightnessScreen();
      renderFields(true);
      g_shownBrightness = g_brightness;
    }
    return;
  }

  if (g_startupMessage != nullptr) {
    const bool messageChanged = strncmp(g_startupCopy, g_startupMessage,
                                        sizeof(g_startupCopy) - 1) != 0;
    if (messageChanged) {
      strncpy(g_startupCopy, g_startupMessage, sizeof(g_startupCopy) - 1);
      g_startupCopy[sizeof(g_startupCopy) - 1] = '\0';
      requestFullRedraw();
    }
    buildStartupScreen();
    if (g_fullRedraw || layoutChanged()) {
      g_tft.fillScreen(kBg);
      renderFields(true);
      rememberLayout();
      g_fullRedraw = false;
    } else {
      renderFields(false);
    }
    return;
  }

  buildCurrentPage();
  if (g_fullRedraw || layoutChanged()) {
    g_tft.fillScreen(kBg);
    drawHeaderLine();
    renderFields(true);
    rememberLayout();
    g_fullRedraw = false;
  } else {
    renderFields(false);
  }
}

void setPage(uint8_t page) {
  if (page >= kPageCount || page == g_page) {
    return;
  }
  g_page = page;
  requestFullRedraw();
}

uint8_t page() { return g_page; }

void nextPage() { setPage((uint8_t)((g_page + 1) % kPageCount)); }

void prevPage() { setPage((uint8_t)((g_page + kPageCount - 1) % kPageCount)); }

void setStartupMessage(const char *message) {
  // Never touch the panel before display::begin() has initialised it.
  if (!g_ready) {
    return;
  }
  g_startupMessage = message;
  if (message == nullptr) {
    requestFullRedraw();
  }
}

bool brightnessMode() { return g_brightnessMode; }

void enterBrightnessMode() {
  g_brightnessMode = true;
  g_brightnessModeUntil = millis() + BRIGHTNESS_MODE_TIMEOUT_MS;
  requestFullRedraw();
}

void exitBrightnessMode() {
  if (!g_brightnessMode) {
    return;
  }
  g_brightnessMode = false;
  saveBrightness();
  requestFullRedraw();
}

void adjustBrightness(int deltaPercentStep) {
  int next = (int)g_brightness + deltaPercentStep;
  if (next < DISPLAY_BRIGHTNESS_MIN) {
    next = DISPLAY_BRIGHTNESS_MIN;
  } else if (next > 100) {
    next = 100;
  }
  g_brightness = (uint8_t)next;
  g_brightnessModeUntil = millis() + BRIGHTNESS_MODE_TIMEOUT_MS;
  applyBrightness();
}

uint8_t brightness() { return g_brightness; }

}  // namespace display
