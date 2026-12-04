#pragma once
// Brownout-detector hold tied to EVENTS, not to boot time (FW 3.7.22).
//
// Up to 3.7.21 setup() called common-util disableBrownoutTemporarily(): the
// detector off for a fixed 3 s from setup() start, re-enabled by a one-shot
// esp_timer no matter what was happening then. The peripheral rail's soft
// start was assumed to run well inside that window. It doesn't when setup()
// is slow before the rail: on a board whose 32.768 kHz crystal never starts,
// rtcClockSelect() waits its full 3000 ms budget on every reset, so the ramp
// began at ~3.1 s, the timer re-armed the detector mid-ramp, the rail inrush
// tripped it (reset_reason 9 = ESP_RST_BROWNOUT in stage 'rail_on_ramp'),
// and the reset brought the same 3 s wait back: a boot loop (the lab light on
// 3.7.21).
//
// brownoutHoldFor(ms) turns the detector off now and keeps it off until at
// least `ms` from now; overlapping holds extend the deadline (never shorten
// it). One shared timer re-enables it at the latest deadline. railSoftOn()
// holds it for the whole ramp + RAIL_BROWNOUT_SETTLE_MS after the rail is
// fully on, wherever and whenever the rail is switched on; setup() keeps the
// old boot grace (BROWNOUT_BOOT_GRACE_MS) through the same mechanism, so the
// two can't re-enable the detector under each other.
//
// Do NOT also call common-util disableBrownoutTemporarily(): its own timer
// would re-enable the detector at its fixed time, inside a rail hold.
#include <Arduino.h>

void brownoutHoldFor(uint32_t ms);
bool brownoutHeld();   // detector currently off by a hold
