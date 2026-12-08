#include "encoder_util.h"

// Quadrature decode: StoryBox's proven Gray-code transition-table ISR (NOT
// the old TaleLight-S3 code's simpler A-changed/B-direction scheme) --
// ENCODER_A_PIN/ENCODER_B_PIN (18/19) with INPUT_PULLUP + attachInterrupt on
// BOTH pins with CHANGE, exactly matching StoryBox's encoder_util.cpp. This
// is deliberately NOT reinvented: StoryBox's table-driven decode already
// handles quadrature edge cases (contact bounce mid-detent) that the old
// TaleLight-S3 single-edge scheme didn't need to worry about with its
// different hardware.
static volatile int  _encDelta  = 0;
static volatile int  _encState  = 0;

// Quadrature transition table (Gray-code). Values: -1, 0, +1, INVALID(0).
static const int8_t _encTbl[16] = {
  0, -1,  1,  0,
  1,  0,  0, -1,
 -1,  0,  0,  1,
  0,  1, -1,  0
};

static void IRAM_ATTR _encIsr() {
  uint8_t a = digitalRead(ENCODER_A_PIN);
  uint8_t b = digitalRead(ENCODER_B_PIN);
  uint8_t s = (_encState << 2) | (a << 1) | b;
  s &= 0x0f;
  int8_t step = _encTbl[s];
  _encState = ((a << 1) | b);
  if (step != 0) _encDelta += step;
}

// ── Debounced buttons (active-LOW, internal pull-ups where the pin has one) ──
// PIN_KNOB_BTN=39 is GPIO34-39-class input-only with NO internal pull
// resistor on classic ESP32 -- see constants.h's comment on PIN_KNOB_BTN.
// It is set up as plain INPUT (relying on a real external pull-up on the
// not-yet-built v3 PCB), while PIN_CONFIRM_BTN/PIN_BACK_BTN use
// INPUT_PULLUP like every other button pin on this board.
struct Button {
  uint8_t  pin;
  bool     lastStable   = true;   // pull-up idle = HIGH
  bool     lastReading  = true;
  uint32_t lastChangeMs = 0;
  uint32_t downSinceMs  = 0;      // 0 when not held
  bool     pressedEvent  = false; // one-shot, consumed by getters
  bool     releasedEvent = false; // one-shot, consumed by getters
};

static Button _knobBtn    = { PIN_KNOB_BTN };
static Button _confirmBtn = { PIN_CONFIRM_BTN };
static Button _backBtn    = { PIN_BACK_BTN };

static void _updateButton(Button& btn) {
  bool reading = digitalRead(btn.pin);
  if (reading != btn.lastReading) {
    btn.lastChangeMs = millis();
    btn.lastReading  = reading;
  }
  if ((millis() - btn.lastChangeMs) > DEBOUNCE_MS) {
    if (reading != btn.lastStable) {
      btn.lastStable = reading;
      if (reading == LOW) {
        btn.pressedEvent = true;
        btn.downSinceMs  = millis();
      } else {
        btn.releasedEvent = true;
        btn.downSinceMs   = 0;
      }
    }
  }
}

static bool _consumePress(Button& btn) {
  if (!btn.pressedEvent) return false;
  btn.pressedEvent = false;
  return true;
}

static bool _encAttached = false;   // 3.7.61: encoderPark()

void encoderPark() {
  if (!_encAttached) return;
  detachInterrupt(digitalPinToInterrupt(ENCODER_A_PIN));
  detachInterrupt(digitalPinToInterrupt(ENCODER_B_PIN));
  _encAttached = false;
}

void setupEncoder() {
  _encAttached = true;
  pinMode(ENCODER_A_PIN, INPUT_PULLUP);
  pinMode(ENCODER_B_PIN, INPUT_PULLUP);
  _encState = (digitalRead(ENCODER_A_PIN) << 1) | digitalRead(ENCODER_B_PIN);
  attachInterrupt(digitalPinToInterrupt(ENCODER_A_PIN), _encIsr, CHANGE);
  attachInterrupt(digitalPinToInterrupt(ENCODER_B_PIN), _encIsr, CHANGE);

  // PIN_KNOB_BTN (GPIO39): plain INPUT -- no internal pull resistor exists
  // on this pin at all; INPUT_PULLUP would silently do nothing (compiles,
  // runs, has zero effect). See constants.h.
  pinMode(PIN_KNOB_BTN,    INPUT);
  pinMode(PIN_CONFIRM_BTN, INPUT_PULLUP);
  pinMode(PIN_BACK_BTN,    INPUT_PULLUP);
}

void updateEncoderButtons() {
  _updateButton(_knobBtn);
  _updateButton(_confirmBtn);
  _updateButton(_backBtn);
}

int encoderConsumeDelta() {
  static int remainder = 0;

  noInterrupts();
  int v = _encDelta;
  _encDelta = 0;
  interrupts();

  remainder += v;
  int detents = remainder / ENC_COUNTS_PER_DETENT;
  remainder  -= detents * ENC_COUNTS_PER_DETENT;
  return detents;
}

int encoderPendingCounts() { return _encDelta; }

bool knobPressed()    { return _consumePress(_knobBtn); }
bool confirmPressed() { return _consumePress(_confirmBtn); }
bool backPressed()    { return _consumePress(_backBtn); }

bool knobReleased() {
  if (!_knobBtn.releasedEvent) return false;
  _knobBtn.releasedEvent = false;
  return true;
}

static uint32_t _heldMs(const Button& btn) {
  if (btn.downSinceMs == 0 || btn.lastStable == HIGH) return 0;
  return millis() - btn.downSinceMs;
}

uint32_t knobHeldMs() { return _heldMs(_knobBtn); }
uint32_t backHeldMs() { return _heldMs(_backBtn); }
