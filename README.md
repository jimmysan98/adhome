**English** | [Русский](README.ru.md)

# DNS AdBlocker for LilyGO T-Embed CC1101 (ESP32-S3)

Network-wide DNS ad-blocker firmware: the board connects to your home Wi-Fi
network and acts as a DNS server for any devices pointed at it. Domains in the
blocklist receive a `0.0.0.0` response, while all other queries are forwarded
asynchronously to an upstream DNS server (`1.1.1.1` by default).

**Stage 1** — core DNS proxy and web interface. **Stage 2** — built-in ST7789
dashboard display, rotary encoder with push button, PSRAM blocklist (tens of
thousands of domains), and browser-based blocklist upload.

---

## Features

### DNS (Stage 1)

- UDP DNS server on port 53: checks each queried domain against the blocklist,
  blocking the domain **and all of its subdomains**.
- Returns `0.0.0.0` (TTL 60 s) for `A` queries and an empty `NOERROR` response
  for `AAAA`/other query types so clients do not fall back to another path.
- Clean domains are forwarded asynchronously to the upstream resolver with DNS ID
  rewriting, timeout, retry, and `SERVFAIL` handling. The main loop never blocks.
- Web UI: status, counters, recent blocks, and JSON API `GET /api/status`.

### ST7789 Display (Stage 2)

- 170×320 dashboard with three pages switched via the rotary encoder:
  1. **STATS** — blocking ON/OFF, IP address, total queries, blocked count,
     block rate, last blocked domain.
  2. **RECENT** — last 10 blocked domains and time since block.
  3. **SYSTEM** — Wi-Fi (SSID/IP/RSSI), uptime, free RAM/PSRAM, blocklist
     metrics, DNS status.
- Flicker-free updates: only changed fields are redrawn (plus a forced refresh
  at most once per second). Full redraw occurs only on page/layout changes.
- PWM backlight control with brightness persisted in NVS.

### Rotary Encoder & Button (Stage 2)

| Action | Result |
|---|---|
| Rotate (normal mode) | Switch pages 1 → 2 → 3 → 1 |
| Short press | Toggle blocking ON/OFF (synced with the web UI) |
| Long press (~0.7 s) | Brightness mode: rotate adjusts backlight, press exits |
| Brightness mode timeout | Auto-exits after 6 seconds of inactivity |

### Large PSRAM Blocklists (Stage 2)

- Instead of storing strings, memory holds a **sorted array of 64-bit FNV-1a
  hashes** in OPI PSRAM: 8 bytes per domain. 100,000 domains ≈ 0.8 MB PSRAM,
  using binary search across every domain suffix.
- Supported blocklist formats:
  - plain domain lists (`example.com`);
  - hosts files (`0.0.0.0 example.com`, multiple hostnames per line);
  - `*.example.com`;
  - basic AdGuard adblock syntax (`||example.com^`, `||example.com^$important`);
  - `#`, `!`, `;` comments.
- Upload a new `/blocklist.txt` via browser without re-flashing LittleFS: the
  file is written to LittleFS, then the new hash set is built in PSRAM **in a
  dedicated HTTP task** while the previous blocklist continues serving DNS.
- Maximum upload size is bounded by free LittleFS space (7.375 MB partition) —
  the existing list is preserved until the new one succeeds, so failed uploads
  never break filtering.

### Web Interface

| Endpoint | Method | Purpose |
|---|---|---|
| `/` | GET | Dashboard: status, counters, blocklist info, file upload, recent blocks |
| `/toggle` | POST | Toggle ad blocking ON/OFF |
| `/upload` | POST | Upload a new `blocklist.txt` (`multipart/form-data`) |
| `/api/status` | GET | JSON: DNS counters, PSRAM, blocklist, display, Wi-Fi |

---

## Hardware & Pinout

**LilyGO T-Embed CC1101** board: ESP32-S3 (N16R8), 16 MB Flash, 8 MB OPI
PSRAM, ST7789 170×320 display, rotary encoder with center button. The CC1101
radio, PN532, IR, and WS2812 are not used by this firmware, and their pins are
left untouched.

| Function | GPIO | Notes |
|---|---|---|
| TFT MOSI | 9 | Shared SPI bus (LCD, CC1101, microSD, PN532) |
| TFT MISO | 10 | |
| TFT SCLK | 11 | |
| TFT CS | 41 | |
| TFT DC | 16 | |
| TFT RST | — | Not connected: `TFT_RST=-1`, software reset |
| TFT BL | 21 | PWM backlight (AW9364) |
| Peripheral power (`PWR_EN`) | 15 | Strict digital HIGH only, no PWM; enabled at start of `setup()` |
| Encoder A | 4 | `INPUT_PULLUP` |
| Encoder B | 5 | `INPUT_PULLUP` |
| Encoder button | 0 | `INPUT_PULLUP`, active-low, BOOT strapping pin |

The display is initialized with **TFT_eSPI 2.5.43**; configuration matches
LilyGO's `Setup214_LilyGo_T_Embed_PN532.h` and is passed via `build_flags` in
`platformio.ini` (`USER_SETUP_LOADED`, `USE_HSPI_PORT` — on ESP32-S3 the panel
uses HSPI). No library edits are required.

---

## Project Structure

```
.
├── platformio.ini          PlatformIO: 16 MB flash, 8 MB OPI PSRAM, TFT_eSPI
├── partitions.csv          Partition map: 2×4.25 MB OTA + 7.375 MB LittleFS
├── include/
│   ├── config.h            Wi-Fi, DNS, display, encoder, upload limits
│   ├── blocklist.h         PSRAM domain list, load/reload API
│   ├── dns_server.h        DNS proxy and statistics
│   ├── display.h           Dashboard display interface
│   ├── input.h             Rotary encoder and button
│   └── web_ui.h            HTTP task and web interface
├── src/
│   ├── main.cpp            Startup, Wi-Fi, main loop
│   ├── blocklist.cpp       PSRAM hash set and blocklist parser
│   ├── dns_server.cpp      DNS parsing, filtering, async forwarding
│   ├── display.cpp         ST7789 driver, three pages, brightness
│   ├── input.cpp           Quadrature decoder + button
│   └── web_ui.cpp          Web dashboard, JSON API, blocklist upload
├── data/
│   └── blocklist.txt       Sample blocklist (29 domains)
├── README.md               Documentation (EN)
└── README.ru.md            Documentation (RU)
```

---

## Requirements & Build Verification

- [PlatformIO](https://platformio.org/) — VS Code extension or CLI.
- LilyGO T-Embed CC1101 board (ESP32-S3 N16R8, 16 MB Flash, 8 MB OPI PSRAM).
- Data-capable USB cable.

Verified build environment:

```
PlatformIO Core 6.2.0
espressif32@6.13.0 (Arduino-ESP32 2.0.17)
TFT_eSPI 2.5.43
Board: LilyGO T-Embed CC1101 — PWR_EN 15, TFT 9/10/11/41/16, BL 21, encoder 4/5/0

RAM:   [==        ]  17.9% (used 58744 bytes from 327680 bytes)
Flash: [==        ]  18.9% (used 840161 bytes from 4456448 bytes)
[SUCCESS]  firmware.bin ≈ 821 KB
```

Partition table verified with `gen_esp32part.py`: `app0/app1` — 4352 KB each,
`spiffs` (LittleFS) — 7552 KB, coredump — 64 KB. The LittleFS image builds and
includes `/blocklist.txt`.

> **Important when upgrading from Stage 1:** the partition map changed (the
> LittleFS partition grew and moved). After flashing Stage 2, make sure to run
> `pio run -t uploadfs` or upload a blocklist through the web UI — otherwise
> LittleFS will format empty.

---

## Quick Start

1. Enter your Wi-Fi credentials in `include/config.h`:

   ```cpp
   #define WIFI_SSID     "YOUR_WIFI_SSID"
   #define WIFI_PASSWORD "YOUR_WIFI_PASSWORD"
   ```

2. Flash the firmware and filesystem (run both commands after partition changes):

   ```bash
   pio run -t upload
   pio run -t uploadfs
   ```

3. Open Serial Monitor (115200 baud) to see the assigned IP address:

   ```bash
   pio device monitor
   ```

4. Open `http://<BOARD_IP>/`, check the status, and optionally upload a larger
   blocklist through the web form.

5. Point your router's DHCP DNS setting (or individual devices) to the board's IP.

Testing DNS filtering:

```bash
nslookup doubleclick.net <BOARD_IP>      # -> 0.0.0.0
nslookup static.doubleclick.net <IP>     # -> 0.0.0.0 (subdomain)
nslookup example.com <IP>                # -> real address (forwarded to 1.1.1.1)
```

---

## Display & Controls

```
┌──────────────────────────────┐
│ DNS AdBlocker          1/3   │
│ BLOCKING ON                  │
│ IP 192.168.1.50              │
│ TOTAL QUERIES                │
│          1234                │
│ BLOCKED                      │
│           156                │
│ BLOCK RATE                   │
│          12.6%               │
│ LAST BLOCKED                 │
│ ads.doubleclick.net          │
│ 12s ago                      │
│ ROTATE: PAGE                 │
│ CLICK: BLOCK  HOLD: LIGHT    │
└──────────────────────────────┘
```

- Rotate — cycle pages 1/2/3.
- Short press — toggle blocking ON/OFF (reflected in the web UI).
- Long press — brightness screen (rotate adjusts brightness, press exits).
  Brightness is persisted in NVS.
- During boot, the display shows startup progress: loading blocklist →
  connecting to Wi-Fi → starting services.

---

## Uploading Large Blocklists

1. Open `http://<IP>/`.
2. In the Blocklist card, choose a file (for example, StevenBlack `hosts` or
   `adguarddns.txt`) and submit the upload.
3. The file is saved to LittleFS, then the HTTP task builds the new hash set in
   PSRAM while the DNS server continues running with the old list.
4. Once complete, the new blocklist takes effect immediately and persists across
   reboots.

Limits:

- File size is limited by free LittleFS space: the old list stays intact until
  the new one finishes loading, so with a ~3 MB active list about ~4 MB remains
  free for the replacement. The exact limit is shown in error responses.
- PSRAM: 8 bytes per unique domain; 100,000 domains ≈ 0.8 MB. Lists with
  200,000–500,000 domains fit as well (up to ~7 MB PSRAM if storage permits).
- Formats: plain domain lists, hosts, `*.domain`, basic `||domain^` adblock
  rules, and comments. Full AdGuard syntax (regex, exception rules) is not
  supported; such lines are skipped and counted under skipped lines.
- Uploads happen over Wi-Fi; while writing to flash, brief display stutter may
  occur, while DNS handling continues uninterrupted.

---

## How It Works

### DNS

```
Client ──UDP:53──> ESP32 ──(domain hash in PSRAM)──> 0.0.0.0
                     │
                     └──(not blocked)──UDP──> 1.1.1.1:53 ──> reply to client
```

- Queried domain names are lowercased and checked across all suffixes:
  `a.b.example.com` → `b.example.com` → `example.com`.
- PSRAM stores a sorted array of 64-bit hashes; lookup is binary search
  (`O(log n)`), avoiding per-query string comparisons.
- Upstream forwarding is fully non-blocking: an in-flight table of 16 queries,
  unique upstream IDs, 1.5 s timeout, one retry, then `SERVFAIL`.

### Tasks & Concurrency

- **Main loop (Arduino, core 1)** — DNS packets, encoder polling, display
  updates, and swapping in a newly loaded blocklist.
- **HTTP task (core 0, 10 KB stack)** — web UI and file uploads, so
  multi-megabyte uploads never stall DNS.
- New blocklists are built inside the HTTP task (in PSRAM), then the main loop
  atomically swaps the active pointer and frees the old set. Counters and the
  recent-blocks ring buffer are protected by a spinlock / volatile fields.

### Display

- Each page is defined as a set of fields (coordinates, font, color, value). On
  refresh, only fields whose values changed are redrawn; when the layout changes
  (e.g., first blocked query arrives), the screen clears once and redraws cleanly,
  preventing flicker.
- Backlight uses LEDC PWM on GPIO21, persisted in NVS (`adblocker/bright`).
  Peripheral power (`GPIO15`, `PWR_EN`) is strict digital `HIGH` and is never
  attached to LEDC.

---

## Configuration (`include/config.h`)

| Parameter | Default | Description |
|---|---|---|
| `WIFI_SSID`, `WIFI_PASSWORD` | `YOUR_...` | Wi-Fi credentials |
| `USE_STATIC_IP` | `0` | `1` — use the static IP settings below |
| `STATIC_IP` / `STATIC_GATEWAY` / `STATIC_SUBNET` | `YOUR_STATIC_IP` / `YOUR_GATEWAY_IP` / `255.255.255.0` | Static network settings |
| `UPSTREAM_DNS_IP` | `1.1.1.1` | Upstream DNS resolver |
| `UPSTREAM_TIMEOUT_MS` / `UPSTREAM_MAX_RETRIES` | `1500` / `1` | Upstream timeout and retries |
| `BLOCKED_TTL` | `60` | TTL for `0.0.0.0` answers |
| `BLOCKING_ENABLED_DEFAULT` | `1` | Initial blocking state after boot |
| `DISPLAY_BRIGHTNESS_DEFAULT` | `70` | Default brightness (%) |
| `DISPLAY_BRIGHTNESS_MIN` / `STEP` | `10` / `10` | Brightness minimum and step |
| `ENCODER_LONG_PRESS_MS` | `700` | Long-press threshold |
| `ENCODER_INVERT` | `0` | `1` — invert encoder rotation direction |
| `WEB_TASK_STACK` | `10240` | HTTP task stack size |
| `BLOCKLIST_MAX_UPLOAD_BYTES` | 6 MB | Maximum upload size |
| `STATS_LOG_INTERVAL_MS` | `30000` | Periodic Serial stats interval |
| `VERBOSE_DNS_LOG` | `0` | `1` — log every DNS query to Serial |

Display/encoder pins and TFT_eSPI settings live in `platformio.ini`
(`build_flags`) and can be adjusted there if needed.

---

## Limitations

- No DNS response cache: every unblocked query goes to the upstream resolver.
- No DHCP server: configure DNS manually on the router or client devices.
- Blocks by queried hostname only: CNAME-cloaked ads are not detected.
- DNS-over-TCP is not proxied.
- Web UI has no authentication — intended for trusted home networks only.
- Full AdGuard syntax (regular expressions, allowlist rules) is not supported;
  basic `||domain^` rules are supported.
- If Wi-Fi reconnects with a different IP address, reboot the board to ensure
  the web UI and DNS bind cleanly to the new address.
- Display updates run in the main loop: a full page redraw takes a few
  milliseconds and may add minor jitter to a DNS packet (without affecting
  stability).
- No web-based OTA firmware upload yet: OTA partitions exist, but flashing is
  over USB.
- No screen blanking timeout or ambient light sensor.

## Future Ideas

- TTL-aware DNS response cache in PSRAM to reduce upstream traffic.
- Allowlist and full AdGuard rule parser.
- Web-based OTA firmware upload from the UI/display.
- Live query-rate chart on the display.
- mDNS hostname (`dns-adblocker.local`) and AP fallback for initial setup.

---

## Troubleshooting

| Symptom | What to check |
|---|---|
| Screen stays dark while firmware runs | GPIO15 (`PWR_EN`) must be digital `HIGH` — enabled at the start of `setup()`. Confirm your board is T-Embed CC1101 (the standard T-Embed uses a different pinout). |
| Bootloop, `StoreProhibited`, `EXCVADDR 0x10` | TFT_eSPI was compiled without `USE_HSPI_PORT`: on ESP32-S3 `SPI_PORT` defaults to `FSPI=0`, causing the first draw to write `SPI_USER_REG` at `0x10`. This flag is now mandatory and enforced with `static_assert`. Run **Clean Build → Upload** and verify `0.2.2-stage2-cc1101` and `[TFT] ... SPI_PORT=3` in Serial. |
| Empty Serial output | USB CDC: select the board's USB port and press Reset after opening Serial Monitor. |
| `blocklist.txt not found` | After partition changes, run `pio run -t uploadfs` or upload a list via the web UI. |
| Upload fails with insufficient space | LittleFS holds the old list; use a smaller file or re-flash LittleFS (`pio run -t uploadfs`). |
| Upload drops at 100% | File exceeds free LittleFS space or the upload size limit. |
| Ads are not blocked | Client DNS still points to the router or `8.8.8.8`; verify counters in the web UI and test with `nslookup ... <IP>`. |
| Encoder skips or reverses | Check pins A=4/B=5 and peripheral power; set `ENCODER_INVERT 1` if rotation is reversed. |
| `[DNS] Cannot bind UDP port 53` | Port already in use; reboot the board. |
| Websites load slowly | Increase `UPSTREAM_TIMEOUT_MS`; check the `failed` counter in the dashboard for timeouts. |

---

## Technical Details

- Partition map: `app0/app1` 4.25 MB each, LittleFS 7.375 MB, coredump 64 KB.
  LittleFS uses subtype `spiffs`, recognized by both Arduino core and PlatformIO.
- `ARDUINO_USB_CDC_ON_BOOT=1` — Serial Monitor over native USB.
- `board_build.arduino.memory_type = qio_opi` + `BOARD_HAS_PSRAM` — 8 MB OPI
  PSRAM; `sdkconfig` selects `qio_opi` (OPI PSRAM).
- TFT_eSPI is configured via `-DUSER_SETUP_LOADED` and `-DTFT_*` in
  `platformio.ini` (matching official `Setup214_LilyGo_T_Embed_PN532.h` for
  T-Embed CC1101), using HSPI (`-DUSE_HSPI_PORT=1`) as recommended by LilyGO.
- `USE_HSPI_PORT` is critical: without it, TFT_eSPI on ESP32-S3 selects FSPI
  with `SPI_PORT=0`, `REG_SPI_BASE()` returns 0, and the first
  `begin_tft_write()` writes to `SPI_USER_REG` at `0x10` → `StoreProhibited`
  bootloop. `display.cpp` enforces `SPI_PORT == 3`, valid SPI registers, and
  CC1101 pins with `static_assert`.
- The display SPI bus is initialized explicitly with board pins
  (`TFT_eSPI::getSPIinstance().begin(TFT_SCLK, TFT_MISO, TFT_MOSI, -1)`) before
  `tft.init()`, and all display drawing is gated by `display::begin()`
  (`g_ready`), preventing draws prior to initialization.
- Platform is pinned to `espressif32@6.13.0` (Arduino-ESP32 2.0.17); re-verify
  the build before upgrading to 7+/9+.

## License

The original project code and documentation that the project copyright holder can license are available under the [MIT License](LICENSE). Third-party libraries, firmware dependencies and other separately licensed resources retain their own license terms. This license does not grant rights in third-party material.
