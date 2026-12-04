// boot_seq.cpp -- see boot_seq.h.
#include "boot_seq.h"

static void add(BootPlan &p, BootStep s) { if (p.n < BS_COUNT) p.steps[p.n++] = s; }

BootPlan bootPlan(const BootPlanIn &in) {
  BootPlan p = {};
  if (in.wake == BW_TIMER) {
    // Background sync: the 3.7.38 order (no screen to hurry for).
    p.early = BES_NONE;
    p.uiFirst = false;
    add(p, BS_SD_MOUNT); add(p, BS_SD_CONFIG); add(p, BS_CATALOG); add(p, BS_CONSOLE);
    add(p, BS_ENCODER);
    if (!in.silentSync) add(p, BS_OLED);
    add(p, BS_NET_CFG); add(p, BS_VIEW);
    return p;
  }
  p.uiFirst = true;
  // 3.7.45: cold boots (power-on / reset) draw "Starting..." (their sync and
  // its home screen follow at once) and a post-OTA boot draws "Updated to"
  // itself; since the activation state survives resets (activation_state.h)
  // it would otherwise flash the activation screen before those.
  if (in.wake == BW_COLD) p.early = in.postOta ? BES_NONE : BES_STARTING;
  else if (in.needsActivation) p.early = BES_ACTIVATION;   // knob, touch
  else p.early = BES_NONE;
  add(p, BS_ENCODER); add(p, BS_OLED); add(p, BS_EARLY_UI);
  add(p, BS_SD_MOUNT); add(p, BS_SD_CONFIG); add(p, BS_CATALOG); add(p, BS_CONSOLE);
  add(p, BS_SD_HINT);
  add(p, BS_NET_CFG); add(p, BS_VIEW);
  return p;
}

const char *bootStepName(uint8_t s) {
  static const char *const k[BS_COUNT] = {"encoder", "oled", "ui", "sd", "cfg", "cat", "console", "sdhint",
                                          "netcfg", "view"};
  return s < BS_COUNT ? k[s] : "?";
}

int bootStepIndex(const BootPlan &p, BootStep s) {
  for (int i = 0; i < p.n; i++) if (p.steps[i] == s) return i;
  return -1;
}

uint32_t screenOffAfterMs(uint32_t cfgOledTimeoutSec, bool activationScreenShown) {
  const uint32_t cfg = cfgOledTimeoutSec * 1000UL;
  if (activationScreenShown && cfg < ACTIVATION_SCREEN_MIN_MS) return ACTIVATION_SCREEN_MIN_MS;
  return cfg;
}
