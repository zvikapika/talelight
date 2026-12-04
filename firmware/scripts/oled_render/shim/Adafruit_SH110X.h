#pragma once
// Host shim: the SH1106 driver becomes a 128x64 1-bit canvas whose buffer
// the render harness dumps. display() counts frames; nothing is sent.
#include <Adafruit_GFX.h>
#include <Wire.h>

#define SH110X_BLACK 0
#define SH110X_WHITE 1
#define SH110X_DISPLAYOFF 0xAE
#define SH110X_DISPLAYON 0xAF

class Adafruit_SH1106G;
void harnessRegisterDisplay(Adafruit_SH1106G *d);

class Adafruit_SH1106G : public GFXcanvas1 {
public:
  Adafruit_SH1106G(uint16_t w, uint16_t h, TwoWire *, int8_t = -1) : GFXcanvas1(w, h) {
    harnessRegisterDisplay(this);
  }
  bool begin(uint8_t = 0x3C, bool = true) { return true; }
  void clearDisplay() { fillScreen(0); }
  void display() { frames++; }
  void oled_command(uint8_t) {}
  int frames = 0;
};

// The harness reads the canvas through this (common_oled_util keeps its
// display object private; it is the only Adafruit_SH1106G ever constructed).
Adafruit_SH1106G *harnessDisplay();
