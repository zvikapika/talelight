#pragma once
#include <Arduino.h>
#include <esp_heap_caps.h>
#include "constants.h"

// Compile-time-gated serial logging. With LOG_ENABLED (constants.h) the macros
// forward to Serial; with it 0 they expand to nothing, so the format strings
// drop out of flash and the port stays silent in production. All firmware
// logging AND the SD debug console go through this gate -- flip one flag to
// silence everything.
#if LOG_ENABLED
  #define LOG_INIT()   do { Serial.begin(LOG_BAUD); } while (0)
  #define LOGF(...)    Serial.printf(__VA_ARGS__)
  #define LOGLN(...)   Serial.println(__VA_ARGS__)
  #define LOGP(...)    Serial.print(__VA_ARGS__)
#else
  #define LOG_INIT()   do {} while (0)
  #define LOGF(...)    do {} while (0)
  #define LOGLN(...)   do {} while (0)
  #define LOGP(...)    do {} while (0)
#endif

// One-off diagnostic (see the "PCBv3 sync comes back empty" investigation):
// logs total free heap AND the largest single contiguous free block --
// `largest` is the number that actually predicts an xTaskCreate failure
// (ESP-IDF's allocator never compacts, so `free` can look healthy while
// fragmentation leaves no block big enough for a task's stack). Forwards
// through LOGF, so it compiles out entirely under LOG_ENABLED=0 same as
// every other log macro here.
#define LOG_HEAP(tag) LOGF("[heap] %s: free=%u largest=%u\n", tag, \
  (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT), \
  (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT))
