#pragma once

// ============================================================================
//  DNS AdBlocker for LilyGO T-Embed CC1101 (ESP32-S3) — configuration
// ============================================================================
//  Stage 1: Wi-Fi + UDP DNS proxy/filter + web UI.
//  Stage 2: ST7789 dashboard, rotary encoder, PSRAM blocklist, web upload.
//  Fill in your Wi-Fi credentials first; everything else has sane defaults.
// ============================================================================

// ------------------------------- Wi-Fi -------------------------------------
#define WIFI_SSID               "YOUR_WIFI_SSID"      // enter your Wi-Fi name (введите название вашего Wi-Fi)
#define WIFI_PASSWORD           "YOUR_WIFI_PASSWORD"  // enter your Wi-Fi password (введите пароль от вашего Wi-Fi)
#define WIFI_HOSTNAME           "dns-adblocker"       // name shown in the router's client list
#define WIFI_CONNECT_TIMEOUT_MS 30000                 // initial connection timeout
#define WIFI_RETRY_DELAY_MS     3000                  // delay between reconnect attempts

// ----------------------- Static IP (optional) ------------------------------
// 0 = DHCP (default), 1 = use the static address below.
#define USE_STATIC_IP           0
#define STATIC_IP               "YOUR_STATIC_IP"      // e.g. "192.168.1.50" (введите ваш статический IP)
#define STATIC_GATEWAY          "YOUR_GATEWAY_IP"     // e.g. "192.168.1.1" (введите IP вашего роутера/шлюза)
#define STATIC_SUBNET           "255.255.255.0"
#define STATIC_DNS1             "1.1.1.1"
#define STATIC_DNS2             "1.0.0.1"

// ------------------------------ Upstream DNS -------------------------------
#define UPSTREAM_DNS_IP         "1.1.1.1"   // Cloudflare; 8.8.8.8 / 9.9.9.9 also work
#define UPSTREAM_DNS_PORT       53
#define UPSTREAM_TIMEOUT_MS     1500        // wait for one upstream reply
#define UPSTREAM_MAX_RETRIES    1           // 1 => one retransmission, then SERVFAIL
#define DNS_MAX_PENDING         16          // max queries in flight towards upstream

// ------------------------------ DNS server ---------------------------------
#define DNS_PORT                53
#define DNS_CLIENT_MAX_PACKET   512         // classic UDP DNS query size limit
// Arduino-ESP32 2.x WiFiUDP keeps outgoing datagrams in a 1460-byte buffer, so
// 1460 is the largest upstream reply this firmware can pass to a client intact.
#define DNS_UPSTREAM_MAX_PACKET 1460
#define BLOCKLIST_PATH          "/blocklist.txt"
#define BLOCKLIST_TMP_PATH      "/blocklist.tmp"
#define BLOCKED_TTL             60          // TTL of the "0.0.0.0" answer, seconds
#define BLOCKING_ENABLED_DEFAULT 1          // blocking state after boot
#define VERBOSE_DNS_LOG         0           // 1 => log every DNS query to Serial

// ------------------------------ Web UI -------------------------------------
#define WEB_PORT                80
#define WEB_PAGE_REFRESH_SEC    3           // auto-refresh interval of the status page
#define RECENT_BLOCKED_MAX      10          // how many blocked domains to remember
#define WEB_TASK_CORE           0           // HTTP runs in its own task so uploads
#define WEB_TASK_STACK          10240       // never stall the DNS loop
#define WEB_TASK_PRIORITY       2
#define BLOCKLIST_MAX_UPLOAD_BYTES (6UL * 1024UL * 1024UL)  // browser upload cap
#define BLOCKLIST_MIN_FREE_BYTES   (64UL * 1024UL)          // keep LittleFS headroom

// ------------------ LilyGO T-Embed CC1101 hardware -------------------------
// The T-Embed CC1101 uses one shared SPI bus for the ST7789 panel, CC1101
// radio, microSD and PN532. Display pins below match LilyGO's official
// TFT_eSPI setup "Setup214_LilyGo_T_Embed_PN532.h"; they are compiled in
// through build_flags in platformio.ini.
// POWER_ON (GPIO15) enables the 3.3 V peripheral rail: drive it as a plain
// digital output HIGH and never attach PWM to it.
#define LCD_POWER_PIN           15          // PWR_EN, digital HIGH only
#define LCD_BACKLIGHT_PIN       21          // TFT_BL, PWM dimming
#define DISPLAY_WIDTH           170
#define DISPLAY_HEIGHT          320
#define DISPLAY_BRIGHTNESS_DEFAULT 70       // percent
#define DISPLAY_BRIGHTNESS_MIN  10
#define DISPLAY_BRIGHTNESS_STEP 10
#define DISPLAY_REFRESH_MIN_MS  200         // min interval between dashboard updates
#define DISPLAY_REFRESH_MAX_MS  1000        // redraw at least once per second

// Rotary encoder + center push button (T-Embed CC1101 pin map)
#define ENCODER_PIN_A           4
#define ENCODER_PIN_B           5
#define ENCODER_BUTTON_PIN      0
#define ENCODER_DEBOUNCE_MS     20
#define ENCODER_INVERT          0           // 1 => reverse rotation direction
#define ENCODER_LONG_PRESS_MS   700         // long press => brightness mode
#define BRIGHTNESS_MODE_TIMEOUT_MS 6000     // auto-exit brightness mode

// -------------------------------- Misc -------------------------------------
#define SERIAL_BAUD             115200
#define STATS_LOG_INTERVAL_MS   30000       // periodic statistics in Serial
#define FW_VERSION              "0.2.2-stage2-cc1101"
