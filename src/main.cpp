#include <Arduino.h>
#include <LittleFS.h>
#include <WiFi.h>

#include "blocklist.h"
#include "config.h"
#include "display.h"
#include "dns_server.h"
#include "input.h"
#include "web_ui.h"

namespace {

bool g_servicesStarted = false;
bool g_wasConnected = false;
bool g_everConnected = false;
uint32_t g_lastWifiAttemptMs = 0;
uint32_t g_lastServiceAttemptMs = 0;
uint32_t g_lastStatsLogMs = 0;

void printBanner() {
  Serial.println();
  Serial.println("==============================================================");
  Serial.println("  DNS AdBlocker — LilyGO T-Embed CC1101 (ESP32-S3)");
  Serial.printf("  Firmware: %s\n", FW_VERSION);
  Serial.println("  Stage 2: ST7789 dashboard + encoder + PSRAM blocklist");
  Serial.printf("  Chip: %s rev%d, cores: %d, CPU: %lu MHz\n", ESP.getChipModel(),
                (int)ESP.getChipRevision(), (int)ESP.getChipCores(),
                (unsigned long)ESP.getCpuFreqMHz());
  Serial.printf("  Flash: %lu MB, PSRAM: %lu MB, free heap: %lu bytes\n",
                (unsigned long)(ESP.getFlashChipSize() / (1024UL * 1024UL)),
                (unsigned long)(ESP.getPsramSize() / (1024UL * 1024UL)),
                (unsigned long)ESP.getFreeHeap());
  Serial.printf("  TFT: ST7789 %dx%d MOSI=%d MISO=%d SCLK=%d CS=%d DC=%d RST=%d BL=%d\n",
                DISPLAY_WIDTH, DISPLAY_HEIGHT, TFT_MOSI, TFT_MISO, TFT_SCLK, TFT_CS,
                TFT_DC, TFT_RST, TFT_BL);
  Serial.printf("  Encoder: A=%d B=%d button=%d | PWR_EN GPIO%d (digital HIGH)\n",
                ENCODER_PIN_A, ENCODER_PIN_B, ENCODER_BUTTON_PIN, LCD_POWER_PIN);
  Serial.println("==============================================================");
}

bool connectWifi(uint32_t timeoutMs) {
  WiFi.persistent(false);
  WiFi.setAutoReconnect(true);
  WiFi.mode(WIFI_STA);
  WiFi.setHostname(WIFI_HOSTNAME);
  WiFi.setSleep(false);  // lower DNS latency; the device is mains-powered

  if (USE_STATIC_IP) {
    IPAddress ip, gateway, subnet, dns1, dns2;
    if (!ip.fromString(STATIC_IP) || !gateway.fromString(STATIC_GATEWAY) ||
        !subnet.fromString(STATIC_SUBNET)) {
      Serial.println("[WiFi] Invalid static network settings in include/config.h");
      return false;
    }
    dns1.fromString(STATIC_DNS1);
    dns2.fromString(STATIC_DNS2);
    if (!WiFi.config(ip, gateway, subnet, dns1, dns2)) {
      Serial.println("[WiFi] WiFi.config() failed, continuing with DHCP");
    }
    Serial.printf("[WiFi] Static IP: %s\n", STATIC_IP);
  } else {
    Serial.println("[WiFi] Network settings: DHCP");
  }

  Serial.printf("[WiFi] Connecting to \"%s\"", WIFI_SSID);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  const uint32_t start = millis();
  while (WiFi.status() != WL_CONNECTED) {
    if ((uint32_t)(millis() - start) >= timeoutMs) {
      Serial.println();
      Serial.printf("[WiFi] Connection timeout after %lu ms\n", (unsigned long)timeoutMs);
      return false;
    }
    display::tick();
    delay(50);
    Serial.print('.');
  }
  Serial.println();
  return true;
}

void printNetworkInfo() {
  Serial.println();
  Serial.println("[WiFi] Connected");
  Serial.printf("       IP:      %s\n", WiFi.localIP().toString().c_str());
  Serial.printf("       Gateway: %s\n", WiFi.gatewayIP().toString().c_str());
  Serial.printf("       Subnet:  %s\n", WiFi.subnetMask().toString().c_str());
  Serial.printf("       SSID:    %s\n", WiFi.SSID().c_str());
  Serial.printf("       RSSI:    %d dBm, channel %d\n", WiFi.RSSI(), WiFi.channel());
  Serial.printf("       MAC:     %s\n", WiFi.macAddress().c_str());
}

bool startServices() {
  if (g_servicesStarted) {
    return true;
  }

  if (!dns_server::begin()) {
    Serial.println("[MAIN] DNS server failed to start, retrying...");
    display::setStartupMessage("DNS start failed");
    return false;
  }
  if (!web_ui::begin()) {
    Serial.println("[MAIN] Web UI task failed to start; DNS keeps working");
  }

  g_servicesStarted = true;
  g_lastStatsLogMs = millis();
  display::setStartupMessage(nullptr);

  const String ip = WiFi.localIP().toString();
  Serial.println();
  Serial.println("--------------------------------------------------------------");
  Serial.printf("[MAIN] Ready: DNS server on %s:53, web UI at http://%s/\n", ip.c_str(),
                ip.c_str());
  Serial.printf("[MAIN] Blocking: %s, blocklist: %u domain(s) in PSRAM\n",
                dns_server::blockingEnabled() ? "ON" : "OFF",
                (unsigned)blocklist::size());
  Serial.printf("[MAIN] Set %s as the DNS server in your router or on a device.\n",
                ip.c_str());
  Serial.println("--------------------------------------------------------------");
  Serial.println();
  return true;
}

void retryWifi() {
  Serial.println("[WiFi] Reconnecting...");
  if (g_everConnected) {
    WiFi.reconnect();
  } else {
    WiFi.disconnect();
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  }
}

void handleInput() {
  const input::Event event = input::poll();

  if (event.rotate != 0) {
    if (display::brightnessMode()) {
      display::adjustBrightness((int)event.rotate * DISPLAY_BRIGHTNESS_STEP);
    } else if (event.rotate > 0) {
      display::nextPage();
    } else {
      display::prevPage();
    }
  }

  if (event.longPress) {
    display::enterBrightnessMode();
    Serial.printf("[INPUT] Brightness mode: %u%%\n", (unsigned)display::brightness());
  }

  if (event.shortPress) {
    if (display::brightnessMode()) {
      display::exitBrightnessMode();
      Serial.printf("[INPUT] Brightness saved: %u%%\n", (unsigned)display::brightness());
    } else {
      const bool enabled = !dns_server::blockingEnabled();
      dns_server::setBlockingEnabled(enabled);
      Serial.printf("[INPUT] Blocking %s\n", enabled ? "enabled" : "disabled");
    }
  }
}

void logStatsIfDue() {
  const uint32_t now = millis();
  if ((uint32_t)(now - g_lastStatsLogMs) < STATS_LOG_INTERVAL_MS) {
    return;
  }
  g_lastStatsLogMs = now;

  const dns_server::Stats &stats = dns_server::stats();
  Serial.printf(
      "[STATS] queries=%lu blocked=%lu forwarded=%lu failed=%lu dropped=%lu | "
      "blocklist=%u (PSRAM %lu KB) | pending=%u | heap=%lu | psram_free=%lu\n",
      (unsigned long)stats.totalQueries, (unsigned long)stats.blockedQueries,
      (unsigned long)stats.forwardedQueries, (unsigned long)stats.failedResponses,
      (unsigned long)stats.droppedPackets, (unsigned)blocklist::size(),
      (unsigned long)(blocklist::bytesUsed() / 1024UL),
      (unsigned)dns_server::pendingCount(), (unsigned long)ESP.getFreeHeap(),
      (unsigned long)blocklist::psramFree());
}

}  // namespace

void setup() {
  // T-Embed CC1101: switch on the 3.3 V peripheral rail as early as possible.
  // GPIO15 is a load-switch enable and must stay a plain digital HIGH.
  pinMode(LCD_POWER_PIN, OUTPUT);
  digitalWrite(LCD_POWER_PIN, HIGH);

  Serial.begin(SERIAL_BAUD);
  const uint32_t serialStart = millis();
  while (!Serial && (uint32_t)(millis() - serialStart) < 1500) {
    delay(10);
  }
  delay(150);

  printBanner();

  // The display must be fully initialised (SPI bus + controller) before any
  // startup message or dashboard update can reach the panel.
  if (!display::begin()) {
    Serial.println("[TFT] Display init failed, dashboard disabled");
  }
  input::begin();
  display::setStartupMessage("Loading blocklist");
  display::tick();

  if (!LittleFS.begin(true)) {
    Serial.println("[FS] LittleFS mount failed; blocklist is unavailable");
  } else {
    Serial.printf("[FS] LittleFS mounted: %lu/%lu KB used\n",
                  (unsigned long)(LittleFS.usedBytes() / 1024UL),
                  (unsigned long)(LittleFS.totalBytes() / 1024UL));
    // Recover from an upload interrupted at the rename step.
    if (LittleFS.exists(BLOCKLIST_TMP_PATH)) {
      if (LittleFS.exists(BLOCKLIST_PATH)) {
        LittleFS.remove(BLOCKLIST_TMP_PATH);
      } else {
        LittleFS.rename(BLOCKLIST_TMP_PATH, BLOCKLIST_PATH);
      }
    }
  }

  const uint32_t loadStart = millis();
  if (!blocklist::begin(BLOCKLIST_PATH)) {
    Serial.printf("[BLOCKLIST] Not loaded: %s\n", blocklist::lastError());
  } else {
    Serial.printf("[BLOCKLIST] Ready in %lu ms, %u domains, %lu bytes of PSRAM\n",
                  (unsigned long)(millis() - loadStart), (unsigned)blocklist::size(),
                  (unsigned long)blocklist::bytesUsed());
  }

  display::setStartupMessage("Connecting to Wi-Fi");
  display::tick();

  g_lastWifiAttemptMs = millis();
  g_lastServiceAttemptMs = millis();

  if (connectWifi(WIFI_CONNECT_TIMEOUT_MS)) {
    g_everConnected = true;
    g_wasConnected = true;
    printNetworkInfo();
    startServices();
  } else {
    Serial.println("[WiFi] Will retry in the main loop; check credentials in include/config.h");
    display::setStartupMessage("Wi-Fi: retrying");
  }
}

void loop() {
  // Install a blocklist produced by a web upload (the HTTP task built it).
  blocklist::process();

  handleInput();
  display::tick();

  if (WiFi.status() == WL_CONNECTED) {
    if (!g_wasConnected) {
      g_wasConnected = true;
      g_everConnected = true;
      printNetworkInfo();
      if (g_servicesStarted) {
        Serial.println("[WiFi] Connection restored");
        display::setStartupMessage(nullptr);
      } else {
        g_lastServiceAttemptMs = millis() - 5000UL;
      }
    }

    if (!g_servicesStarted) {
      if ((uint32_t)(millis() - g_lastServiceAttemptMs) >= 5000UL) {
        g_lastServiceAttemptMs = millis();
        startServices();
      }
    } else {
      dns_server::loop();
      logStatsIfDue();
    }
  } else {
    if (g_wasConnected) {
      g_wasConnected = false;
      g_lastWifiAttemptMs = millis();
      Serial.println("[WiFi] Connection lost; waiting for reconnect...");
      display::setStartupMessage("Wi-Fi reconnecting");
    }
    if ((uint32_t)(millis() - g_lastWifiAttemptMs) >= WIFI_RETRY_DELAY_MS) {
      g_lastWifiAttemptMs = millis();
      retryWifi();
    }
    delay(10);
  }

  delay(1);
}
