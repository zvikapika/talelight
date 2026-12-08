#pragma once
#include <Arduino.h>
#include "constants.h"

// Quadrature decode: StoryBox's proven INPUT_PULLUP + attachInterrupt(CHANGE)
// pattern (see encoder_util.cpp), NOT the old TaleLight-S3 A/B-edge-count
// pattern. Button API (knobPressed/confirmPressed/backPressed/knobHeldMs/
// backHeldMs) is preserved unchanged from the old TaleLight-S3 code -- only
// the encoder quadrature decode itself needed the pin/pattern migration.
void setupEncoder();
// 3.7.61: detach the A/B interrupts before the rail goes off (the encoder
// modules sit on VCC_SW; rail_power.cpp then floats A/B: no pull-up feeding
// them). No-op if setupEncoder() never ran this boot.
void encoderPark();

// Call once per loop iteration to debounce all module buttons.
void updateEncoderButtons();

// Detents turned since the last call (positive = CW). Consumes the count.
int encoderConsumeDelta();
// 3.7.39: raw quadrature counts not consumed yet (peek; nothing consumed).
int encoderPendingCounts();

// One-shot press events (true once per physical press).
bool knobPressed();
bool confirmPressed();
bool backPressed();

// One-shot release event + hold duration for the knob -- lets the caller
// distinguish short press (act on release) from long press (act while held).
bool     knobReleased();
uint32_t knobHeldMs();     // 0 when not held

// How long BACK has been held down, in ms (0 when not held).
uint32_t backHeldMs();
