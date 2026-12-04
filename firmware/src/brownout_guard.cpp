// Brownout-detector hold -- see brownout_guard.h.
#include "brownout_guard.h"
#include <esp_timer.h>
#include <soc/rtc_cntl_reg.h>
#include <freertos/FreeRTOS.h>

static portMUX_TYPE sMux = portMUX_INITIALIZER_UNLOCKED;
static esp_timer_handle_t sTimer = nullptr;
static int64_t sDeadlineUs = 0;   // esp_timer_get_time() when the hold ends
static volatile bool sHeld = false;

static void arm(int64_t inUs) {
  if (!sTimer) return;
  esp_timer_stop(sTimer);   // ESP_ERR_INVALID_STATE if not running: fine
  esp_timer_start_once(sTimer, inUs > 1000 ? (uint64_t)inUs : 1000ULL);
}

// esp_timer task. Re-enables the detector only if no later hold arrived; the
// deadline check and the register write are one critical section, so a hold
// taken meanwhile on the main task can't be undone here.
static void onTimer(void *) {
  int64_t remain;
  portENTER_CRITICAL(&sMux);
  remain = sDeadlineUs - esp_timer_get_time();
  if (remain <= 0) {
    SET_PERI_REG_MASK(RTC_CNTL_BROWN_OUT_REG, RTC_CNTL_BROWN_OUT_ENA);
    sHeld = false;
  }
  portEXIT_CRITICAL(&sMux);
  if (remain > 0) arm(remain);   // extended meanwhile: wait for the new deadline
}

void brownoutHoldFor(uint32_t ms) {
  if (!sTimer) {
    esp_timer_create_args_t args = {};
    args.callback = onTimer;
    args.name = "bo_hold";
    if (esp_timer_create(&args, &sTimer) != ESP_OK) sTimer = nullptr;
    // No timer: the detector stays off for the rest of this run (the old
    // common-util behaviour on the same failure) rather than risking a loop.
  }
  const int64_t until = esp_timer_get_time() + (int64_t)ms * 1000;
  bool extended = false;
  portENTER_CRITICAL(&sMux);
  CLEAR_PERI_REG_MASK(RTC_CNTL_BROWN_OUT_REG, RTC_CNTL_BROWN_OUT_ENA);
  sHeld = true;
  if (until > sDeadlineUs) { sDeadlineUs = until; extended = true; }
  portEXIT_CRITICAL(&sMux);
  if (extended) arm(until - esp_timer_get_time());
}

bool brownoutHeld() { return sHeld; }
