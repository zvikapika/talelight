#pragma once
// Host shim for the OLED render harness (scripts/oled_render): just enough
// of the Arduino core for Adafruit_GFX.cpp + common_oled_util.cpp to compile
// and run on the Mac. Not used by any firmware build.
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <math.h>

#ifndef ARDUINO
#define ARDUINO 100
#endif
#define PROGMEM
#define pgm_read_byte(addr) (*(const unsigned char *)(addr))
#define pgm_read_word(addr) (*(const unsigned short *)(addr))
#define pgm_read_dword(addr) (*(const unsigned long *)(addr))
#define pgm_read_ptr(addr) (*(void *const *)(addr))

typedef bool boolean;
typedef uint8_t byte;

#ifndef constrain
#define constrain(amt, low, high) ((amt) < (low) ? (low) : ((amt) > (high) ? (high) : (amt)))
#endif

uint32_t millis();
#ifndef radians
#define radians(deg) ((deg) * 0.017453292519943295)
#endif

class __FlashStringHelper;

class String {
public:
  String(const char *s = "") : s_(s ? s : "") {}
  const char *c_str() const { return s_; }
  unsigned length() const { return (unsigned)strlen(s_); }
private:
  const char *s_;
};

#include "Print.h"
