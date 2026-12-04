#pragma once
// led_frame_gate -- v2.2.0: decides whether a rendered LED frame is sent.
//
// Pure C++ (no Arduino, no NeoPixelBus), so it runs in host-native unit tests.
// LedStrip uses it when setFrameLimit() was called; without that call LedStrip
// behaves exactly as v2.1.x (every tick() sends a frame).
//
// Two independent rules, checked in this order:
//   1. skipUnchanged: a frame byte-identical to the last frame SENT is never
//      sent again (a steady lamp = zero transmissions). invalidate() forgets
//      the last frame, for when the strip's real state changed behind the
//      gate's back (strip power cycled, bus written directly).
//   2. minIntervalMs: a changed frame is sent at most once per interval
//      (33 ms = 30 fps). A frame that has to wait is DEFERRED: the caller keeps
//      rendering on its own schedule and the newest frame goes out once the
//      interval is over (LedStrip::flush() waits for it explicitly).
//
// Effects stay time-based (they render from the elapsed ms on every tick), so
// the cap only changes how often a frame is sampled, never the speed.

#include <stddef.h>
#include <stdint.h>

enum LedFrameVerdict : uint8_t {
  LED_FRAME_SEND = 0,   // send it now
  LED_FRAME_SAME,       // identical to the last frame sent: nothing to do
  LED_FRAME_DEFER,      // changed, but the min interval since the last send isn't over
};

class LedFrameGate {
public:
  LedFrameGate() {}
  ~LedFrameGate();
  LedFrameGate(const LedFrameGate &) = delete;
  LedFrameGate &operator=(const LedFrameGate &) = delete;

  // frameBytes = size of one frame (pixels x 3). minIntervalMs 0 = no rate cap.
  // Returns false if the last-frame copy can't be allocated (the gate then
  // stays disabled: every frame is sent, v2.1.x behaviour).
  bool configure(size_t frameBytes, uint16_t minIntervalMs, bool skipUnchanged);
  bool enabled() const { return _bytes != 0 && (_minIntervalMs != 0 || _skipUnchanged); }
  uint16_t minIntervalMs() const { return _minIntervalMs; }

  // The verdict for `frame` (frameBytes long) at nowMs. Pure: no state change.
  LedFrameVerdict check(const uint8_t *frame, uint32_t nowMs) const;
  // check() plus the bookkeeping: SEND records the frame as sent (the caller
  // must then actually send it), SAME clears a pending frame, DEFER sets it.
  // Counts each outcome.
  LedFrameVerdict offer(const uint8_t *frame, uint32_t nowMs);

  // ms until a deferred frame may go out (0 = now / nothing deferred).
  uint32_t waitMs(uint32_t nowMs) const;
  // A changed frame is waiting for the interval to end.
  bool pending() const { return _pending; }

  // Forget the last frame sent: the next frame is sent even if identical
  // (the rate cap still applies).
  void invalidate() { _haveLast = false; }

  // Counters since configure().
  uint32_t sent() const { return _sent; }
  uint32_t sameSkipped() const { return _same; }
  uint32_t deferred() const { return _deferred; }

private:
  uint8_t *_last = nullptr;
  size_t   _bytes = 0;
  uint16_t _minIntervalMs = 0;
  bool     _skipUnchanged = false;
  bool     _haveLast = false;
  bool     _haveSentTime = false;
  bool     _pending = false;
  uint32_t _lastSentMs = 0;
  uint32_t _sent = 0, _same = 0, _deferred = 0;
};
