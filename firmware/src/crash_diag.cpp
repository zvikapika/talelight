// Crash / reset diagnostics -- see crash_diag.h.
#include "crash_diag.h"
#include "remote_log.h"
#include "log_util.h"
#include <esp_attr.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <esp_core_dump.h>   // 3.7.39: report a saved core dump (coredump partition)
#define CRASH_BT_DEPTH 5

struct CrashRtc {
  uint32_t magic;
  uint32_t boots;          // boots since the last real power-up (deep-sleep wakes included)
  uint8_t  stage;
  uint8_t  pad[3];
  uint32_t stageMs;        // millis() when `stage` was set
  // Filled by the panic hook:
  uint32_t pMagic;
  uint32_t pc, uptimeMs;
  uint8_t  core, nbt, corrupt, pad2;
  uint32_t bt[CRASH_BT_DEPTH];
  char     reason[32];
};
static const uint32_t CRASH_MAGIC = 0xC7A5D1A6u;
static const uint32_t PANIC_MAGIC = 0x9A41C0DEu;
static RTC_NOINIT_ATTR CrashRtc sCrash;

const char *crashStageName(uint8_t s) {
  switch (s) {
    case CS_NONE: return "none";
    case CS_BOOT: return "boot";
    case CS_RAIL_ON: return "rail_on_ramp";
    case CS_RAIL_ON_DONE: return "rail_on";
    case CS_SD: return "sd_init";
    case CS_OLED: return "oled_init";
    case CS_AUDIO: return "audio_init";
    case CS_LOOP: return "loop";
    case CS_SYNC_WIFI: return "sync_wifi";
    case CS_SYNC_HTTP: return "sync_http";
    case CS_SYNC_DOWNLOAD: return "sync_download";
    case CS_SYNC_RLOG: return "sync_rlog";
    case CS_SYNC_OTA: return "sync_ota";
    case CS_SYNC_CAL: return "sync_cal";
    case CS_PLAY: return "play";
    case CS_SLEEP: return "sleep_entry";
    case CS_RAIL_OFF: return "rail_off";
    case CS_TOUCH_ARM: return "touch_arm";
  }
  return "?";
}

void crashStage(CrashStage s) {
  sCrash.stage = (uint8_t)s;
  sCrash.stageMs = (uint32_t)millis();
}

// ── Panic hook ──────────────────────────────────────────────────────────────
// The Arduino core already wraps esp_panic_handler (esp32-hal-misc.c) and
// offers set_arduino_panic_handler(): it walks the backtrace itself and calls
// us with the PC, reason string and up to 60 frames, then ESP-IDF's normal
// panic handler prints and resets as before. Only RTC memory is written here.
static void onPanic(arduino_panic_info_t *info, void *) {
  sCrash.pMagic = PANIC_MAGIC;
  sCrash.uptimeMs = (uint32_t)(esp_timer_get_time() / 1000);
  sCrash.core = (uint8_t)info->core;
  sCrash.pc = (uint32_t)info->pc;
  sCrash.corrupt = info->backtrace_corrupt ? 1 : 0;
  sCrash.nbt = 0;
  // backtrace[0] is the faulting PC itself; keep the callers after it.
  for (uint8_t i = 1; i < info->backtrace_len && sCrash.nbt < CRASH_BT_DEPTH; i++)
    sCrash.bt[sCrash.nbt++] = info->backtrace[i];
  const char *r = info->reason ? info->reason : "";
  size_t i = 0;
  for (; i + 1 < sizeof(sCrash.reason) && r[i]; i++) sCrash.reason[i] = r[i];
  sCrash.reason[i] = 0;
}

// Panic reason string -> short code for the remote log (see panicKindName()).
static uint8_t panicKind(const char *r) {
  static const char *const kinds[] = {"LoadProhibited", "StoreProhibited", "InstrFetchProhibited",
                                      "IllegalInstruction", "LoadStoreAlignment", "IntegerDivideByZero",
                                      "abort", "Interrupt wdt", "Task watchdog", "Cache", "Double exception",
                                      "Stack canary", "Unhandled debug"};
  for (uint8_t k = 0; k < sizeof(kinds) / sizeof(*kinds); k++)
    if (strstr(r, kinds[k])) return k + 1;
  return 0xFE;   // other
}

const char *panicKindName(uint8_t k) {
  switch (k) {
    case 1: return "LoadProhibited"; case 2: return "StoreProhibited"; case 3: return "InstrFetchProhibited";
    case 4: return "IllegalInstruction"; case 5: return "LoadStoreAlignment"; case 6: return "IntegerDivideByZero";
    case 7: return "abort"; case 8: return "int_wdt"; case 9: return "task_wdt"; case 10: return "cache_error";
    case 11: return "double_exception"; case 12: return "stack_overflow"; case 13: return "debug_exception";
    case 0xFE: return "other"; case 0xFF: return "none";
  }
  return "?";
}

// 3.7.22: esp_reset_reason() (esp_reset_reason_t, esp_system.h) as a name for
// the Serial line -- 9 is ESP_RST_BROWNOUT, not the ROM's RESET_REASON enum.
const char *resetReasonName(int r) {
  switch (r) {
    case ESP_RST_UNKNOWN: return "UNKNOWN"; case ESP_RST_POWERON: return "POWERON";
    case ESP_RST_EXT: return "EXT"; case ESP_RST_SW: return "SW"; case ESP_RST_PANIC: return "PANIC";
    case ESP_RST_INT_WDT: return "INT_WDT"; case ESP_RST_TASK_WDT: return "TASK_WDT";
    case ESP_RST_WDT: return "WDT"; case ESP_RST_DEEPSLEEP: return "DEEPSLEEP";
    case ESP_RST_BROWNOUT: return "BROWNOUT"; case ESP_RST_SDIO: return "SDIO";
    default: return "?";
  }
}

// ── Boot ────────────────────────────────────────────────────────────────────
uint32_t crashDiagBoot(int resetReason) {
  bool valid = sCrash.magic == CRASH_MAGIC;
  if (!valid) {   // real power-up (RTC memory is garbage) or first 3.7.13 boot
    memset(&sCrash, 0, sizeof(sCrash));
    sCrash.magic = CRASH_MAGIC;
  }
  bool panicked = valid && sCrash.pMagic == PANIC_MAGIC;
  uint8_t prevStage = valid ? sCrash.stage : CS_NONE;

  if (valid && resetReason != ESP_RST_DEEPSLEEP) {
    sCrash.reason[sizeof(sCrash.reason) - 1] = 0;
    uint8_t kind = panicked ? panicKind(sCrash.reason) : 0xFF;
    int32_t v[] = {resetReason, (int32_t)sCrash.stageMs, panicked ? (int32_t)sCrash.uptimeMs : -1,
                   (int32_t)sCrash.boots, panicked ? (int32_t)sCrash.pc : 0,
                   panicked ? (int32_t)sCrash.core : -1, panicked ? (int32_t)sCrash.corrupt : -1,
                   0, 0, 0, 0, 0};
    for (uint8_t i = 0; panicked && i < sCrash.nbt && i < CRASH_BT_DEPTH; i++) v[7 + i] = (int32_t)sCrash.bt[i];
    remoteLogAdd(RL_CRASH, prevStage, kind, v, sizeof(v) / sizeof(*v));
    LOGF("[crash] previous run ended by reset_reason=%d (%s) in stage '%s' (set at %lu ms)%s\n", resetReason,
         resetReasonName(resetReason), crashStageName(prevStage), (unsigned long)sCrash.stageMs, panicked ? " -- PANIC:" : "");
    // 3.7.39: units USB-flashed with the 3.7.39 partition table have a 64 KB
    // coredump partition (was the unused spiffs one): a panic leaves an ELF
    // core dump there. Read it over USB: esptool read-flash 0x3F0000 0x10000
    // core.bin, then espcoredump.py info_corefile -t raw -c core.bin firmware.elf.
    // OTA-only units keep the old table (no dump; the ROM-log line
    // "No core dump partition found!" is harmless there).
    {
      size_t cdAddr = 0, cdSize = 0;
      if (esp_core_dump_image_get(&cdAddr, &cdSize) == ESP_OK && cdSize > 0)
        LOGF("[crash] core dump in flash: %u bytes at 0x%06x\n", (unsigned)cdSize, (unsigned)cdAddr);
    }
    if (panicked) {
      LOGF("[crash] '%s' pc=0x%08lx core=%u at %lu ms, bt:", sCrash.reason, (unsigned long)sCrash.pc,
           sCrash.core, (unsigned long)sCrash.uptimeMs);
      for (uint8_t i = 0; i < sCrash.nbt && i < CRASH_BT_DEPTH; i++) LOGF(" 0x%08lx", (unsigned long)sCrash.bt[i]);
      LOGLN("");
    }
  }

  set_arduino_panic_handler(onPanic, nullptr);
  sCrash.pMagic = 0;
  sCrash.boots++;
  crashStage(CS_BOOT);
  return sCrash.boots;
}
