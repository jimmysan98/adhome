#include "web_ui.h"

#include <LittleFS.h>
#include <WebServer.h>
#include <WiFi.h>

#include <cstdio>
#include <cstring>

#include "blocklist.h"
#include "config.h"
#include "display.h"
#include "dns_server.h"

namespace web_ui {
namespace {

WebServer g_server(WEB_PORT);
bool g_started = false;

// --------------------------- Upload state ----------------------------------
File g_uploadFile;
bool g_uploadFileOpen = false;
bool g_uploadError = false;
size_t g_uploadBytes = 0;
size_t g_uploadCapacity = 0;
char g_uploadMessage[128] = {0};

const char kStyle[] =
    "<style>"
    ":root{color-scheme:dark}"
    "*{box-sizing:border-box}"
    "body{margin:0;padding:22px;background:#0f1115;color:#e6e8ee;"
    "font-family:system-ui,-apple-system,'Segoe UI',Roboto,sans-serif}"
    "h1{font-size:21px;margin:0 0 4px}"
    ".sub{color:#8b93a7;font-size:13px;margin-bottom:18px}"
    ".card{background:#171a21;border:1px solid #252a36;border-radius:12px;"
    "padding:16px 18px;margin-bottom:14px}"
    ".row{display:flex;align-items:center;gap:14px;flex-wrap:wrap;"
    "justify-content:space-between}"
    ".badge{padding:6px 12px;border-radius:999px;font-weight:600;"
    "font-size:13px;white-space:nowrap}"
    ".on{background:#14361f;color:#5ee08a;border:1px solid #2b6b42}"
    ".off{background:#3a1a1d;color:#ff8b8b;border:1px solid #6b2b30}"
    ".muted{color:#8b93a7;font-size:13px}"
    ".grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(140px,1fr));"
    "gap:12px}"
    ".stat{background:#12151b;border:1px solid #232833;border-radius:10px;"
    "padding:12px}"
    ".v{font-size:22px;font-weight:700}"
    ".l{font-size:12px;color:#8b93a7;margin-top:2px}"
    ".h{font-weight:600;margin-bottom:8px}"
    "table{width:100%;border-collapse:collapse;font-size:13px}"
    "th,td{text-align:left;padding:7px 6px;border-bottom:1px solid #232833}"
    "th{color:#8b93a7;font-weight:600}"
    "td.d{font-family:ui-monospace,Consolas,monospace;word-break:break-all}"
    "button{width:100%;padding:13px;border-radius:10px;border:1px solid #3a4a66;"
    "background:#1d2a44;color:#e6e8ee;font-size:15px;font-weight:600;"
    "cursor:pointer}"
    "button:hover{background:#24344f}"
    "input[type=file]{width:100%;padding:10px;margin-bottom:10px;border-radius:8px;"
    "border:1px dashed #3a4a66;background:#12151b;color:#e6e8ee;font-size:13px}"
    ".warn{margin-top:12px;padding:10px 12px;border-radius:8px;"
    "background:#3a2a12;color:#ffcf7a;font-size:13px}"
    ".ok{margin-top:12px;padding:10px 12px;border-radius:8px;"
    "background:#14361f;color:#7bed9f;font-size:13px}"
    ".err{margin-top:12px;padding:10px 12px;border-radius:8px;"
    "background:#3a1a1d;color:#ff8b8b;font-size:13px}"
    ".foot{color:#6d7485;font-size:12px;margin-top:18px;line-height:1.55}"
    "code{background:#12151b;padding:1px 5px;border-radius:4px}"
    "a{color:#7aa2ff}"
    "</style>";

// ------------------------------ Helpers ------------------------------------
String htmlEscape(const String &input) {
  String out;
  out.reserve(input.length() + 8);
  for (size_t i = 0; i < input.length(); ++i) {
    switch (input[i]) {
      case '&': out += "&amp;"; break;
      case '<': out += "&lt;"; break;
      case '>': out += "&gt;"; break;
      case '"': out += "&quot;"; break;
      case '\'': out += "&#39;"; break;
      default: out += input[i]; break;
    }
  }
  return out;
}

String jsonEscape(const String &input) {
  String out;
  out.reserve(input.length() + 8);
  char unicodeBuf[8];
  for (size_t i = 0; i < input.length(); ++i) {
    const unsigned char c = (unsigned char)input[i];
    if (c == '"' || c == '\\') {
      out += '\\';
      out += (char)c;
    } else if (c < 0x20) {
      snprintf(unicodeBuf, sizeof(unicodeBuf), "\\u%04x", (unsigned)c);
      out += unicodeBuf;
    } else {
      out += (char)c;
    }
  }
  return out;
}

void sendNoCache(int code, const char *contentType, const String &body) {
  g_server.sendHeader("Cache-Control", "no-store");
  g_server.send(code, contentType, body);
}

String formatUptime(uint32_t seconds) {
  const uint32_t days = seconds / 86400UL;
  const uint32_t hours = (seconds % 86400UL) / 3600UL;
  const uint32_t minutes = (seconds % 3600UL) / 60UL;
  const uint32_t secs = seconds % 60UL;
  char buf[48];
  if (days > 0) {
    snprintf(buf, sizeof(buf), "%lu д %02lu:%02lu:%02lu", (unsigned long)days,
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
  char buf[48];
  if (ageSec < 60UL) {
    snprintf(buf, sizeof(buf), "%lu сек назад", (unsigned long)ageSec);
  } else if (ageSec < 3600UL) {
    snprintf(buf, sizeof(buf), "%lu мин назад", (unsigned long)(ageSec / 60UL));
  } else if (ageSec < 86400UL) {
    snprintf(buf, sizeof(buf), "%lu ч назад", (unsigned long)(ageSec / 3600UL));
  } else {
    snprintf(buf, sizeof(buf), "%lu дн назад", (unsigned long)(ageSec / 86400UL));
  }
  return String(buf);
}

String formatBytes(size_t bytes) {
  char buf[32];
  if (bytes >= 1024UL * 1024UL) {
    snprintf(buf, sizeof(buf), "%lu.%lu МБ",
             (unsigned long)(bytes / (1024UL * 1024UL)),
             (unsigned long)((bytes % (1024UL * 1024UL)) / (1024UL * 102UL)));
  } else if (bytes >= 1024UL) {
    snprintf(buf, sizeof(buf), "%lu КБ", (unsigned long)(bytes / 1024UL));
  } else {
    snprintf(buf, sizeof(buf), "%lu Б", (unsigned long)bytes);
  }
  return buf;
}

String blocklistStateText() {
  switch (blocklist::state()) {
    case blocklist::State::Ready:
      return "готов";
    case blocklist::State::Loading:
      return "загружается";
    case blocklist::State::Error:
      return "ошибка";
    default:
      return "не загружен";
  }
}

void appendStat(String &html, const String &value, const char *label) {
  html += "<div class=\"stat\"><div class=\"v\">";
  html += value;
  html += "</div><div class=\"l\">";
  html += label;
  html += "</div></div>";
}

void appendRow(String &html, const char *label, const String &value) {
  html += "<tr><td>";
  html += label;
  html += "</td><td>";
  html += value;
  html += "</td></tr>";
}

// ------------------------------ Pages --------------------------------------
String buildStatusJson() {
  const dns_server::Stats &stats = dns_server::stats();
  dns_server::RecentBlocked recent[RECENT_BLOCKED_MAX];
  const uint8_t recentCount = dns_server::recentBlocked(recent, RECENT_BLOCKED_MAX);

  String json;
  json.reserve(1200);

  json += "{\"status\":\"ok\",\"fw\":\"" FW_VERSION "\",\"blocking\":";
  json += dns_server::blockingEnabled() ? "true" : "false";
  json += ",\"uptimeSec\":";
  json += String(millis() / 1000UL);
  json += ",\"wifi\":{\"ssid\":\"";
  json += jsonEscape(WiFi.SSID());
  json += "\",\"ip\":\"";
  json += WiFi.localIP().toString();
  json += "\",\"rssi\":";
  json += String(WiFi.RSSI());
  json += "},\"dns\":{\"total\":";
  json += String((uint32_t)stats.totalQueries);
  json += ",\"blocked\":";
  json += String((uint32_t)stats.blockedQueries);
  json += ",\"forwarded\":";
  json += String((uint32_t)stats.forwardedQueries);
  json += ",\"failed\":";
  json += String((uint32_t)stats.failedResponses);
  json += ",\"dropped\":";
  json += String((uint32_t)stats.droppedPackets);
  json += ",\"pending\":";
  json += String((unsigned)dns_server::pendingCount());
  json += "},\"blocklist\":{\"domains\":";
  json += String((unsigned long)blocklist::size());
  json += ",\"state\":\"";
  json += blocklistStateText();
  json += "\",\"fileFound\":";
  json += blocklist::fileFound() ? "true" : "false";
  json += ",\"psramBytes\":";
  json += String((unsigned long)blocklist::bytesUsed());
  json += ",\"lines\":";
  json += String((unsigned long)blocklist::loadedLines());
  json += ",\"skipped\":";
  json += String((unsigned long)blocklist::skippedLines());
  json += ",\"path\":\"" BLOCKLIST_PATH "\"},\"memory\":{\"heapFree\":";
  json += String((unsigned long)ESP.getFreeHeap());
  json += ",\"psramFree\":";
  json += String((unsigned long)blocklist::psramFree());
  json += ",\"psramTotal\":";
  json += String((unsigned long)blocklist::psramTotal());
  json += "},\"display\":{\"page\":";
  json += String((unsigned)display::page());
  json += ",\"brightness\":";
  json += String((unsigned)display::brightness());
  json += "},\"recentBlocked\":[";
  for (uint8_t i = 0; i < recentCount; ++i) {
    if (i > 0) {
      json += ',';
    }
    json += "{\"domain\":\"";
    json += jsonEscape(String(recent[i].domain));
    json += "\",\"ageSec\":";
    json += String(recent[i].ageSec);
    json += '}';
  }
  json += "],\"freeHeap\":";
  json += String((unsigned long)ESP.getFreeHeap());
  json += '}';
  return json;
}

String buildPage() {
  const dns_server::Stats &stats = dns_server::stats();
  const bool blocking = dns_server::blockingEnabled();
  const uint32_t uptimeSec = millis() / 1000UL;
  const uint32_t permille =
      (stats.totalQueries > 0)
          ? (uint32_t)(((uint64_t)stats.blockedQueries * 1000ULL) / stats.totalQueries)
          : 0;
  const bool uploadOk = (g_server.arg("upload") == "ok");

  dns_server::RecentBlocked recent[RECENT_BLOCKED_MAX];
  const uint8_t recentCount = dns_server::recentBlocked(recent, RECENT_BLOCKED_MAX);

  String html;
  html.reserve(9000);

  html += "<!DOCTYPE html><html lang=\"ru\"><head><meta charset=\"utf-8\">";
  html += "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">";
  html += "<title>DNS AdBlocker · T-Embed</title>";
  html += "<meta http-equiv=\"refresh\" content=\"";
  html += String(WEB_PAGE_REFRESH_SEC);
  html += "\">";
  html += kStyle;
  html += "</head><body>";

  html += "<h1>DNS AdBlocker</h1>";
  html += "<div class=\"sub\">LilyGO T-Embed · ESP32-S3 · Stage 2 · "
          "<a href=\"/api/status\">JSON API</a></div>";

  if (uploadOk) {
    html += "<div class=\"ok\">Список blocklist загружен и применён без перезагрузки.</div>";
  }

  // Status card
  html += "<div class=\"card\"><div class=\"row\">";
  html += blocking ? "<span class=\"badge on\">● Блокировка включена</span>"
                   : "<span class=\"badge off\">● Блокировка выключена</span>";
  html += "<span class=\"muted\">";
  html += htmlEscape(WiFi.localIP().toString());
  html += " · ";
  html += htmlEscape(WiFi.SSID());
  html += " · ";
  html += String(WiFi.RSSI());
  html += " dBm</span></div>";
  if (!blocklist::fileFound()) {
    html += "<div class=\"warn\">Файл <code>/blocklist.txt</code> не найден — "
            "загрузите список ниже или командой <code>pio run -t uploadfs</code>.";
  } else if (blocklist::state() == blocklist::State::Error) {
    html += "<div class=\"warn\">Ошибка блоклиста: ";
    html += htmlEscape(String(blocklist::lastError()));
    html += "</div>";
  }
  html += "</div>";

  // Counters
  html += "<div class=\"card\"><div class=\"grid\">";
  appendStat(html, String((uint32_t)stats.totalQueries), "Всего запросов");
  appendStat(html, String((uint32_t)stats.blockedQueries), "Заблокировано");
  appendStat(html, String((uint32_t)stats.forwardedQueries), "Переслано на upstream");
  appendStat(html, String((uint32_t)stats.failedResponses), "Ошибок / таймаутов");
  appendStat(html, String((unsigned long)(permille / 10UL)) + "." +
                        String((unsigned long)(permille % 10UL)) + "%",
            "Доля блокировок");
  appendStat(html, String((unsigned long)blocklist::size()), "Доменов в блоклисте");
  html += "</div></div>";

  // Toggle
  html += "<div class=\"card\"><form method=\"POST\" action=\"/toggle\">";
  html += blocking ? "<button type=\"submit\">Выключить блокировку</button>"
                   : "<button type=\"submit\">Включить блокировку</button>";
  html += "</form><div class=\"muted\" style=\"margin-top:9px\">"
          "То же самое делает короткое нажатие на энкодер T-Embed.</div></div>";

  // Blocklist management
  html += "<div class=\"card\"><div class=\"h\">Блоклист</div><table>";
  appendRow(html, "Доменов", String((unsigned long)blocklist::size()));
  appendRow(html, "Состояние", blocklistStateText());
  appendRow(html, "Строк в файле", String((unsigned long)blocklist::loadedLines()));
  appendRow(html, "Пропущено строк", String((unsigned long)blocklist::skippedLines()));
  appendRow(html, "Занято в PSRAM", formatBytes(blocklist::bytesUsed()));
  appendRow(html, "Свободно PSRAM",
            formatBytes(blocklist::psramFree()) + " из " +
                formatBytes(blocklist::psramTotal()));
  appendRow(html, "Файл", String(BLOCKLIST_PATH));
  html += "</table>";
  html += "<form method=\"POST\" action=\"/upload\" enctype=\"multipart/form-data\" "
          "style=\"margin-top:14px\">";
  html += "<input type=\"file\" name=\"blocklist\" accept=\".txt,text/plain\" required>";
  html += "<button type=\"submit\">Загрузить новый blocklist.txt</button>";
  html += "</form>";
  html += "<div class=\"muted\" style=\"margin-top:9px\">Поддерживаются списки доменов "
          "и hosts-формат, комментарии через <code>#</code>. Файл до ";
  html += String((unsigned long)(BLOCKLIST_MAX_UPLOAD_BYTES / (1024UL * 1024UL)));
  html += " МБ, хранится в LittleFS и применяется без перезагрузки "
          "(старый список продолжает работать до готовности нового).</div></div>";

  // Recent blocked
  html += "<div class=\"card\"><div class=\"h\">Последние блокировки</div>";
  if (recentCount == 0) {
    html += "<div class=\"muted\">Пока нет заблокированных запросов.</div>";
  } else {
    html += "<table><tr><th>Домен</th><th style=\"text-align:right\">Когда</th></tr>";
    for (uint8_t i = 0; i < recentCount; ++i) {
      html += "<tr><td class=\"d\">";
      html += htmlEscape(String(recent[i].domain));
      html += "</td><td style=\"text-align:right;white-space:nowrap\">";
      html += formatAge(recent[i].ageSec);
      html += "</td></tr>";
    }
    html += "</table>";
  }
  html += "</div>";

  // Device
  html += "<div class=\"card\"><div class=\"h\">Устройство</div><table>";
  appendRow(html, "Uptime", formatUptime(uptimeSec));
  appendRow(html, "IP-адрес", WiFi.localIP().toString());
  appendRow(html, "Wi-Fi сеть", htmlEscape(WiFi.SSID()));
  appendRow(html, "Сигнал", String(WiFi.RSSI()) + " dBm");
  appendRow(html, "Свободная память", formatBytes(ESP.getFreeHeap()));
  appendRow(html, "Пересылок в полёте",
            String((unsigned)dns_server::pendingCount()) + " / " + String(DNS_MAX_PENDING));
  appendRow(html, "Экран", "стр. " + String((unsigned)(display::page() + 1)) + "/3, яркость " +
                              String((unsigned)display::brightness()) + "%");
  appendRow(html, "Прошивка", FW_VERSION);
  html += "</table></div>";

  html += "<div class=\"foot\">Страница обновляется каждые ";
  html += String(WEB_PAGE_REFRESH_SEC);
  html += " с. Экран: вращение — страницы, короткое нажатие энкодера — вкл/выкл "
          "блокировки, длинное нажатие — настройка яркости. Чтобы блокировщик "
          "работал для всей домашней сети, укажите в настройках DHCP роутера "
          "DNS-сервер = IP этого устройства.</div>";
  html += "</body></html>";

  return html;
}

// ------------------------------ Upload -------------------------------------
void sendUploadResult(bool ok) {
  String html;
  html.reserve(1200);
  html += "<!DOCTYPE html><html lang=\"ru\"><head><meta charset=\"utf-8\">";
  html += "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">";
  html += "<title>DNS AdBlocker · загрузка</title>";
  html += kStyle;
  html += "</head><body><h1>Загрузка blocklist</h1>";
  html += ok ? "<div class=\"ok\">Список успешно загружен и уже применяется.</div>"
             : "<div class=\"err\">Не удалось загрузить список: ";
  if (!ok) {
    html += htmlEscape(String(g_uploadMessage[0] ? g_uploadMessage : "неизвестная ошибка"));
    html += "</div>";
  }
  html += "<div class=\"card\"><div class=\"muted\">Принято байт: ";
  html += String((unsigned long)g_uploadBytes);
  html += "</div></div><div class=\"card\"><a href=\"/\">← Вернуться к панели</a></div>";
  html += "</body></html>";
  sendNoCache(ok ? 200 : 400, "text/html; charset=utf-8", html);
}

void handleUploadData() {
  HTTPUpload &upload = g_server.upload();

  if (upload.status == UPLOAD_FILE_START) {
    g_uploadError = false;
    g_uploadBytes = 0;
    g_uploadCapacity = 0;
    g_uploadMessage[0] = '\0';

    // Work out how much space a new list may take: free LittleFS space plus the
    // size of the current list (it will be replaced), keeping some headroom.
    // The current list file is kept intact while the new one is uploaded, so
    // only free LittleFS space is available for the temp file. If the upload
    // fails, the old list stays on disk and in RAM.
    const size_t total = LittleFS.totalBytes();
    const size_t used = LittleFS.usedBytes();
    size_t capacity = (total > used) ? (total - used) : 0;
    capacity = (capacity > BLOCKLIST_MIN_FREE_BYTES)
                   ? (capacity - BLOCKLIST_MIN_FREE_BYTES)
                   : 0;
    if (capacity > BLOCKLIST_MAX_UPLOAD_BYTES) {
      capacity = BLOCKLIST_MAX_UPLOAD_BYTES;
    }
    g_uploadCapacity = capacity;

    if (capacity < 1024) {
      g_uploadError = true;
      snprintf(g_uploadMessage, sizeof(g_uploadMessage),
               "недостаточно места в LittleFS");
      return;
    }

    if (LittleFS.exists(BLOCKLIST_TMP_PATH)) {
      LittleFS.remove(BLOCKLIST_TMP_PATH);
    }
    g_uploadFile = LittleFS.open(BLOCKLIST_TMP_PATH, "w");
    if (!g_uploadFile) {
      g_uploadError = true;
      g_uploadFileOpen = false;
      snprintf(g_uploadMessage, sizeof(g_uploadMessage),
               "не удалось создать временный файл");
      return;
    }
    g_uploadFileOpen = true;
    return;
  }

  if (upload.status == UPLOAD_FILE_WRITE) {
    if (g_uploadError) {
      return;
    }
    g_uploadBytes += upload.currentSize;
    if (g_uploadCapacity > 0 && g_uploadBytes > g_uploadCapacity) {
      g_uploadError = true;
      snprintf(g_uploadMessage, sizeof(g_uploadMessage),
               "файл больше доступного места (%u КБ)",
               (unsigned)(g_uploadCapacity / 1024UL));
    } else if (g_uploadFileOpen && g_uploadBytes > 0) {
      const size_t written = g_uploadFile.write(upload.buf, upload.currentSize);
      if (written != upload.currentSize) {
        g_uploadError = true;
        snprintf(g_uploadMessage, sizeof(g_uploadMessage),
                 "ошибка записи в LittleFS");
      }
    }
    if (g_uploadError) {
      if (g_uploadFileOpen) {
        g_uploadFile.close();
        g_uploadFileOpen = false;
      }
      LittleFS.remove(BLOCKLIST_TMP_PATH);
    }
    return;
  }

  if (upload.status == UPLOAD_FILE_END) {
    if (g_uploadFileOpen) {
      g_uploadFile.close();
      g_uploadFileOpen = false;
    }
    if (g_uploadError) {
      LittleFS.remove(BLOCKLIST_TMP_PATH);
      return;
    }
    if (g_uploadBytes == 0) {
      g_uploadError = true;
      snprintf(g_uploadMessage, sizeof(g_uploadMessage), "получен пустой файл");
      LittleFS.remove(BLOCKLIST_TMP_PATH);
      return;
    }

    // Build the PSRAM set from the uploaded file. This runs in the HTTP task
    // and only blocks this task; the DNS loop keeps serving on the other core.
    if (!blocklist::reload(BLOCKLIST_TMP_PATH)) {
      g_uploadError = true;
      snprintf(g_uploadMessage, sizeof(g_uploadMessage), "%s", blocklist::lastError());
      LittleFS.remove(BLOCKLIST_TMP_PATH);
      return;
    }

    // Persist the new list for the next boot. The in-memory set is already
    // active, so a failed rename does not interrupt blocking.
    if (LittleFS.exists(BLOCKLIST_PATH)) {
      LittleFS.remove(BLOCKLIST_PATH);
    }
    if (!LittleFS.rename(BLOCKLIST_TMP_PATH, BLOCKLIST_PATH)) {
      Serial.println("[WEB] blocklist applied but could not be renamed to final file");
    }
    Serial.printf("[WEB] Blocklist uploaded: %u bytes, %u domains\n",
                  (unsigned)g_uploadBytes, (unsigned)blocklist::size());
    return;
  }

  if (upload.status == UPLOAD_FILE_ABORTED) {
    if (g_uploadFileOpen) {
      g_uploadFile.close();
      g_uploadFileOpen = false;
    }
    LittleFS.remove(BLOCKLIST_TMP_PATH);
    g_uploadError = true;
    snprintf(g_uploadMessage, sizeof(g_uploadMessage), "загрузка прервана");
    Serial.println("[WEB] Upload aborted");
  }
}

void handleUploadComplete() {
  sendUploadResult(!g_uploadError);
}

// ------------------------------ Task ---------------------------------------
void webTask(void *) {
  g_server.begin();  // listening socket is created inside the HTTP task
  for (;;) {
    g_server.handleClient();
    vTaskDelay(pdMS_TO_TICKS(2));
  }
}

}  // namespace

// ------------------------------ Public API ---------------------------------
bool begin() {
  if (g_started) {
    return true;
  }

  g_server.on("/", HTTP_GET, []() {
    sendNoCache(200, "text/html; charset=utf-8", buildPage());
  });

  g_server.on("/toggle", HTTP_POST, []() {
    const bool enabled = !dns_server::blockingEnabled();
    dns_server::setBlockingEnabled(enabled);
    Serial.printf("[WEB] Blocking %s from the web UI\n", enabled ? "enabled" : "disabled");
    g_server.sendHeader("Location", "/");
    g_server.send(303, "text/plain", "See /");
  });

  g_server.on("/upload", HTTP_POST, handleUploadComplete, handleUploadData);

  g_server.on("/api/status", HTTP_GET, []() {
    sendNoCache(200, "application/json; charset=utf-8", buildStatusJson());
  });

  g_server.on("/favicon.ico", HTTP_GET, []() {
    g_server.send(204, "text/plain", "");
  });

  g_server.onNotFound([]() {
    g_server.send(404, "text/plain; charset=utf-8", "404 Not Found");
  });

  BaseType_t created = xTaskCreatePinnedToCore(webTask, "web_ui", WEB_TASK_STACK, nullptr,
                                               WEB_TASK_PRIORITY, nullptr, WEB_TASK_CORE);
  if (created != pdPASS) {
    Serial.println("[WEB] Cannot create HTTP task");
    return false;
  }
  g_started = true;

  Serial.printf("[WEB] Web UI: http://%s/ (HTTP task on core %d)\n",
                WiFi.localIP().toString().c_str(), WEB_TASK_CORE);
  return true;
}

}  // namespace web_ui
