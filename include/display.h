#pragma once

#include <Arduino.h>

// ST7789 dashboard on the LilyGO T-Embed (170x320, SPI).
//
// Pages:
//   0 - main statistics (blocking state, IP, counters, last blocked domain)
//   1 - the last blocked domains
//   2 - Wi-Fi, memory, blocklist and DNS details
//
// The dashboard only redraws fields whose value changed (plus a forced redraw
// every second for ages/uptime), so there is no visible flicker and the SPI
// bus stays mostly idle. A short encoder long-press opens a brightness screen.
namespace display {

bool begin();

// Call from the main loop; internally rate-limited.
void tick();

void setPage(uint8_t page);
uint8_t page();
void nextPage();
void prevPage();

// Shows a boot/startup message instead of the dashboard until cleared.
void setStartupMessage(const char *message);

bool brightnessMode();
void enterBrightnessMode();
void exitBrightnessMode();
void adjustBrightness(int deltaPercentStep);
uint8_t brightness();

}  // namespace display
