#pragma once
// 3.7.41: ev=ledtx -- LED strip frames sent per second while awake, one value
// per minute (pure, host-native tested: test/test_led_frames).
//
// The caller polls with the strip's cumulative counters (frames sent, frames
// skipped as unchanged, frames deferred by the 30 fps cap) from loop(). Every
// LEDTX_REC_MINUTES minutes a record is complete; flush() returns the minutes
// so far plus the running minute (at sleep). Values are averages over each
// minute (frames * 10 / seconds: tx/s x10), so a late poll (a blocking
// animation, a sync) only stretches a minute, it doesn't lose frames.
// peakFps = most frames in any poll window of >= 1 s (windows close at the
// first poll after 1 s, so a burst inside a blocking call is averaged over
// that call).
#include <stdint.h>

#define LEDTX_REC_MINUTES 7

struct LedTxRecord {
  uint32_t startUptimeS;              // uptime at the start of the first minute
  uint8_t  minutes;                   // values in txX10[]
  uint16_t lastLenS;                  // length of the last value's window (60 unless flushed)
  uint32_t peakFps;
  uint32_t frames, same, deferred;    // over the record
  uint32_t txX10[LEDTX_REC_MINUTES];  // frames/s x10, per minute
};

struct LedTxCounters { uint32_t sent, same, deferred; };

class LedTxStats {
public:
  explicit LedTxStats(uint32_t minuteMs = 60000) : _minuteMs(minuteMs) {}
  void begin(uint32_t nowMs, const LedTxCounters &c);
  bool started() const { return _started; }
  // True (and *out filled) when LEDTX_REC_MINUTES minutes are complete.
  bool poll(uint32_t nowMs, const LedTxCounters &c, LedTxRecord *out);
  // The minutes so far plus the running minute (if it is >= 1 s long).
  // False if there is nothing to report. Restarts at nowMs.
  bool flush(uint32_t nowMs, const LedTxCounters &c, LedTxRecord *out);

private:
  void closeMinute(uint32_t nowMs, const LedTxCounters &c);
  void emit(LedTxRecord *out, uint32_t nowMs, const LedTxCounters &c);

  uint32_t _minuteMs;
  bool     _started = false;
  uint32_t _recStartMs = 0;
  LedTxCounters _recStart{0, 0, 0};
  uint32_t _minStartMs = 0, _minStartSent = 0;
  uint32_t _secStartMs = 0, _secStartSent = 0;
  uint32_t _peak = 0;
  uint8_t  _n = 0;
  uint16_t _lastLenS = 0;
  uint32_t _txX10[LEDTX_REC_MINUTES] = {0};
};
