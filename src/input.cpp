#include "input.h"

#include "config.h"

namespace input {
namespace {

// Quadrature state table indexed by (previous AB << 2 | current AB).
// 0 means "no valid transition" (bounce or illegal edge).
const int8_t kEncoderTable[16] = {
    0, -1, 1, 0,
    1, 0, 0, -1,
    -1, 0, 0, 1,
    0, 1, -1, 0,
};

uint8_t g_encoderState = 0;
int8_t g_encoderAccum = 0;
uint32_t g_encoderLastChangeMs = 0;

bool g_buttonRaw = false;       // true = pressed
bool g_buttonStable = false;    // debounced state
uint32_t g_buttonRawChangedMs = 0;
uint32_t g_buttonPressedMs = 0;
bool g_longPressFired = false;

inline bool readPressed() { return digitalRead(ENCODER_BUTTON_PIN) == LOW; }

}  // namespace

void begin() {
  pinMode(ENCODER_PIN_A, INPUT_PULLUP);
  pinMode(ENCODER_PIN_B, INPUT_PULLUP);
  pinMode(ENCODER_BUTTON_PIN, INPUT_PULLUP);

  const uint8_t a = (uint8_t)digitalRead(ENCODER_PIN_A);
  const uint8_t b = (uint8_t)digitalRead(ENCODER_PIN_B);
  g_encoderState = (uint8_t)((a << 1) | b);
  g_encoderAccum = 0;
  g_encoderLastChangeMs = millis();

  g_buttonRaw = readPressed();
  g_buttonStable = g_buttonRaw;
  g_buttonRawChangedMs = millis();
}

Event poll() {
  Event event = {0, false, false};
  const uint32_t now = millis();

  // ------------------------- Rotary encoder -------------------------------
  const uint8_t a = (uint8_t)digitalRead(ENCODER_PIN_A);
  const uint8_t b = (uint8_t)digitalRead(ENCODER_PIN_B);
  const uint8_t state = (uint8_t)((a << 1) | b);
  if (state != g_encoderState) {
    const uint8_t index = (uint8_t)((g_encoderState << 2) | state);
    const int8_t delta = kEncoderTable[index & 0x0F];
    g_encoderState = state;
    if (delta != 0) {
      g_encoderAccum += delta;
      g_encoderLastChangeMs = now;
    }
  }

  // A detent is normally four valid quadrature transitions; the idle fallback
  // below also handles encoders with two transitions per detent.
  if (g_encoderAccum >= 4) {
    event.rotate = 1;
    g_encoderAccum = 0;
  } else if (g_encoderAccum <= -4) {
    event.rotate = -1;
    g_encoderAccum = 0;
  } else if (g_encoderAccum != 0 && (uint32_t)(now - g_encoderLastChangeMs) > 120) {
    event.rotate = (g_encoderAccum > 0) ? 1 : -1;
    g_encoderAccum = 0;
  }

#if ENCODER_INVERT
  event.rotate = (int8_t)-event.rotate;
#endif

  // ---------------------------- Push button --------------------------------
  const bool raw = readPressed();
  if (raw != g_buttonRaw) {
    g_buttonRaw = raw;
    g_buttonRawChangedMs = now;
  }
  if ((uint32_t)(now - g_buttonRawChangedMs) >= ENCODER_DEBOUNCE_MS &&
      g_buttonStable != g_buttonRaw) {
    g_buttonStable = g_buttonRaw;
    if (g_buttonStable) {
      g_buttonPressedMs = now;
      g_longPressFired = false;
    } else if (!g_longPressFired) {
      event.shortPress = true;
    }
  }
  if (g_buttonStable && !g_longPressFired &&
      (uint32_t)(now - g_buttonPressedMs) >= ENCODER_LONG_PRESS_MS) {
    g_longPressFired = true;
    event.longPress = true;
  }

  return event;
}

}  // namespace input
