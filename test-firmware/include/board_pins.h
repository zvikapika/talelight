#pragma once
// ============================================================================
// soundapp board pin map: the ONE place the test firmware takes pins from.
//
// Board: soundapp carrier ("AudioApp" silk) with a Lolin D32 module (classic
// ESP32-D0WD, 4 MB flash, NO PSRAM). Every revision below shares one GPIO map;
// they differ in what sits behind the pins (see the notes per block and the
// per-revision table at the end of this file).
//
// Sources (read-only, 2026-12-03):
//   TaleLight-nextgen  talelight/firmware/include/constants.h  (FW 3.7.54)
//   TalkieClockie      talkieclockie/firmware/src/constants.h          (FW 1.9.85)
//   exmachina-pcb      soundapp/v3 .. v4.5 (*.kicad_pcb nets, CHANGES.md; v4.4/v4.5 added 2026-12-08)
// ============================================================================

// ── I2S audio: GY-PCM5102 DAC module on J21 -> PAM8403 amp ────────────────
// LCK/DIN/BCK nets. No MCLK (the PCM5102A makes its own from BCK).
#define PIN_I2S_LRCK      4    // LCK net
#define PIN_I2S_DOUT      16   // DIN net
#define PIN_I2S_BCLK      17   // BCK net

// ── WS2812B strip (GRB) on the NEOPIXEL net; strip powered from VBAT_SW ─────
#define PIN_LED           13

// ── Switched rails: POWER_CTRL -> R1 -> Q1 BC847B -> Q2/Q3 AO3401A ─────────
// HIGH = VCC_SW (SD card, OLED header, DAC module, J10.2 up to v4.4) and VBAT_SW (LED
// strip, amp) ON. LOW/floating = off. v4.3+: also drives the /MUTE_N RC
// (amp SHDN after ~63 ms, DAC XSMT after ~135 ms of steady HIGH; discharged
// through D1+R22 in ~0.35 ms when driven LOW).
#define PIN_POWER_CTRL    27

// ── I2C (OLED header). Pull-ups R12 (SDA) / R8 (SCL) 4.7K: to the ALWAYS-ON
// 3V3 (VCC) on v3-v4.4, to VCC_SW on v4.5 (no rail-off back-powering) ─────
#define PIN_I2C_SDA       21
#define PIN_I2C_SCL       14
#define OLED_I2C_ADDR     0x3C  // SH1106 128x64 (TaleLight)

// ── Rotary encoder (TaleLight / StoryBox) ───────────────────────────────────
#define PIN_ENC_A         18   // ENC_A, INPUT_PULLUP
#define PIN_ENC_B         19   // ENC_B, INPUT_PULLUP
#define ENC_COUNTS_PER_DETENT 4

// ── Knob push button: /BTN net on J9, active LOW ────────────────────────────
// GPIO39 is input-only with NO internal pull: needs R10 (v3-v4.1 fitted;
// v4.2/v4.3: bridge 2-pad solder jumper JP3 "BTN39 UP"; v4.4: JP3 0R fitted;
// v4.5: 3-pad JP2 "BTN39", centre + UP factory-bridged by a cuttable neck;
// amendment 3: R10 = 2.2K, so a knob module's own ~10K pull-up to VCC_SW
// leaves /BTN at ~2.7 V (HIGH) with the rail off, not mid-rail).
// RTC_GPIO3 -> ext1 deep-sleep wake (all-low).
#define PIN_KNOB_BTN      39

// ── TaleLight extra buttons (active LOW, internal pull-up) ─────────────────
// Unconnected on v3 (U1 pads GPIO5/GPIO26 are NC); broken out on headers
// from v4 on (nets /GPIO5, /GPIO26).
#define PIN_BACK_BTN      5
#define PIN_CONFIRM_BTN   26

// ── Capacitive touch pad: GPIO15 = T3 (v3-v4.4 only) ────────────────────────
// Classic ESP32: touchRead() DROPS on touch. GPIO15 strap: only silences the
// ROM boot log if low at reset. v4.5: GPIO15 is the USB-present sense below
// (R26/D3/J12 removed): the firmware never touchReads it on a v4.5 board.
#define PIN_TOUCH         15

// ── USB-present sense: GPIO15 (v4.5+) ───────────────────────────────────────
// R27 100K from /5V (the D32's VBUS, before its B5819) to GPIO15, R28 150K +
// C17 100n to GND: ~3.0 V with USB in, ~0 V on the cell. Digital input with
// NO pull (the internal ~45K pull-up would lift a no-USB pin to ~2.2 V).
// GPIO15 = ADC2_CH3 (voltage readable while Wi-Fi is off), RTC_GPIO13.
#define PIN_USB_SENSE     15
#define USB_SENSE_ADC2_CH 3

// ── Digital touch input: /SW net on J10 [1 GND, 2 supply, 3 /SW] ───────────
// TTP223 module OUT, ACTIVE HIGH (module default). Input-only, no internal
// pull: v3-v4.1 R9 10K pull-up fitted (an unplugged module reads HIGH =
// "pressed"); v4.2-v4.4: JP1 "SW34 UP" / JP2 "SW34 DN" (open as shipped; 0R DNP on v4.4);
// v4.5: 3-pad JP1 "SW34" (centre = pin), open as shipped (right for a TTP223).
// J10 pin 2 (the module supply): VCC_SW up to v4.4 (off in deep sleep: power
// the module from J22, always-on 3V3, v4.1+, for the deep-sleep wake).
// v4.5 amendment 2: J10.2 = /TOUCH_PWR from JP5 (silk VCC_SW / TOUCH34_PWR /
// VCC), factory-bridged centre + VCC: the TTP223 is always on. RTC_GPIO4 -> ext0 wake.
#define PIN_DIGITAL_IN    34

// ── microSD (SPI, not SD_MMC) on VCC_SW. No card-detect line ────────────────
#define PIN_SD_MOSI       22
#define PIN_SD_MISO       36   // input-only is fine for MISO
#define PIN_SD_CLK        25
#define PIN_SD_CS         23
#define SD_SPI_HZ         4000000   // the product's bus speed

// ── Battery: Lolin D32 onboard 1:2 divider -> GPIO35 (ADC1_CH7) ────────────
// Pin reads VBAT/2. Read with the legacy adc1_* driver + esp_adc_cal (the
// Arduino 3.x boot path initialises legacy ADC1, so the driver_ng/oneshot
// API would abort with "CONFLICT! driver_ng ..."; TalkieClockie 1.9.76).
#define PIN_BATTERY       35
#define BATTERY_ADC1_CH   7
#define BATTERY_DIVIDER   2

// ── 32.768 kHz crystal Y1: GPIO32 (XTAL_32K_P) / GPIO33 (XTAL_32K_N) ───────
// C2/C3 20 pF; needs the 10M XP-XN bias resistor (hand-fitted on early
// PCBV3 units, per TalkieClockie constants.h).
#define PIN_XTAL_P        32
#define PIN_XTAL_N        33

// ── Not on any GPIO ─────────────────────────────────────────────────────────
// USB 5V (net /5V) feeds the D32's charger/regulator only on v3-v4.4: no GPIO
// senses it there, so "USB present" cannot be measured; a reading near 4.2 V
// with no cell usually means the charger output (see the battery test).
// v4.5: sensed on GPIO15 (PIN_USB_SENSE, `usb` test).
// VCC_SW / VBAT_SW have no ADC divider. 1.2.3: VCC_SW is still readable
// through R6 (10K VCC_SW -> SD_MISO = GPIO36 = ADC1_CH0) while SPI is idle;
// the rail test judges the rail on that. VBAT_SW: only through the LEDs.
// I2C, v3-v4.4: R12/R8 on 3V3 + OLED on VCC_SW back-power VCC_SW (~1.1-1.2 V)
// with the rail off (README "Rail-off back-powering"). v4.5: R12/R8 on
// VCC_SW, so rail-off VCC_SW < 0.1 V and SDA/SCL ~0 V are PASS criteria.

// ============================================================================
// Per-revision notes (what the test firmware has to know)
// ----------------------------------------------------------------------------
// v3   "TalkieClockie-extended_plus". DAC module + plug-in PAM8403 module.
//      GPIO5/GPIO26 NOT connected (no BACK/CONFIRM). R9/R10 fixed pull-ups.
//      DAC XSMT tied to VCC_SW. Expect rail-on/off clicks (no mute).
// v4   ("AudioApp 0.42") broken-out GPIO headers (/GPIO0/2/5/12/13/15/26).
// v4.1 ("AudioApp 0.43") + J22 always-on 3V3 header for the TTP223.
// v4.2 ("AudioApp 0.44") + Q4 reverse-polarity P-FET on the cell input;
//      R9/R10 pull-ups now via OPEN solder jumpers JP1/JP3 (pull-downs
//      R15/R16 via JP2/JP4): bridge JP3 for the knob button, JP2 (or none)
//      for a TTP223.
// v4.3 ("AudioApp 4.3") on-board PAM8403 (U4) + /MUTE_N RC from POWER_CTRL:
//      amp SHDN and DAC XSMT muted while the rail ramps; FW must start I2S
//      silence within ~100 ms of POWER_CTRL high and stop I2S / drive
//      POWER_CTRL LOW >= 1 ms before cutting. Expect NO clicks.
// v4.4 ("AudioApp 4.4", ordered, frozen) v4.3 GPIO map. JP1-JP4 are 0805 0R
//      positions: JP3 BTN39 UP fitted by JLC (knob pull-up), JP1/JP2/JP4 DNP.
// v4.5 ("AudioApp 4.5", soundapp/v4.5/CHANGES.md, ordered 2026-12-08) same
//      GPIO map; R8/R12 I2C pull-ups on VCC_SW; pull select = one bottom
//      3-pad SOLDER jumper per pin: JP1 SW34, JP2 BTN39, centre = pin, UP side
//      -> 10K -> VCC, DN side -> 10K -> GND. Amendment 2 (final): ships
//      pre-configured, every default a cuttable 0.25 mm copper neck: JP2
//      bridged centre+UP (knob pull-up), JP1 open, new JP5 TOUCH PWR on J10.2
//      (pads VCC_SW / TOUCH34_PWR / VCC) bridged centre+VCC (TTP223 always
//      on). Never bridge all three pads. Amendment 3 (BOM only): R10 2.2K.
//      GPIO15 = USB-present sense (native
//      touch gone). 13 dB amp (since v4.4), DW01A/FS8205A (since v4.4).
// ============================================================================
