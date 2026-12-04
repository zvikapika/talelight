#pragma once
// FW 3.7.39: setup()'s step order and the screen-on rules around activation
// (pure logic, no Arduino; native-tested in test/test_boot_seq).
//
// Up to 3.7.38 every wake ran SD mount -> /config/device.json -> SD catalog
// -> console -> encoder -> OLED -> Wi-Fi config -> list, and only then drew a
// screen: any slow SD work (a failing card: tens of seconds, see sd_guard.h)
// kept the OLED dark and the knob dead. From 3.7.39 an interactive wake
// (power-on/reset, knob, touch / GPIO34) brings the encoder and the OLED up
// FIRST and draws the screen that tells the user what to do (the activation
// screen while the key isn't activated -- it lives in RTC memory, no SD
// needed), and only then touches the SD card. Timer wakes (background syncs)
// keep the old order: nobody is looking, and the silent sync never powers the
// panel.
#include <stdint.h>

enum BootWake : uint8_t { BW_COLD = 0, BW_KNOB, BW_TOUCH, BW_TIMER };

enum BootEarlyScreen : uint8_t {
  BES_NONE = 0,     // nothing before the SD work (screen stays as it is)
  BES_ACTIVATION,   // the activation screen (code / instructions)
  BES_STARTING,     // cold boot: "Starting..." (the sync's screens follow)
};

enum BootStep : uint8_t {
  BS_ENCODER = 0,   // encoder ISR + buttons (+ swallow the wake press)
  BS_OLED,          // I2C + panel init
  BS_EARLY_UI,      // draw BootPlan.early
  BS_SD_MOUNT,      // setupSD(): mount (one quick retry), fail-fast guard
  BS_SD_CONFIG,     // /config/device.json -> touch sensitivity + input
  BS_CATALOG,       // SD catalog open / migrate
  BS_CONSOLE,       // serial debug console
  BS_SD_HINT,       // "SD card problem" hint when the card failed
  BS_NET_CFG,       // Wi-Fi config + callbacks (no connect)
  BS_VIEW,          // list view from the catalog
  BS_COUNT
};

struct BootPlanIn {
  BootWake wake;
  bool silentSync;        // hourly silent sync (timer): no OLED at all
  bool needsActivation;   // deviceAuthNeedsActivation() (RTC state; 3.7.45: restored from NVS after a reset)
  bool postOta;           // first boot after an OTA (draws "Updated to" itself)
};

struct BootPlan {
  BootEarlyScreen early;
  bool    uiFirst;               // screen + input before any SD work
  uint8_t n;
  BootStep steps[BS_COUNT];
};

BootPlan bootPlan(const BootPlanIn &in);
const char *bootStepName(uint8_t s);
// Index of step s in the plan, -1 if absent.
int bootStepIndex(const BootPlan &p, BootStep s);

// How long the screen may stay on without input before it goes dark (and,
// with the lamp off, the light sleeps). The activation screen (QR / code /
// instructions) stays at least ACTIVATION_SCREEN_MIN_MS (Zvika 2026-11-30:
// 2 minutes), independent of the owner's shorter "screen off after".
static const uint32_t ACTIVATION_SCREEN_MIN_MS = 120000UL;
uint32_t screenOffAfterMs(uint32_t cfgOledTimeoutSec, bool activationScreenShown);
