#pragma once
// FW 3.7.39: fail-fast guard for the SD card (pure logic, no Arduino; native-
// tested in test/test_boot_seq).
//
// Why: arduino-esp32's SPI SD driver (libraries/SD/src/sd_diskio.cpp) has no
// overall timeout. A card that mounted but then stops answering costs, PER
// FatFs call: ff_sd_status() -> SEND_STATUS (sdCommand: 3 tries x delay(100)
// + sdSelectCard()'s sdWait(500)) -> STA_NOINIT -> FatFs re-runs
// disk_initialize() = ff_sd_initialize(): 2x GO_IDLE (sdWait 500 ms each),
// then the ACMD41 loop for up to sd_op_cond_timeout_ms = 3000 ms (and CMD1
// for another 3000 ms on a card without SEND_IF_COND). Sector reads/writes
// retry 3x on top. That is ~1-7 s per SD.exists()/open()/mkdir(); FW 3.7.38's
// boot made ~11 such calls (loadTouchSensitivity() 5, catBegin() ~6) BEFORE
// the OLED came up: 47.6 s of dark screen on Zvika's unit with a bad card.
//
// sd_util.cpp wraps the driver's ff_diskio callbacks (after the mount) and
// asks this guard before every disk op:
//  - after the mount the driver is never re-initialised within a wake
//    (allowReinit() = false, counted as a failure): a card that dropped out
//    stays out until the next wake re-mounts it;
//  - a failed op is allowed ONE retry (maxFails = 2 consecutive failures), and
//    failing ops may cost at most failBudgetMs in total; then the guard
//    latches DEAD and every further op fails at once (no SPI traffic).
//  - any successful op resets the consecutive-failure count.
#include <stdint.h>

struct SdGuardCfg {
  uint8_t  maxFails     = 2;      // consecutive failed disk ops -> dead
  uint32_t failBudgetMs = 1500;   // total time spent in failed ops -> dead
};

class SdGuard {
 public:
  void configure(const SdGuardCfg &c) { cfg_ = c; }
  void reset();
  // The mount succeeded: from now on a re-init request is a failure.
  void markMounted() { mounted_ = true; }
  bool mounted() const { return mounted_; }
  // Before a disk op: false = fail it at once without touching the card.
  bool allowOp() const { return !dead_; }
  // FatFs asked to re-initialise the card (its status said NOINIT). Before
  // the mount: allowed. After: refused and counted as a failure.
  bool allowReinit();
  // After a disk op: its result and duration. Returns true when THIS call
  // latched the guard dead (log once).
  bool note(bool ok, uint32_t ms);
  bool dead() const { return dead_; }
  uint16_t failures() const { return failsTotal_; }
  uint32_t failMs() const { return failMs_; }
  uint32_t ops() const { return ops_; }
 private:
  bool fail(uint32_t ms);
  SdGuardCfg cfg_;
  bool mounted_ = false, dead_ = false;
  uint8_t consecutive_ = 0;
  uint16_t failsTotal_ = 0;
  uint32_t failMs_ = 0, ops_ = 0;
};

// What the light tells the user (OLED hint) and the log.
enum SdFault : uint8_t {
  SDF_NONE = 0,
  SDF_NO_CARD,      // mount failed (twice): no card, unformatted, not FAT32, contacts
  SDF_IO,           // mounted, then reads/writes failed: card failing / unreadable
};
const char *sdFaultName(uint8_t f);   // "none" / "no card" / "unreadable"
// The mount is retried once, but only when the first attempt failed quickly
// (a slow failure means the card answers and then times out -- a second try
// would only double the wait).
bool sdMountRetryWorthIt(uint32_t firstAttemptMs, uint32_t retryIfUnderMs);
