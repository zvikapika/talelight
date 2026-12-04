// sd_guard.cpp -- see sd_guard.h.
#include "sd_guard.h"

void SdGuard::reset() {
  mounted_ = dead_ = false;
  consecutive_ = 0;
  failsTotal_ = 0;
  failMs_ = ops_ = 0;
}

bool SdGuard::fail(uint32_t ms) {
  if (dead_) return false;
  if (consecutive_ < 255) consecutive_++;
  if (failsTotal_ < 0xFFFF) failsTotal_++;
  failMs_ += ms;
  if (consecutive_ >= cfg_.maxFails || failMs_ >= cfg_.failBudgetMs) {
    dead_ = true;
    return true;
  }
  return false;
}

bool SdGuard::allowReinit() {
  if (dead_) return false;
  if (!mounted_) return true;
  ops_++;
  fail(0);
  return false;
}

bool SdGuard::note(bool ok, uint32_t ms) {
  ops_++;
  if (ok) { consecutive_ = 0; return false; }
  return fail(ms);
}

const char *sdFaultName(uint8_t f) {
  switch (f) {
    case SDF_NONE:    return "none";
    case SDF_NO_CARD: return "no card";
    case SDF_IO:      return "unreadable";
    default:          return "?";
  }
}

bool sdMountRetryWorthIt(uint32_t firstAttemptMs, uint32_t retryIfUnderMs) {
  return firstAttemptMs < retryIfUnderMs;
}
