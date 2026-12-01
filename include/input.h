#pragma once

#include <Arduino.h>

// Rotary encoder + center push button of the LilyGO T-Embed.
// A=GPIO2, B=GPIO1, button=GPIO0 (active low, also the BOOT strapping pin).
namespace input {

struct Event {
  int8_t rotate;       // -1 = counter-clockwise, +1 = clockwise, 0 = none
  bool shortPress;     // click shorter than ENCODER_LONG_PRESS_MS
  bool longPress;      // click held longer than ENCODER_LONG_PRESS_MS
};

void begin();

// Polls the GPIOs; call from the main loop as often as possible.
Event poll();

}  // namespace input
