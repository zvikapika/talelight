# soundapp hardware test firmware

Serial-console firmware that checks every hardware block of a soundapp board (v3, v4, v4.1, v4.2, v4.3, v4.4) with a Lolin D32. It covers both product configurations:

- **TaleLight**: OLED, SD card, encoder and buttons, 13 LEDs.
- **TalkieClockie**: SPIFFS, 8 LEDs, no OLED, SD card or encoder.

This is a **separate PlatformIO project**. It has no publish hook, no OTA and no product libraries, so building it can never touch the OTA fleet. It uses only public registry libraries, so `pio run` works on any machine.

Every pin comes from one header, [`include/board_pins.h`](include/board_pins.h). The header also has notes for each board revision.

> **Status:** the firmware builds and the 16 host tests pass. It boots in Espressif QEMU (`scripts/qemu_smoke.py`), where these work: the console, settings and usage errors, `chip` and `xtal` (QEMU-emulated values), `spiffs` (blank → format → write/verify), the summary table, and the FAIL/SKIP paths of `sd`/`oled`/`knob`/`back`/`encoder`/`din`/`tone_l`.
>
> It has been run on an AudioApp 4.2 board, the board of the TaleLight build. QEMU has no ADC, Wi-Fi, deep sleep or board peripherals, so the QEMU smoke test covers only the console and the FAIL/SKIP paths (the `leds` test stops after its first strip frame there: QEMU does not complete the I2S1 DMA). The 1.1.0 LED patterns and verdicts are covered by the host tests, not yet by a run on a board. The sample output below shows the format.

## Prerequisites

- PlatformIO Core 6.x (`pio`), or the prebuilt image plus `esptool` (v4.x or v5.x; the commands use the underscore spelling both accept).
- A USB cable to the D32. Its CH340 port is `/dev/cu.usbserial-*` on macOS.
  - Opening the port resets the board. That is fine: the banner prints again.
- For the full run, have these ready:
  - a microSD card (FAT32), inserted (TaleLight profile);
  - speakers on J3 (left) and J4 (right);
  - the OLED on the I2C header;
  - the LED strip;
  - the TTP223 module on J10 (signal on pin 3), powered from **J22** (always-on 3V3, v4.1+) for the deep-sleep wake test;
  - the knob/encoder on J9.
  - v4.2+: bridge **JP3** (`BTN39 UP`) for the knob button. A TTP223 needs no jumper (or JP2 `SW34 DN`).
- A cell in the holder, or USB only. With no cell, the battery test reports the charger voltage (WARN).

## Build and flash

```sh
cd test-firmware
pio run                      # build
pio test -e native           # host unit tests (parser, evaluators, summary table)
pio run -t upload            # flash over USB (keeps NVS)
pio device monitor           # 115200 baud
```

### Prebuilt images (`release/`)

| File | Flash with | NVS (Wi-Fi credentials, device keys) |
|---|---|---|
| `soundapp-hwtest-<ver>-factory.bin` | `esptool.py --chip esp32 --port <port> --baud 460800 write_flash 0x0 soundapp-hwtest-<ver>-factory.bin` | **erased** (the image is one block from 0x0, padded with 0xFF). Use it on fresh boards only. |
| `soundapp-hwtest-<ver>/` (bootloader, partitions, boot_app0, firmware) | `./flash-parts.sh <port>` (writes 0x1000 / 0x8000 / 0xe000 / 0x10000) | kept |

- `SHA256SUMS-<ver>` holds the checksums. The 1.1.0 images are also attached to this repo's v1.2 release.
- `scripts/make_release.sh` rebuilds all of these from a clean link.

### Partition table

The partition table is TalkieClockie's: app0 at 0x10000, plus a SPIFFS partition.

- **TalkieClockie unit:** the layout is identical, so its word recordings survive.
- **TaleLight unit:** the SPIFFS slot overlaps TaleLight's (inactive) app1 OTA slot. The TaleLight profile never mounts SPIFFS.
- **After testing a product unit,** flash its product firmware again over USB (`pio run -t upload` in the product repo). That writes the product's own partition table back. NVS is kept either way.

The firmware writes only these:

- its own NVS namespace `hwtest` (the settings below);
- one temporary file on the SD card or SPIFFS, which it deletes;
- a SPIFFS format, but only when the partition is completely erased (a fresh board), so nothing can be lost.

Wi-Fi credentials are never stored (`WiFi.persistent(false)`).

## Console

Commands are typed at 115200 baud and end with Enter (CR or LF). Every test prints its measured values and one line `=> PASS|FAIL|WARN|SKIP|INFO <values>`.

| Command | What it does |
|---|---|
| `help` | the command list, with the current settings |
| `all` | every test of the profile in order. The operator answers `y`/`n`, **Enter alone skips a step**, and `q` aborts. A summary table follows at the end. |
| `all auto` | only the unattended tests (no operator): chip, battery, xtal, i2c, the automatic part of rail, sd/spiffs, wifi, the oled init, sleep_timer |
| `<test>` | one test (names in the next table) |
| `audio` / `inputs` / `sleep` | the test groups tone_l..clicks / encoder..din / sleep_* |
| `summary`, `clear` | print or forget the stored results. They are kept in RTC memory through deep sleep. |
| `profile tl\|tc` | TaleLight or TalkieClockie peripherals (saved) |
| `board v3\|v4\|v4.1\|v4.2\|v4.3\|v4.4` | the revision. It changes expectations only, never pins (saved; default v4.2, the TaleLight board). |
| `vol <0-100>` | tone level as a % of the product's 100 % gain (saved; default 40) |
| `leds <n>` | expected strip length, 1-64 (saved). `leds 0` = not set (the default): the LED test drives 64, the most any product has. `leds` alone runs the LED test. |
| `detents <n>` | encoder clicks to turn each way (saved; default 5) |
| `wifi <ssid> [pass]` | keeps the credentials in RAM only, then runs `wifi_join`. Put an SSID with spaces in quotes. The password is never printed back (the echo shows `****`). |
| `rail on\|off` | POWER_CTRL by hand (on = soft start + I2S silence) |
| `tone <hz> [l\|r\|lr]` | plays a tone until Enter |
| `status`, `reboot` | the settings and the wake/reset cause; a restart |

After `all`, the rail is always off. Tones and LEDs are low by default: LEDs at about 10 % per channel, tones at 40 % of the product's maximum gain.

## Tests and pass criteria

`H` = needs an operator, `Z` = deep-sleeps (the result is recorded after the wake, and `all` continues on its own).

| Test | H | Profile | What it checks | PASS when |
|---|---|---|---|---|
| `chip` | | both | model, revision, cores, flash size/speed, MAC, heap, ADC eFuse calibration, PSRAM | ESP32, ≥ 4 MB flash, heap > 100 KB. PSRAM found = WARN, because the D32 has none. |
| `battery` | | both | VBAT on GPIO35 with the rail off: legacy ADC1 + `esp_adc_cal`, x2 for the divider, as TalkieClockie 1.9.76 does | 3300-4250 mV. 3000-3299 = WARN (low cell). 4251-4500 = WARN (charging, or USB with no cell). < 3000 or > 4500 = FAIL. USB 5V is not wired to any GPIO, so it isn't sensed. |
| `xtal` | | both | 32.768 kHz Y1: enable it, probe it with `rtc_clk_cal()` (a real measurement against the 40 MHz XTAL) for up to 3 s, then calibrate it over 1024 cycles. The RTC slow clock is **not** switched (touch timing), and the oscillator is turned off again. | It locks within 3 s. More than ±100 ppm off = WARN. |
| `i2c` | | both | SDA21/SCL14 idle levels before the bus starts (the pull-ups are on the always-on 3V3), then a scan of 0x01-0x7E with the rail on | Both lines HIGH, and (TaleLight) OLED 0x3C present. TalkieClockie expects no device. |
| `rail` | H (partly) | both | Soft start (150 ms 20 kHz ramp, brownout detector held off). Auto: OLED 0x3C answers with the rail on and not with it off; VBAT sag is logged. Operator: LED 1 lit with the rail on, dark with it off. | The OLED follows the rail, or the operator confirms both LED states. The OLED answering with the rail off too = WARN (back-powered through the pull-ups). |
| `sd` | | TaleLight | SPI SD (CLK25 MISO36 MOSI22 CS23, 4 MHz): mount, type, card/FS size, write 1 MiB, read and verify it, time both, delete | All steps OK. No card = FAIL (there is no card-detect line). Too full = WARN. |
| `spiffs` | | TalkieClockie | mount; if that fails and the partition is completely erased (a fresh board), format it first. Then size and use; write, verify and delete 64 KB. | All steps OK. A partition that holds data but does not mount = FAIL, and it is left untouched. |
| `wifi` | | both | a scan: count, the 8 strongest, the best RSSI | ≥ 1 network, best > -80 dBm (else WARN) |
| `wifi_join` | | both | join with the `wifi` credentials: time, IP, RSSI, channel, BSSID; then disconnect | joined within 20 s. Skipped in `all` unless credentials were set first. |
| `oled` | H (auto: init) | TaleLight | SH1106 @0x3C: border, text and checker pattern; all white; all black; rotated 180°; then display off | the operator confirms all 4 |
| `leds` | H | both | Drives `leds n` LEDs, or 64 when no count is set (see [LED test](#led-test-on-any-strip-length)). 1: red / green / blue / white on every LED. 2: running dots, one lit LED in every 5, all stepping toward the far end. 3: count pattern, dim white with every 5th LED green and (only with `leds n`) LED n red; the operator types how many LEDs are lit. | colours and dots OK, and a count of 1-64. With `leds n` set the count must equal n (13 on a TaleLight, 8 on a TalkieClockie); with no count set it is recorded, not judged. |
| `tone_l` / `tone_r` / `tone_lr` | H | both | 1 kHz on L (J3) / R (J4) / both, until answered | the operator confirms |
| `sweep` | H | both | 100 Hz → 8 kHz exponential sweep in 5 s, repeating | smooth, no rattle or dropouts |
| `hiss` | H | both | I2S running with all-zero samples (DAC and amp un-muted) | the operator hears **no** hiss/hum (y = FAIL). On a board with the plug-in PAM8403 module (v3, v4-v4.2), a hiss that stays while the DAC is silent is most often a faulty amp module: swap in another one. |
| `volume` | H | both | 1 kHz at 10/25/50/75/100 % of the product's max gain: TaleLight 0.1066, TalkieClockie 0.1333 of full scale | five rising steps, no distortion |
| `clicks` | H | both | 3 rail on/off cycles with **A**, the product sequence of TaleLight 3.7.44: ramp, I2S silence started as soon as the rail is fully on (~150 ms after POWER_CTRL rises), then 50 ms zeros → I2S off → 40 ms → POWER_CTRL LOW 5 ms → released. Then 3 cycles with **B**, no sequencing (I2S 500 ms late, rail released while I2S clocks), as a reference. | **A** is click-free. On v4.3+ a click in A = FAIL; before v4.3 (no mute network) a click is expected (INFO). B is recorded for information. |
| `encoder` | H | TaleLight | Gray-code ISR on ENC_A18/ENC_B19 (TaleLight's table). The operator turns N clicks CW and then CCW; each phase ends 1.5 s after the knob stops. | both directions = N detents (4 counts each), CW positive. CW negative = WARN (A/B swapped vs the firmware). A partial detent = WARN. |
| `knob` | H | TaleLight | GPIO39, active LOW, external pull-up: idle level and floating check, then one press + release | idle HIGH and stable, press + release seen. Floating/LOW at idle = FAIL (v4.2+: JP3). |
| `back` / `confirm` | H | TaleLight | GPIO5 / GPIO26, INPUT_PULLUP, active LOW | same as `knob`. SKIP on v3 (those pins aren't connected). |
| `touch` | H | both | GPIO15/T3 with the rail on: untouched mean/sd over 1 s, then hold the pad. It waits for 200 ms under the 10 % line, then takes the touched mean over 0.5 s. | the touched reading is ≥ 10 % below untouched, and the noise is < 1/10 of the drop (else WARN) |
| `din` | H | both | GPIO34 (TTP223 OUT, active HIGH) with the rail on (J10.2 is VCC_SW): idle level, then 3 taps (30 ms debounce) | idle LOW and 3 taps counted |
| `sleep_timer` | Z | both | deep sleep with a 5 s timer | woken by the timer after 4-8 s (RC slow clock) |
| `sleep_din` | H Z | both | ext0 on GPIO34 = HIGH, 30 s timer fallback. The TTP223 must be on J22. | woken by ext0 |
| `sleep_knob` | H Z | TaleLight | ext1 on GPIO39 all-low, 30 s fallback | woken by ext1 |
| `sleep_touch` | H Z | both | touch wake on T3, best effort: the Arduino 3.3 core sets the ESP32 wake threshold from its own benchmark | woken by touch |

The summary ends with `TOTAL n: p PASS, f FAIL, ... -> BOARD FAILED | NO FAILURES`.

### LED test on any strip length

Since 1.1.0 the test drives **64 LEDs** unless `leds n` sets the count (the default was a per-product 16/13/8 before). Every pattern reads the same on a shorter strip, because pixels past the strip's end just go nowhere:

| Step | 13-LED strip, no count set (64 driven) | 13-LED strip after `leds 13` |
|---|---|---|
| 1 colours | all 13 change red → green → blue → white | the same |
| 2 running dots | 2-3 dots (LEDs 1/6/11, 2/7/12, 3/8/13, 4/9, 5/10) step toward the far end; every LED lights once per 5 steps | the same |
| 3 count | 1-4 white, **5 green**, 6-9 white, **10 green**, 11-13 white: two greens = 10, plus 3 = **13**. No red: the red last LED would be LED 64. | the same, but LED 13 is **red**: the strip ends where it should |
| verdict | `PASS colours ok, dots ok; 13 LEDs (no leds N set)` | 13 → PASS; 12 (a dead last LED) → FAIL |

Use `leds 13` (TaleLight) or `leds 8` (TalkieClockie) to have the count checked; `leds 0` goes back to 64. A dark or wrong-coloured LED in step 1 or 2, or the dots stopping part-way along the strip, points to the first bad LED or the joint just before it.

### Not covered (no way to measure it from the MCU)

- USB 5V presence: /5V has no GPIO.
- Real VCC_SW / VBAT_SW voltages: no divider. The rail is proven through the devices on it.
- Charger current, and the reverse-polarity FET (v4.2+).
- The /MUTE_N and XSMT levels (v4.3): heard through `clicks` only.
- Speaker polarity, and audio quality beyond the operator's ear.
- The TTP223's own sensitivity.
- TalkieClockie blocks other than the ones above: its constants show **no** mic, codec or RTC chip. Its "RTC" is the 32 kHz crystal, which `xtal` covers, and its I2C header is for a future screen, which `i2c` scans.

## Board-revision notes

See the end of [`include/board_pins.h`](include/board_pins.h). In short:

| Revision | Notes |
|---|---|
| v3 | no BACK/CONFIRM; fixed pull-ups R9/R10; rail clicks expected |
| v4 / v4.1 | broken-out GPIO headers; J22 always-on 3V3 (v4.1) |
| v4.2 | **the TaleLight board.** Q4 reverse polarity; plug-in PAM8403 module. Pulls via open solder jumpers JP1-JP4: bridge `BTN39 UP` (JP3) for the knob; `SW34 DN` (JP2) or none for a TTP223. No mute network, so a click in `clicks` A is INFO, not FAIL. |
| v4.3 | on-board PAM8403 + /MUTE_N RC: `clicks` sequence A must be silent |

## Sample output (format)

```
soundapp hardware test firmware 1.1.0 (built Dec  3 2026 23:40:00)
profile talelight, board v4.2 -- wake cause 0, reset reason 1
Type `help` for the command list, `all` to test everything.
> all

#### ALL -- profile talelight, board v4.2 ####
...
== battery: VBAT on GPIO35 (calibrated ADC), rail off
  VBAT 3912 mV (raw 2051, cal eFuse Vref), rail off
  USB 5V: not sensed on this board (no GPIO on /5V)
  => PASS  3912 mV
...
== tone_l: 1 kHz left channel (J3)
  [rail] ON (ramp 151 ms, I2S silence +0 ms)
  1 kHz, LEFT (J3), level 40 % (0.0426 FS)
  ? Clean 1 kHz tone from the LEFT speaker (J3) only? [y/n, Enter=skip] y
  [rail] OFF
  => PASS  1kHz L @40%: heard ok
...
== sleep_timer: deep sleep 5 s, timer wake
  ... deep sleep now (timer 5 s). Keep the monitor open.

soundapp hardware test firmware 1.1.0 (...)
profile talelight, board v4.2 -- wake cause 4, reset reason 8

== sleep_timer (after wake): cause timer, slept 5xxx ms
  => PASS  wake timer after 5xxx ms (5000 armed)
continuing `all` at test 26/28
...
SUMMARY  profile talelight, board v4.2, fw 1.1.0
+--------------+------+----------------------------------------------------------+
| test         | res  | measured                                                 |
+--------------+------+----------------------------------------------------------+
| chip         | PASS | ESP32-D0WD-V3 v3.1 4MB ...                               |
| battery      | PASS | 3912 mV                                                  |
...
TOTAL 26: 24 PASS, 0 FAIL, 1 WARN, 1 SKIP, 0 INFO -> NO FAILURES
Rail OFF. Type `help` for commands.
```

## Sources

- Pin map and drivers: TaleLight-nextgen `firmware/include/constants.h` (FW 3.7.54): `rail_power.cpp` / `rail_seq.cpp` / `brownout_guard.cpp` (rail), `rtc_clock.cpp` (crystal) and `encoder_util.cpp`.
- TalkieClockie `firmware/src/constants.h` (FW 1.9.85): battery calibration, LED count, SPIFFS layout.
- `soundapp/v4.x/CHANGES.md` in this repo.
