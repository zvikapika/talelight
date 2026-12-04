#pragma once
// Crash / reset diagnostics (FW 3.7.13). The 3.7.12 remote logs showed
// PANIC (reset_reason 4) and POWERON resets, but nothing about where they
// happened: RTC_DATA_ATTR memory (the remote-log ring included) is reloaded
// by the bootloader on every non-deep-sleep reset, so the records of the
// crashed session were lost too.
//
//  - crashStage(): a breadcrumb in RTC_NOINIT memory (survives panic,
//    watchdog, software and brownout resets; garbage after a real power-up,
//    caught by a magic). The firmware marks the risky steps (rail switching,
//    SD/OLED/audio bring-up, each sync stage, sleep entry).
//  - A panic hook (the Arduino core's set_arduino_panic_handler(), which runs
//    from its own esp_panic_handler wrapper before ESP-IDF's normal handler
//    prints and resets) stores the faulting PC, the reason and a short
//    backtrace there.
//  - crashDiagBoot() at the next boot turns that into one remote-log record
//    (ev=crash): reset reason, last stage + its uptime, boot counter, and the
//    PCs as hex strings (decode with xtensa-esp32-elf-addr2line -e
//    firmware.elf <pc> <bt...> on the matching build's ELF).
#include <Arduino.h>

enum CrashStage : uint8_t {
  CS_NONE = 0,
  CS_BOOT,           // setup() start
  CS_RAIL_ON,        // rail soft-start ramp running
  CS_RAIL_ON_DONE,   // rail fully on
  CS_SD,             // SD init / catalog load
  CS_OLED,
  CS_AUDIO,          // I2S + decoder bring-up
  CS_LOOP,           // awake, in loop()
  CS_SYNC_WIFI,      // sync: WiFi connect
  CS_SYNC_HTTP,      // sync: reportState / deviceState HTTPS
  CS_SYNC_DOWNLOAD,  // sync: track downloads
  CS_SYNC_RLOG,      // sync: remote-log upload
  CS_SYNC_OTA,       // sync: firmware check / OTA
  CS_SYNC_CAL,       // touch calibration after a sync
  CS_PLAY,           // playback started
  CS_SLEEP,          // goToSleep() entered
  CS_RAIL_OFF,       // rail being switched off (3.7.13-3.7.14: the 1 s off ramp)
  CS_TOUCH_ARM,      // measuring/arming touch wake, about to deep sleep
};
const char *crashStageName(uint8_t s);
const char *panicKindName(uint8_t k);   // RL_CRASH sub2
const char *resetReasonName(int r);     // 3.7.22: esp_reset_reason() -> "BROWNOUT" etc.

// Breadcrumb: cheap (two RTC memory writes), call any time.
void crashStage(CrashStage s);

// Call once, early in setup(): reads what the previous run left behind,
// queues an ev=crash remote-log record for any non-deep-sleep reset that has
// a valid breadcrumb (needs remoteLogBegin() first), then resets the state
// for this run. Returns the boot counter (all boots incl. deep-sleep wakes
// since the last real power-up).
uint32_t crashDiagBoot(int resetReason);
