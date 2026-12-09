# soundapp hardware test firmware

Serial-console firmware that checks every hardware block of a soundapp board (v3, v4, v4.1, v4.2, v4.3, v4.4, v4.5) with a Lolin D32. It covers both product configurations:

- **TaleLight**: OLED, SD card, encoder and buttons, 13 LEDs.
- **TalkieClockie**: SPIFFS, 8 LEDs, no OLED, SD card or encoder.

This is a **separate PlatformIO project**. It has no publish hook, no OTA and no product libraries, so building it can never touch the OTA fleet. It uses only public registry libraries, so `pio run` works on any machine.

Every pin comes from one header, [`include/board_pins.h`](include/board_pins.h). The header also has notes for each board revision.

> **Status:** the firmware builds and the 30 host tests pass. It boots in Espressif QEMU (`scripts/qemu_smoke.py`), where these work: the console, settings and usage errors, `chip` and `xtal` (QEMU-emulated values), `spiffs` (blank → format → write/verify), the summary table, and the FAIL/SKIP paths of `sd`/`oled`/`knob`/`back`/`encoder`/`din`/`tone_l` (up to 1.1.0: since 1.2.0 the boot-time VBAT read of the no-cell guard hangs in QEMU, which has no SAR ADC, so the QEMU smoke test needs 1.1.0 or a build without that read).
>
> **1.4.0** (`levels`, `sleep`, `mute`, `prot`, the final v4.5 texts) is built and host-tested only: it has **not been run on a board yet** (no v4.5 board exists; the v4.2 regression run is on the bench list below).
>
> It has been run on an AudioApp 4.2 board, the board of the TaleLight build (1.2.0: the no-cell guard, `force` and the rail experiment knobs, with no cell; see [Rail soft start](#rail-soft-start-120)). QEMU has no ADC, Wi-Fi, deep sleep or board peripherals, so the QEMU smoke test covers only the console and the FAIL/SKIP paths (the `leds` test stops after its first strip frame there: QEMU does not complete the I2S1 DMA). The 1.1.0 LED patterns and verdicts are covered by the host tests, not yet by a run on a board. The sample output below shows the format.

## Prerequisites

- PlatformIO Core 6.x (`pio`), or the prebuilt image plus `esptool` (v4.x or v5.x; the commands use the underscore spelling both accept).
- A USB cable to the D32. Its CH340 port is `/dev/cu.usbserial-*` on macOS.
  - Opening the port resets the board. That is fine: the banner prints again.
- For the full run, have these ready:
  - a microSD card (FAT32), inserted (TaleLight profile);
  - speakers on J3 (left) and J4 (right);
  - the OLED on the I2C header;
  - the LED strip;
  - the TTP223 module on J10 (signal on pin 3). Its supply for the deep-sleep wake test: **v4.5** J10 pin 2 = `TOUCH34_PWR`, always on as shipped (JP5 bridged to VCC), nothing to wire; **v4.1-v4.4** J10.2 is VCC_SW, so power the module from **J22** (always-on 3V3);
  - the knob/encoder on J9.
  - Jumpers (see [Board v4.5](#board-v45-130-140) and the revision table at the end):
    - v4.2, v4.3: bottom 2-pad **solder** jumpers, all open as shipped. Bridge **JP3** (`BTN39 UP`) for the knob button. A TTP223 needs no jumper (or JP2 `SW34 DN`). One bridge per pin, never UP and DN together.
    - v4.4: 0R positions; JLC fits JP3, so the knob needs nothing.
    - v4.5 (final, amendment 2): **ships pre-configured, nothing to solder.** JP2 `BTN39` is bridged centre + UP (knob pull-up), JP5 (pads `VCC_SW` / `TOUCH34_PWR` / `VCC`) is bridged centre + VCC (TTP223 always on), both through a cuttable copper neck; JP1 `SW34` is open (right for a TTP223). To change a default, cut its neck and solder the other side; never bridge all three pads.
- A cell in the holder, or USB only. With no cell (VBAT above 4.35 V, the D32's charger output) the battery test reports `SKIP no cell`, and every test that switches the rail is skipped (see [No cell: the guard](#no-cell-the-guard-120)).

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

- `SHA256SUMS-<ver>` holds the checksums. The 1.4.0 images are also attached to this repo's v1.7 release.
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
| `all auto` | only the unattended tests (no operator): chip, battery, usb (v4.5: the USB-in part), xtal, levels, i2c, the automatic part of rail, mute, sd/spiffs, wifi, the oled init, sleep_timer, and the quiet (wake-loop) round of `sleep` |
| `<test>` | one test (names in the next table) |
| `audio` / `inputs` / `sleeps` | the test groups tone_l..clicks / encoder..din / sleep_timer..sleep (1.4.0: `sleep` alone is now a test, the group is `sleeps`) |
| `summary`, `clear` | print or forget the stored results. They are kept in RTC memory through deep sleep. |
| `profile tl\|tc` | TaleLight or TalkieClockie peripherals (saved) |
| `board v3\|v4\|v4.1\|v4.2\|v4.3\|v4.4\|v4.5` | the revision. It changes expectations only, never pins (saved). **Default v4.5 since 1.4.0** for a board that never stored one (1.0.2-1.3.0: v4.2); the banner says so when it is the default. A board that stored `board v4.2` keeps it. It also prints the jumper fit, the TTP223 supply and, on v4.5, the GPIO15 / I2C rules. |
| `vol <0-100>` | tone level as a % of the product's 100 % gain (saved; default 40) |
| `leds <n>` | expected strip length, 1-64 (saved). `leds 0` = not set (the default): the LED test drives 64, the most any product has. `leds` alone runs the LED test. |
| `detents <n>` | encoder clicks to turn each way (saved; default 5) |
| `wifi <ssid> [pass]` | keeps the credentials in RAM only, then runs `wifi_join`. Put an SSID with spaces in quotes. The password is never printed back (the echo shows `****`). |
| `rail on [ms]\|off` | POWER_CTRL by hand (on = soft start + I2S silence). `rail on 500` uses a 500 ms ramp for this switch-on only. |
| `rail pulse <us> [n] [gap ms]` | 1.2.1: `n` single on-pulses of `us` µs (no ramp), `gap` ms apart, then the rail is off again. It tells a short from a load (see [Rail soft start](#rail-soft-start-120)). `rail vcc` / `rail vbat` only explain why the two rails can't be switched apart on these boards. |
| `ramp <ms>` | soft-start ramp for the session (default 75 since 1.2.2, TalkieClockie 1.9.90's; TaleLight uses 150; `ramp 0` = hard switch-on). RAM only: a reset or deep-sleep wake goes back to 75. `status` shows the ramp in use. |
| `railhz <hz>` | ramp PWM frequency (default 20000). RAM only. |
| `bo hold\|keep` | brownout detector held off around the ramp (default, as the products) or left on. RAM only. |
| `force [command]` | the next command (or the one given) runs its rail tests although no cell is detected. The USB serial link drops for ~0.3 s at each rail switch-on. |
| `tone <hz> [l\|r\|lr]` | plays a tone until Enter |
| `status`, `reboot` | the settings and the wake/reset cause; a restart |
| `bp` | 1.2.3: rail-off back-powering diagnostic. Prints the pin states as the last command left them, then with the rail off sets one pin group at a time (all released, Wire running, SD 22/23/25 HIGH, then LOW, I2S HIGH, ENC pull-ups) and reads VCC_SW (through R6 on GPIO36), SDA/SCL (digital + SCL in mV on ADC2) and whether 0x3C answers; then rail on for 1 s and the VCC_SW decay over 3 s after rail off. See [Rail-off back-powering](#rail-off-back-powering-123). |
| `prot g1` / `prot g2 [min]` / `prot g2rail [n]` / `prot cut` / `prot off` / `prot clear` | 1.4.0: arm the cell-protection logger (NVS namespace `hwprot`, survives the power loss of a DW01A trip): the G1 boot counter, the G2 load stress (default 10 min) or n hard rail switch-ons (default 200) on the cell, the over-discharge cut-off logger. `prot` alone is the guided test that evaluates them. See [Battery protection gates](#battery-protection-gates-g1-g3-140). |

After `all`, the rail is always off. Tones and LEDs are low by default: LEDs at about 10 % per channel, tones at 40 % of the product's maximum gain.

## Tests and pass criteria

`H` = needs an operator, `Z` = deep-sleeps (the result is recorded after the wake, and `all` continues on its own).

| Test | H | Profile | What it checks | PASS when |
|---|---|---|---|---|
| `chip` | | both | model, revision, cores, flash size/speed, MAC, heap, ADC eFuse calibration, PSRAM | ESP32, ≥ 4 MB flash, heap > 100 KB. PSRAM found = WARN, because the D32 has none. |
| `battery` | | both | VBAT on GPIO35 with the rail off: legacy ADC1 + `esp_adc_cal`, x2 for the divider, as TalkieClockie 1.9.76 does | 3300-4250 mV. 3000-3299 = WARN (low cell). 4251-4350 = WARN (charging). 4351-5300 = SKIP `no cell` (the D32's charger output alone; judged on the highest of 20 reads, because that output is not steady). < 3000 or > 5300 = FAIL. Up to v4.4, USB 5V is not wired to any GPIO, so it isn't sensed; on v4.5 the GPIO15 level is printed (`usb` judges it). |
| `usb` | H (partly) | both | 1.3.0, **v4.5 only** (SKIP on older boards): GPIO15 as an input with **no pull** (R27 100K / R28 150K / C17 from the D32's USB 5V): 50 digital samples + the voltage on ADC2_CH3. Run alone (not in `all`) with a cell in: the operator unplugs USB for ~8 s and plugs it back in while the board samples GPIO15 on the cell (see [Board v4.5](#board-v45-130-140)). 1.4.0: afterwards it asks for the same check **warm** (S4). | USB in: HIGH on every sample and ≥ 2600 mV (HIGH but lower = WARN; LOW or unstable = FAIL). Cell only, judged from 3 s after the unplug: < 300 mV and never HIGH = PASS (both states seen); 300-825 mV = WARN (B5819/TP4054 leakage, S4); above VIL (825 mV) or any HIGH sample = FAIL (the products would read "USB in" on the cell). Unplug not seen, or unplugged < 4 s = WARN. |
| `xtal` | | both | 32.768 kHz Y1: enable it, probe it with `rtc_clk_cal()` (a real measurement against the 40 MHz XTAL) for up to 3 s, then calibrate it over 1024 cycles. The RTC slow clock is **not** switched (touch timing), and the oscillator is turned off again. | It locks within 3 s. More than ±100 ppm off = WARN. |
| `levels` | | both | 1.4.0 (v4.5 review S1): rail OFF and every pin that could feed VCC_SW parked (as before a deep sleep; v4.5 waits up to 5 s for VCC_SW < 100 mV). Then GPIO39 (knob, ADC1_CH3) and GPIO34 (TTP223, ADC1_CH6) in mV plus 100 digital samples each, and VCC_SW through R6/GPIO36. All values are printed as INFO lines against VIL / VIH = 0.25 / 0.75 × 3.3 V. | GPIO39 HIGH (> 2475 mV, every sample HIGH), GPIO34 LOW, on v4.5 VCC_SW < 100 mV = PASS. **WARN**: GPIO39 between 825 and 2475 mV or flickering (undefined = knob-wake risk, S1: the screen module's own SW pull-up to VCC_SW against R10; v4.5 amendment 3 made R10 2.2K, ~2.7 V expected with a 10K module); GPIO39 LOW on a TaleLight (knob wake can't be armed); GPIO34 HIGH (ext0 would wake at once); v4.5 GPIO34 undefined (TTP223 unpowered with the rail off: JP5?); v4.5 VCC_SW ≥ 100 mV (fed, S1). Before v4.5 a floating GPIO34 and the back-powered VCC_SW are not judged. |
| `i2c` | | both | 1.2.3: rail OFF first: VCC_SW (R6/GPIO36), SDA/SCL levels, SCL in mV, whether 0x3C answers (see [Rail-off back-powering](#rail-off-back-powering-123)). Then rail ON + 1 s settle: SDA21/SCL14 idle levels (pull-ups R12/R8 4.7K: to the always-on 3V3 up to v4.4, to VCC_SW on v4.5) and a scan of 0x01-0x7E | With the rail ON: both lines HIGH, and (TaleLight) OLED 0x3C present. TalkieClockie expects no device. Up to v4.4 the rail-off values are INFO and never fail the test (up to 1.2.2 they did). **v4.5 (1.3.0):** rail off, VCC_SW must fall below **100 mV** within 5 s (read on the ADC's 0 dB range) and SDA/SCL must read LOW, else FAIL. The rail-off OLED answer is printed, not judged. |
| `rail` | H (partly) | both | Soft start (TalkieClockie 1.9.90's sequence: I2S pins undriven, 75 ms 20 kHz ramp, brownout detector held off; every test that switches the rail uses it). Auto (1.2.3): VCC_SW itself through R6/GPIO36, rail off and 1 s after rail on; OLED 0x3C with the rail on and off; VBAT sag is logged. Operator: LED 1 lit with the rail on, dark with it off. | VCC_SW ≥ 2800 mV with the rail on and, with it off, < 2800 mV up to v4.4 / **< 100 mV on v4.5** (else FAIL: rail does not come up / stays up or is fed, Q3?), or the operator confirms both LED states. TaleLight with the OLED silent at rail on = WARN. Up to v4.4 the OLED answering with the rail off is INFO "back-powered via I/O" (a WARN up to 1.2.2). |
| `mute` | | both | 1.4.0: the product rail-on sequence (75 ms ramp, I2S silence at once), with VCC_SW sampled through R6/GPIO36 about every ms during and 150 ms after the ramp; then the product rail-off order (50 ms zeros, I2S off, 40 ms, POWER_CTRL LOW) with VCC_SW sampled every 0.1 ms after LOW. Prints the VCC_SW curve, when it reached 2800 mV, when the I2S silence started, the I2S-stop → LOW gap and VCC_SW 1 ms after LOW. /MUTE_N and XSMT have no GPIO: scope TP7/TP8 for the RC itself (v4.4 B8). | v4.3+ (mute RC on board): VCC_SW ≥ 2800 mV no later than 26 ms after POWER_CTRL is fully on (the earliest SHDN un-mute), I2S silence started ≤ 26 ms after fully on (> 20 ms = WARN, less than 6 ms margin), I2S stopped ≥ 1 ms before POWER_CTRL LOW, else FAIL. VCC_SW already < 2800 mV 1 ms after LOW = WARN (the rail falls before /MUTE_N, ~0.35 ms). Before v4.3: INFO. |
| `sd` | | TaleLight | SPI SD (CLK25 MISO36 MOSI22 CS23, 4 MHz): mount, type, card/FS size, write 1 MiB, read and verify it, time both, delete | All steps OK. No card = FAIL (there is no card-detect line). Too full = WARN. |
| `spiffs` | | TalkieClockie | mount; if that fails and the partition is completely erased (a fresh board), format it first. Then size and use; write, verify and delete 64 KB. | All steps OK. A partition that holds data but does not mount = FAIL, and it is left untouched. |
| `wifi` | | both | a scan: count, the 8 strongest, the best RSSI | ≥ 1 network, best > -80 dBm (else WARN) |
| `wifi_join` | | both | join with the `wifi` credentials: time, IP, RSSI, channel, BSSID; then disconnect | joined within 20 s. Skipped in `all` unless credentials were set first. |
| `oled` | H (auto: init) | TaleLight | SH1106 @0x3C, 1 s after rail on (1.2.3; was 150 ms) with a fresh I2C start: border, text and checker pattern; all white; all black; rotated 180°; then display off | the operator confirms all 4 |
| `leds` | H | both | Drives `leds n` LEDs, or 64 when no count is set (see [LED test](#led-test-on-any-strip-length)). 1: red / green / blue / white on every LED. 2: running dots, one lit LED in every 5, all stepping toward the far end. 3: count pattern, dim white with every 5th LED green and (only with `leds n`) LED n red; the operator types how many LEDs are lit. | colours and dots OK, and a count of 1-64. With `leds n` set the count must equal n (13 on a TaleLight, 8 on a TalkieClockie); with no count set it is recorded, not judged. |
| `tone_l` / `tone_r` / `tone_lr` | H | both | 1 kHz on L (J3) / R (J4) / both, until answered | the operator confirms |
| `sweep` | H | both | 100 Hz → 8 kHz exponential sweep in 5 s, repeating | smooth, no rattle or dropouts |
| `hiss` | H | both | I2S running with all-zero samples (DAC and amp un-muted) | the operator hears **no** hiss/hum (y = FAIL). On a board with the plug-in PAM8403 module (v3, v4-v4.2), a hiss that stays while the DAC is silent is most often a faulty amp module: swap in another one. |
| `volume` | H | both | 1 kHz at 10/25/50/75/100 % of the product's max gain: TaleLight 0.1066, TalkieClockie 0.1333 of full scale; **1.4.0: × 65/28 (+7.3 dB) on v4.4/v4.5** (13 dB on-board amp), as the products with `ampGainDb` 13 (TaleLight 0.2474 FS at 100 %). Every audio test prints the amp and its gain. | five rising steps, no distortion |
| `clicks` | H | both | 3 rail on/off cycles with **A**, the product sequence of TaleLight 3.7.44: ramp, I2S silence started as soon as the rail is fully on (one ramp, 75 ms by default, after POWER_CTRL rises), then 50 ms zeros → I2S off → 40 ms → POWER_CTRL LOW 5 ms → released. Then 3 cycles with **B**, no sequencing (I2S 500 ms late, rail released while I2S clocks), as a reference. | **A** is click-free. On v4.3+ a click in A = FAIL; before v4.3 (no mute network) a click is expected (INFO). B is recorded for information. |
| `encoder` | H | TaleLight | Gray-code ISR on ENC_A18/ENC_B19 (TaleLight's table). The operator turns N clicks CW and then CCW; each phase ends 1.5 s after the knob stops. | both directions = N detents (4 counts each), CW positive. CW negative = WARN (A/B swapped vs the firmware). A partial detent = WARN. |
| `knob` | H | TaleLight | GPIO39, active LOW, external pull-up: idle level and floating check, then one press + release | idle HIGH and stable, press + release seen. Floating/LOW at idle = FAIL; the message names the pull-up for the board revision (R10 on v3-v4.1, the JP3 solder bridge on v4.2/v4.3, JP3 0R on v4.4, JP2 centre + UP bridged as shipped on v4.5: neck cut?). |
| `back` / `confirm` | H | TaleLight | GPIO5 / GPIO26, INPUT_PULLUP, active LOW | same as `knob`. SKIP on v3 (those pins aren't connected). |
| `touch` | H | both | v3-v4.4: GPIO15/T3 with the rail on: untouched mean/sd over 1 s, then hold the pad. It waits for 200 ms under the 10 % line, then takes the touched mean over 0.5 s. **v4.5: SKIP** without touching GPIO15 (it is the USB sense; touch is the TTP223, `din`). | the touched reading is ≥ 10 % below untouched, and the noise is < 1/10 of the drop (else WARN) |
| `din` | H | both | GPIO34 (TTP223 OUT, active HIGH): idle level, then 3 taps (30 ms debounce). Up to v4.4 with the rail on (J10.2 is VCC_SW). **v4.5 (1.4.0): with the rail OFF**, which proves the always-on TTP223 supply (J10.2 = `TOUCH34_PWR` via JP5 = VCC, B6); not skipped by the no-cell guard there. | idle LOW and 3 taps counted |
| `sleep_timer` | Z | both | deep sleep with a 5 s timer | woken by the timer after 4-8 s (RC slow clock) |
| `sleep_din` | H Z | both | by name only since 1.4.0 (`sleep` covers it): ext0 on GPIO34 = HIGH alone, 30 s timer fallback. Prints the TTP223 supply for the revision (v4.5 as shipped: nothing to wire; v4.1-v4.4: J22). | woken by ext0 |
| `sleep_knob` | H Z | TaleLight | by name only since 1.4.0: ext1 on GPIO39 all-low alone, 30 s fallback | woken by ext1 |
| `sleep_touch` | H Z | both | v3-v4.4: touch wake on T3, best effort: the Arduino 3.3 core sets the ESP32 wake threshold from its own benchmark. **v4.5: SKIP** (no `touchRead` of GPIO15; the TTP223 wake is `sleep`). | woken by touch |
| `sleep` | H Z (auto: quiet round) | both | 1.4.0: the products' sleep: rail off, `levels` printed, then **ext1 GPIO39 all-low (knob, TaleLight) and ext0 GPIO34 HIGH (TTP223) armed together**, one deep sleep per round: **quiet** (5 s timer, nobody touches anything), **knob** (press it within 30 s), **TTP223** (tap it within 30 s). A source whose pin is not at its idle level at entry is not armed (that round FAILs, as the products refuse to arm it). `all auto` runs the quiet round only. | quiet: woken by the timer; knob: by ext1 (GPIO39 bit set); TTP223: by ext0; each ≥ 1 s after sleep entry. **Any ext wake within 1 s of entry = WAKE-LOOP FAIL**; the wrong source, or the 30 s timer, = FAIL. A round skipped by the operator = WARN overall. |
| `prot` | H | both | 1.4.0, by name only, v4.4+ (SKIP before): the cell-protection gates G1-G3 and the over-discharge cut-off, guided, with the logs `prot g1/g2/g2rail/cut` collected on the cell. See [Battery protection gates](#battery-protection-gates-g1-g3-140). | G1: a boot on every one of ≥ 10 cell insertions; G2: all four runs end with no trip; G3 and cut-off: the operator confirms the criteria printed. Worst of the four. |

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

### No cell: the guard (1.2.0)

With no 18650 cell, VBAT is only the D32's USB charger output. It is not steady: 4.15-5.2 V within 200 ms on the v4.2 bench board. A cell never reads above ~4.25 V. So the firmware takes the **highest of 20 reads over ~200 ms**, and above **4.35 V** it treats the board as having no cell:

- At boot it prints: `!! No 18650 cell detected (VBAT 5.17 V = USB charger only). Rail tests would drop the USB serial link (the D32's USB chip resets): skipping them. Insert a charged cell, or type `force` to run them anyway.`
- Before each test that switches the rail, it checks again. Those tests are `i2c`, `rail`, `sd`, `oled`, `leds`, the audio tests `tone_l` to `clicks`, `touch` and `din`, plus the `rail on` and `tone` commands. With no cell each one records **SKIP** `no cell (USB only): rail test skipped; `force` runs it`. That is not a FAIL, so an `all` with no cell can still end `NO FAILURES`.
- `battery` reports `SKIP no cell: 5130 mV = USB charger output only` instead of the old `over range` FAIL.
- `force` arms the override for the next command only (`force` then `all`, or `force i2c` in one line). The tests then run, but the USB link drops for ~0.3 s at each rail switch-on (see below). A monitor that exits on the disconnect must be reopened, and reopening resets the board.

### Rail soft start (1.2.0)

The test firmware's switch-on, compared step by step with the products:

| Step | TaleLight 3.7.44-3.7.59 (`rail_seq.cpp`) | TalkieClockie 1.9.86 / 1.9.90 | test firmware ≤ 1.1.0 | test firmware 1.2.0 / 1.2.1 | test firmware 1.2.2 |
|---|---|---|---|---|---|
| I2S before the ramp | driver stopped if installed | driver never installed outside a play; **pins set to INPUT** before the ramp | driver stopped | driver stopped **and pins set to INPUT** (also after every rail-off) | same as 1.2.0 |
| PWM | LEDC 20 kHz, 10 bit | same (rail_seq copied unchanged) | same | same; `railhz` for experiments | same |
| Ramp | 150 ms, 75 steps (2 ms) | 150 ms (1.9.86) → **75 ms**, 75 steps (1 ms) (1.9.90) | 150 ms, 75 steps | 150 ms, 75 steps; `ramp <ms>` / `rail on <ms>` (≥ 75 steps, ≤ 1 per 2 PWM periods) | **75 ms, 75 steps (1 ms)** = TalkieClockie 1.9.90; `ramp <ms>` / `rail on <ms>` still override |
| Brownout detector | off from the ramp start to +1500 ms after fully on (deadline only extends) | same | same, simple timer | same, with TaleLight's deadline semantics; `bo keep` leaves it on | same (held ramp + 1500 ms, then to +1500 ms after fully on) |
| After fully on | I2S silence at once; first LED frame at +20 ms | first LED frame at +20 ms; I2S at the first play | I2S silence at once; +20 ms fixed delay | I2S silence at once; first LED frame at +20 ms after fully on (the I2S install counts in it) | same as 1.2.0 |

#### Experiment: no cell, AudioApp 4.2 board (2026-12-05)

`force rail on <ms>` on the v4.2 bench board (D32 + CH340, plug-in DAC and amp modules, OLED, 13 LEDs), USB only, no cell. The console was opened without toggling DTR/RTS, so the open itself did not reset the board. Survival was judged by `status` afterwards: uptime still counting and reset reason unchanged = the ESP32 did not reset.

| Ramp | PWM | Brownout | USB serial (CH340) | ESP32 | Rail after | VBAT, rail on |
|---|---|---|---|---|---|---|
| hard (`ramp 0`) | - | held | **dropped**, back in ~0.3 s | kept running | ON | 4.154-4.268 V |
| 75 ms | 20 kHz | held | **dropped**, back in ~0.3 s | kept running | ON | 4.162-4.262 V |
| 150 ms | 20 kHz | held | **dropped**, back in ~0.3 s | kept running | ON | 4.166-4.268 V |
| 150 ms | 20 kHz | **kept on** | **dropped**, back in ~0.3 s | kept running (no brownout reset) | ON | 4.154-4.266 V |
| 500 ms | 20 kHz | held | **dropped**, back in ~0.3 s | kept running | ON | 4.152-4.268 V |
| 1000 ms | 20 kHz | held | **dropped**, back in ~0.3 s | kept running | ON | 4.160-4.264 V |
| 2000 ms | 20 kHz | held | **dropped**, back in ~0.3 s | kept running | ON | 4.158-4.268 V |
| 2000 ms | 1 kHz | held | **dropped**, back in ~0.3 s | kept running | ON | 4.156-4.260 V |
| 2000 ms | 200 Hz | held | **dropped** ~0.1 s after the ramp started, back in ~0.75 s | kept running | ON | 4.152-4.266 V |
| `force i2c` (150 ms) | 20 kHz | held | dropped, back in ~0.2 s | kept running | test PASS (OLED 0x3C found) | - |

What this shows:

- **No ramp keeps the USB link up without a cell.** The drop comes at the start of the ramp, at every length and frequency. A longer or slower ramp is not the knob.
- **The ESP32 does not reset.** Only the D32's USB-serial chip drops off the bus and comes back. The `rst:0x1 POWERON_RESET` seen in earlier tests came from reopening the port: a pyserial open with `dtr=False, rts=False` still produced `rst:0x1` on this board (checked the same day). Use a no-reset open to watch a rail switch-on: `scripts/hwt_console.py <port> <log> "status@2" "force rail on 150@5" "status@2"` (O_NONBLOCK, DTR/RTS cleared before the line is configured; it logs port drops and boot banners).
- A likely mechanism (not measured): with no cell, connecting C4 1000 µF pulls VBAT down at the first pulse. R2 (the shared gate pull-up of Q2/Q3) goes to VBAT, so Q3 (source on 3V3) is then held fully on whatever the PWM does, and the DAC module's capacitance on VCC_SW loads the D32's 3V3 at once.
- The products always run with a cell, so this does not show whether 150 ms (TaleLight) or 75 ms (TalkieClockie) is better. That needs the same run with a cell in.

#### Same board WITH a cell (2026-12-05, 1.2.0)

An 18650 was fitted at ~3.9 V (VBAT 4.11-4.13 V while charging). `rail on` (150 ms, 20 kHz) and `i2c`: the USB link **still dropped** within ~0.5 s and came back ~0.3 s later, and the ESP32 **still did not reset**: uptime ran on (194 → 201 → 210 s), the reset reason stayed 1, the rail stayed on, and `i2c` passed with the OLED at 0x3C. C4 had also been removed (1000 µF) earlier, and that did not stop it either. So it is neither the no-cell case nor C4 inrush.

#### 1.2.2 on the same board: 0 / 75 / 150 ms with a cell and the DAC plugged (2026-12-05)

Cell in (VBAT 4.22-4.24 V, rail off), PCM5102 DAC module plugged, C4 removed. Console opened with `scripts/hwt_console.py` (no DTR/RTS toggle), so no reopen reset the board. Per ramp: `rail on` / `rail off` / `status` x10, `i2c`, `all auto`. A reset was judged by `status` uptime against the host clock (difference < 300 ms between every pair of samples = no reset) and by `rst:` / boot-banner lines.

| Ramp | `rail on` x10: USB drops | `i2c` | `all auto` (i2c, rail, sd switch-ons) | ESP32 resets |
|---|---|---|---|---|
| 75 ms (default) | **10 / 10** (port gone ~0.5 s after `rail on`, back ~0.3 s later) | 1 drop | 3 drops; the `oled` switch-on did not drop | **none** (uptime continuous; only the deliberate `sleep_timer` DEEPSLEEP_RESET) |
| 0 ms (`ramp 0`) | **10 / 10** | 1 drop | 3 drops | none (same) |
| 150 ms (`ramp 150`) | **10 / 10** | 1 drop | 3 drops | none (same) |

- **The 75 ms ramp does not stop the CH340 drop on this board**, and neither does 150 ms or a hard switch: same count, same timing. It also never reset the ESP32 at any ramp. If the drop goes away with an extra capacitor, the ramp is not what fixed it.
- `all auto`: 75 ms run 7 PASS / 0 FAIL / 1 WARN (`rail`: OLED answers with the rail off too) / 1 INFO (`oled`). In the 0 ms and 150 ms runs that followed, `i2c` FAILed (`SDA LOW SCL LOW idle`) and `oled` FAILed (no ACK at 0x3C). Not the ramp: after those runs `i2c` also FAILs at 75 ms and after a `reboot`, while with the rail already on (`rail on`, then `i2c`) the lines read HIGH and 0x3C answers (PASS). So with the rail off something now holds SDA/SCL low (an unpowered OLED/DAC module clamping them, or the pull-ups not reaching the always-on 3V3); the `i2c` idle check reads them with the rail off. Explained in 1.2.3: see [Rail-off back-powering](#rail-off-back-powering-123).
- A drop loses the console output printed in that ~0.3 s window (`[rail] ON` lines, `i2c` idle levels). `summary` afterwards still shows the result.

Why the CH340 and not the ESP32 (from the v4.2 netlist + the LOLIN D32 schematic):

- **Q3 switches the D32's own 3V3** (VCC net = J14-1, the ME6211 output) onto **VCC_SW**: the DAC module (J21/U2), the OLED header (J11), SD (J6), J8-J11, J20 and C1. On the LOLIN D32 the **CH340C runs from that same 3V3** (its VCC and V3 are tied to the ME6211 output). Whatever charge VCC_SW needs at switch-on comes straight off the CH340's supply.
- **Q2 and Q3 share one gate net** (Q1 collector, R2 10K to VBAT), so firmware cannot switch VCC_SW and VBAT_SW apart (`rail vcc` / `rail vbat` only print this). C4, the amp module and the LEDs are all on VBAT_SW, so they don't touch the 3V3.
- **The PWM ramp does not limit that current.** Turn-off is R2 charging both gates (tens of µs), so every 50 µs PWM period is a hard turn-on. That matches "every ramp length and frequency drops the link".
- TalkieClockie's bench note says the same v4.2 board stopped resetting with **only the DAC module removed**. The DAC module sits on VCC_SW.
- The ESP32 survives because the dip is short. The brownout detector is held off, and it also survived with `bo keep`, so the dip stays above the detector's level (or is shorter than its filter), while the CH340's own reset trips. That is an inference: nothing was measured with a scope.

`rail pulse <us> [count] [gap ms]` (1.2.1) gives single on-pulses with no ramp, so the bench run can tell a short from a load:

- **A short on VCC_SW** drops the link at every width. Also, with the rail held on, the 3V3 would sag and the ESP32 would brown out. That did NOT happen: with the rail on, VBAT, the OLED and the console were all normal. So a hard short is unlikely.
- **Capacitive inrush** drops the link only above some width (or above some pulse count). Use it to find that threshold.

#### Bench checklist

Power off: unplug USB and take the cell out. Then measure with a multimeter, resistance range, black probe on GND. Use TP/header pins: VCC_SW = J10-2 or J20-1 (v4.5: J10-2 is `TOUCH34_PWR` = VCC as shipped, use J20-1 or TP5), VBAT_SW = J5-2 (strip +), 3V3 (VCC) = J22-1.

1. **VCC_SW → GND, all modules plugged in.** The reading should climb as the caps charge and settle at hundreds of Ω or more (DAC module LDOs + OLED + pull-ups). **< 10 Ω and steady = short.** These are expected values, not measured on this board: take the reading, and compare it with step 2.
2. **VCC_SW → GND with the DAC module, OLED and SD card unplugged.** Only C1 100 nF and the R3-R7 pull-ups remain (they go to signal pins, not to GND), so expect **open / MΩ** after a brief climb. Anything low here = a board fault (solder bridge on J20/J21/J7, or Q3 fitted wrong).
3. **VBAT_SW → GND, amp module and strip unplugged.** C4 is out, so expect **open / MΩ**. With the amp module: a slow climb to kΩ-MΩ.
4. **3V3 (J22-1) → VCC_SW (J10-2) with the rail off:** must NOT read near 0 Ω. Near 0 means Q3 is shorted or fitted rotated (it would then always be on, and the OLED would answer with the rail off: since 1.2.3 the `rail` test FAILs it on VCC_SW ≥ 2800 mV with the rail off; the OLED answering alone is normal, see below).
5. **Orientation:** Q2/Q3 are AO3401A and Q4 is DMP2035U, all SOT-23 with pin 1 = G, 2 = S, 3 = D. Check that the marking reads the same way as on the silkscreen and Q2 (Q4 is rotated 180° like Q2). Diode test: from D (+) to S (−) the body diode is open; from S (+) to D (−) it reads 0.5-0.7 V.
6. **Power on and bisect, with the console driven over serial:** run `rail on`, then `rail off`, with **one module removed at a time** in this order: DAC module (J21), OLED, SD card, TTP223 on J10, the amp module, the LED strip. Write down which removal keeps the USB link up. Expected: the DAC module.
7. **Pulse threshold** (all modules in): `rail pulse 1`, `rail pulse 5`, `rail pulse 20`, `rail pulse 100`, `rail pulse 500`, `rail pulse 2000`, then `rail pulse 5 20 1` (20 short pulses 1 ms apart). Note the first command that drops the link.

Watch the console with `scripts/hwt_console.py`. A normal serial monitor reopens the port after the drop, and the reopen resets the board, which looks like a rail reset but isn't.

### Rail-off back-powering (1.2.3)

**Netlist** (the v4.2 board in [`pcb/`](../pcb/); the earlier revisions up to v4.4 have the same parts on these nets, v4.5 moved R8/R12 to VCC_SW): the I2C pull-ups **R12 (SDA) and R8 (SCL), 4.7K, go to the always-on 3V3 (VCC)**, not to VCC_SW. R3-R7 (10K) are the microSD pull-ups and they do sit on VCC_SW. The OLED header J11 is powered from VCC_SW. With the rail off, current runs 3V3 → R12/R8 → SDA/SCL → the OLED module → VCC_SW, and from there into everything else on VCC_SW (DAC module, the SD pull-ups to GPIO22/23/36, J7-J10, C1). So VCC_SW never really goes to 0 V, and the OLED keeps running on what comes in through the bus lines.

**VCC_SW can be measured**: R6 (10K) ties VCC_SW to SD_MISO = GPIO36 = ADC1_CH0, an input-only pin with no internal pull. With SPI idle, GPIO36 reads VCC_SW (`readVccSwMv()`; fully on = ~3100 mV, where the 12 dB range clips). SCL (GPIO14) is also ADC2_CH6, so its voltage can be read too. GPIO21 (SDA) has no ADC.

`bp` on the v4.2 bench board (cell + DAC + OLED + SD card), 2026-12-06:

| State | VCC_SW, rail off | SCL | SDA / SCL digital | 0x3C, rail off |
|---|---|---|---|---|
| fresh after flashing, all pins released | 1193 mV | 1801 mV | H / H | ACK |
| same, SD MOSI/CS/CLK driven HIGH | 2705 mV | 3113 mV | H / H | ACK |
| same, SD pins driven LOW / I2S HIGH / ENC pull-ups | 1147-1216 mV | 1757-1824 mV | H / H | ACK |
| after one `all auto` (sd, oled init, wifi, deep sleep), and after a `reboot` | 1085-1088 mV | 1694-1698 mV | **L / L** | ACK |
| after another `sd` | 1071 mV | 1678 mV | **L / L** | **silent** |
| rail on (1 s), any state | 3124 mV | 3113 mV | H / H | ACK |
| after re-flashing 1.2.3 (EN reset), final `all auto` | 1192 mV | 1800 mV | H / H | ACK |

Decay after `rail off`: 1.8 V at +2 ms, 1.2 V (or 1.08 V) by +50 ms, then flat at the back-powered level for as long as was measured (3 s).

`all auto` on 1.2.3 (release build, same board): 7 PASS / 0 FAIL / 1 WARN / 1 INFO. The WARN is `battery` (4260 mV: the cell sits at the charger's 4.2 V), the INFO is `oled` (init + frame, nobody looking). `i2c` PASS, `rail` PASS "VCC_SW follows rail; off: OLED back-powered" (1191 → 3124 mV).

**Why HIGH earlier and LOW later.** With the rail off the bus lines sit one diode drop (~0.6 V) above the back-powered VCC_SW: 1.80 V when VCC_SW was 1.19 V, 1.69 V when it was 1.08 V. This ESP32's input switches between those two values (1.75 V during the decay read HIGH, 1.69 V read LOW), so a ~110 mV shift in VCC_SW flips both lines from HIGH to LOW. Nothing on the board changed, and it isn't GPIO state left over from a previous test: every pin was a plain input in both states (`bp` "pins as left"). A software `reboot` did not bring the higher level back; re-flashing over USB did (EN held in reset, then ~20 s in the ROM bootloader): the next `all auto` read 1192 mV and H / H again. So the lower level outlives an ESP32 software restart. The likeliest place for it is the back-powered side (OLED, SD card, DAC module running on ~1.1 V after `sd` / `oled` used them), but that is an inference: which module pulls VCC_SW harder, and why the flash reset clears it, was not split out. The OLED's rail-off ACK is the same threshold effect: at 1.09 V it still answered, at 1.07 V it did not. So both 1.2.2 results (`i2c` FAIL with the lines LOW and the rail off; `rail` WARN "OLED answers with the rail off") came from back-powering, not from a fault. From 1.2.3 the pull-up check and the OLED probe run with the rail on, and the rail-off values are printed as INFO. The `rail` test now judges the rail on VCC_SW itself (≥ 2800 mV on, < 2800 mV off). A shorted Q3 would read ~3100 mV with the rail off and FAIL.

The back-powering is a design property, not a bench fault: the bus pull-ups on 3V3 plus a VCC_SW-powered OLED. It costs the cell current whenever the rail is off, deep sleep included: (3.3 V − ~1.75 V) / 4.7K ≈ 0.33 mA per line, ~0.65 mA for SDA + SCL. That's computed from the voltages above, assuming SDA sits where SCL does, and was not measured with a meter. Moving R12/R8 to VCC_SW (or powering J11 from 3V3) on a later revision would stop it. That's a PCB decision and is not part of this firmware. **v4.5 did it** (R8/R12 on VCC_SW): see [Board v4.5](#board-v45-130-140).

### Board v4.5 (1.3.0, 1.4.0)

`board v4.5` (AudioApp 4.5; its PCB change log is [`pcb/next/soundapp-v4.5/CHANGES.md`](../pcb/next/soundapp-v4.5/CHANGES.md); the final board as ordered: 3-pad jumpers + amendment 2) keeps every pin. Since 1.4.0 it is the default on a board that never stored a revision. What changed on the board, and with it what the tests expect:

| v4.5 change | What the firmware does on `board v4.5` |
|---|---|
| I2C pull-ups R8 (SCL) / R12 (SDA) moved from the always-on 3V3 to **VCC_SW**. With the rail off nothing back-powers the rail any more: SDA/SCL sit at ~0 V and VCC_SW stays < 0.1 V with the OLED fitted (v4.4: ~1.05 V). | `i2c` and `rail` read the rail-off VCC_SW on the ADC's 0 dB range (the 12 dB range can't resolve 100 mV). It waits up to 5 s for the rail's caps to bleed down. **VCC_SW < 100 mV is a PASS criterion** (a FAIL above), and in `i2c` so are SDA and SCL reading LOW. Up to v4.4 these stay INFO. The rail-off OLED probe is printed only: Wire's own internal pull-ups feed the bus while it probes. `bp` adds the 0 dB value to its decay rows. |
| **GPIO15 = USB-present sense**: R27 100K from the D32's VBUS (/5V), R28 150K + C17 100n to GND. ~3.0 V with USB, ~0 V on the cell. The native touch path (R26, D3, J12) is gone. | `usb` test, see below. `battery` prints the GPIO15 level. `touch` and `sleep_touch` **SKIP** and never call `touchRead()` on GPIO15; touch on v4.5 is the TTP223 on GPIO34 (`din`, `sleep`). At boot the firmware drops GPIO15's reset-default pull-up (input, no pull). |
| Pull select is **one bottom 3-pad solder jumper per pin**: JP1 = SW34 (GPIO34), JP2 = BTN39 (GPIO39); centre = the pin, the UP side through 10K to VCC, the DN side through 10K to GND. **Amendment 2: the board ships pre-configured**: JP2 bridged centre + UP by a cuttable 0.25 mm copper neck, JP1 open. | 1.4.0: `board v4.5` and `all` print the as-shipped state (nothing to solder) and how to change it (cut the neck, solder the other side, never all three pads). `knob` / `sleep_knob` / `levels` name JP2's neck when GPIO39 idles wrong; `din` names JP1. (1.3.0 still said "all open as shipped, bridge JP2 by hand".) |
| **Amendment 2: JP5 TOUCH PWR** on J10 pin 2 = `/TOUCH_PWR`, bottom silk one label per pad: `VCC_SW` (pad 3) / `TOUCH34_PWR` (pad 2, centre) / `VCC` (pad 1); bridged centre + VCC by a neck: the TTP223 runs from the always-on 3V3 and can wake the board from deep sleep. | 1.4.0: `din` runs with the **rail off** (proves that supply, change-log B6), and is not skipped by the no-cell guard. `levels` / `sleep` WARN when GPIO34 floats with the rail off (the TTP223 unpowered: JP5 cut or moved to VCC_SW). `sleep_din` no longer says "wire it to J22". |
| On-board PAM8403 (since v4.3) with the /MUTE_N RC from POWER_CTRL; **13 dB** amp gain (since v4.4) | 1.4.0: tones × 65/28 (+7.3 dB, the products' `ampGainDb` 13) so they play as loud as the product; every audio test prints the amp and gain. `mute` times the rail-on/off sequence against the RC (VCC_SW through R6/GPIO36). |
| DW01A U5 + FS8205A Q5 cell protection (since v4.4) | 1.4.0: `prot` (G1-G3 + cut-off), see [Battery protection gates](#battery-protection-gates-g1-g3-140). |
| **Amendment 3** (BOM only, review S1): R10 (BTN39 UP) 10K → **2.2K**. With the rail off a TaleLight knob module's own ~10K pull-up to VCC_SW now leaves GPIO39 at ~2.70-2.76 V (was ~1.7 V, mid-rail); ~0.27 mA flows R10 → module → VCC_SW in sleep. | `levels` / `sleep` check exactly that margin (GPIO39 > VIH 2475 mV) on the real build; VCC_SW ≥ 100 mV with the module fitted is a WARN that names this path (judge B1 without the module). |

**`usb`, step by step** (needs a cell; run it on its own, not inside `all`):

1. With USB plugged in (the console runs over it), GPIO15 is read as an input with no pull: 50 samples plus the voltage on ADC2_CH3. All HIGH and ≥ 2600 mV = PASS.
2. `Unplug USB now? y`: unplug the cable, wait ~8 s, plug it back in. The board runs on the cell and samples GPIO15 every 20 ms. It judges only the samples from 3 s after the unplug (VBUS bleeds down through the D32's R5 100K) until 100 ms before the replug, so neither edge counts.
3. The result is saved in NVS before it is printed. A monitor that resets the board when it reopens the port (`pio device monitor` does, through DTR/RTS) loses the live line, and the result then prints at the next boot as `== usb (cell-only check, finished before this boot)`, and in `summary`. `scripts/hwt_console.py` doesn't reset the board.
4. In `all` / `all auto` only step 1 runs, because unplugging would stop the run.
5. 1.4.0 (v4.5 review S4): run it again **warm** (~45 °C, warm air on the D32) with the cell at ~4.2 V. The USB-absent level is leakage into /5V inside the D32 (B5819 reverse current, TP4054 BAT→VCC); it roughly doubles every 8-10 °C, and 19 µA lifts GPIO15 to VIL.

#### v4.5 first-article checklist, in order (1.4.0)

the v4.5 PCB change log §6 (B1-B6) plus the v4.5 review additions (S1, S4, N1) and the v4.4 gates G1-G3 (S5). Profile first (`profile tl` / `profile tc`), cell in, USB in, `scripts/hwt_console.py` or any monitor.

| # | Check | How |
|---|---|---|
| 1 | **B5 / N1 jumpers, as shipped** (power off, meter): JP2 centre-UP ~0 Ω (neck), centre-DN open; JP5 centre-VCC ~0 Ω (neck), centre-VCC_SW open; JP1 all open. Look at the J9/J22 joints next to JP5 (splash). N2: JP5 silk legible. | Meter + loupe. Nothing to solder. |
| 2 | Flash, `board v4.5` (or check the banner says it is the default) | `board v4.5` prints the as-shipped jumper state. |
| 3 | **`all`** (operator) | In order: chip, battery, usb (USB-in part), xtal, **levels** (S1), **i2c** (B1), rail, **mute**, sd / spiffs, wifi, oled, leds, the audio tests (13 dB amp, product loudness), clicks, inputs, **din with the rail off** (B6), sleep_timer, **sleep** (B2 + B6: quiet round, knob, TTP223; wake-loop = FAIL). Then `summary`. |
| 4 | **B1 / S1 with the real TaleLight screen module** on J9 | `levels`: GPIO39 must be > 2.5 V (PASS). Amendment 3 (R10 2.2K) expects ~2.70-2.76 V against a 10K module pull-up; mid-rail = WARN (the module's pull-up is below ~6.6K: remove it, or accept no knob wake). The ~0.27 mA through R10 into the module lifts VCC_SW, so judge B1 (< 100 mV) on a board without the knob module; record VCC_SW with and without it. Then `sleep` again; the review asks B2 × 10. |
| 5 | **B3 / S4 USB sense** | `usb` on its own: unplug ~8 s, plug back (both states). Again warm (~45 °C). In deep sleep (meter on GPIO15 during `sleep_timer` on the cell) < 0.3 V; 5 V on J1 with no USB reads high (`battery` prints it). |
| 6 | **B4 boot** | 10 × each: cell only, USB only, USB + cell. The banner prints every time; a missing ROM log on the cell is expected (GPIO15 = MTDO strap). |
| 7 | **G1-G3 + cut-off (S5)** | `prot g1` (10 insertions), `prot g2` at 4.2 / 3.6 / 3.3 V, `prot g2rail`, `prot cut` (bench supply), then `prot` (G3 asked there). See below. |
| 8 | Cut-and-rebridge on ONE board (B6) | Cut JP2's and JP5's necks (meter: open), re-bridge with solder, re-check (meter, then `levels`, `din`, `sleep`). |

### Battery protection gates G1-G3 (1.4.0)

The DW01A U5 + FS8205A Q5 (v4.4+) protect the cell in its negative lead. When they cut, the whole board loses power: no log, no console. And most of these gates must run on the **cell with USB unplugged**, where the console is dead anyway (the D32's CH340 is on USB). So the `prot` sub-commands keep a small log in NVS (namespace `hwprot`) that survives the power loss, and `prot` evaluates it once USB is back. Thresholds (DW01A datasheet, the v4.4 PCB change log §2): over-discharge cut 2.40-2.60 V (release 2.80-3.00 V), overcharge 4.25-4.35 V, over-current 130-170 mV across Q5 (7 ms), short 0.82-1.75 V (0.4 ms). Fallback for dev boards if G1 or G2 fails: a wire TP2 (BAT_N) → TP6 (GND) bypasses the protection (= v4.3 behaviour).

| Gate (v4.4 review) | Firmware help | PASS |
|---|---|---|
| **G1** power-up latch: a cell (re)inserted with the board attached may leave the DW01A latched off (dead until USB) | `prot g1` arms a counter. Every power-on boot **without USB** (v4.5: GPIO15 LOW) counts and blinks LED 1 green twice, so you see it on the cell. Boots with USB are counted apart. `prot` asks how many times you inserted the cell. | A boot on every insertion, ≥ 10 insertions. Fewer boots = FAIL (latched off); more = WARN (contact bounce). Before v4.5 the board can't sense USB: up to 2 extra boots (plugging USB back) are allowed. |
| **G2** over-current nuisance trip at the worst normal load | `prot g2 [min]` (default 10 min): after you unplug USB, rail on, 60 Hz at 100 % volume (product loudness), every LED white at 150/255 (TaleLight's `MAX_BRIGHTNESS`), Wi-Fi scanning; VBAT minimum logged; progress checkpointed every 5 s; LED 1 blinks green 3× at the end. `prot g2rail [n]` (default 200): n hard rail switch-ons (no ramp), 300 ms on / 300 ms off. A run that never wrote its end is reported at the next boot as **POWER LOST at x/y** (a trip). Plugging USB back mid-run stops it (WARN, no verdict). The result goes to one of four slots by the VBAT at the start: load ≥ 4.0 V / 3.45-4.0 V / < 3.45 V, rail-ons. B1 first (meter): the Q5 drop TP2 → TP6 at ~1 A tells per-FET from S-S Rds(on). | All four slots run to the end. Any POWER LOST = FAIL. Fewer than four slots run = WARN. |
| **G3** reversed cell with USB | none (a bench supply, 4.0 V / 100 mA limit, reversed on J2); `prot` prints the steps and asks | No USB: µA only. With USB: current ≤ the charger trickle, Q4/Q5/U5 cool after 10 min, normal polarity works afterwards (operator y). |
| Over-discharge cut-off / recovery | `prot cut` logs VBAT every 2 s (rail off) and each boot's reset reason (brownouts counted, VBAT at each power-on). Bench supply instead of the cell, no USB, lower it 0.05 V per 5 s, then raise it. The ESP32 may brown out a little before the DW01A cuts; the meter on TP2 → TP6 shows the cut itself. | TP2-TP6 jumps (board dark) at 2.40-2.60 V; it comes back on raising the supply (release 2.80-3.00 V) or at the latest with USB (operator y). |

`prot` reports the worst of the four (`G1 PASS, G2 4/4 ok, G3 PASS, cut PASS`). `prot off` disarms, `prot clear` forgets the log. The logger never runs unless armed.

#### Bench runs

**1.4.0: not run on any board yet.** No v4.5 board exists, and the v4.2 regression (`board v4.2`: `all auto`, `levels`, `mute`, `sleep`, `din`; and `board v4.5` set on the v4.2 board as a negative test) is still to do. Expected on the v4.2 bench board: `mute` INFO (no mute RC), `levels` WARN if JP3 is open or the screen module's own push-button pull-up is still fitted (GPIO39 at about 2.2 V against the back-fed VCC_SW: remove that resistor, see [pcb/README.md](../pcb/README.md#knob-wake-on-v42-btn39-up--remove-the-screen-modules-push-button-pull-up)), `prot` SKIP.

1.3.0 on the AudioApp 4.2 board (2026-12-08, release build, cell in):

- **Regression with `board v4.2`:** `all auto` gave 7 PASS / 0 FAIL / 1 WARN (`battery` 4252 mV, charging) / 1 SKIP (`usb`: no USB sense on v4.2) / 1 INFO (`oled`). That is the 1.2.3 result plus the new `usb` SKIP.
- **Negative test with `board v4.5` set on that v4.2 board:**
  - `i2c` FAILs `off: VCC_SW 1096 mV >= 100 (back-powered)` after waiting the full 5 s. That is correct: its pull-ups are on 3V3.
  - `usb` FAILs (`USB in, GPIO15 LOW` or `unstable`). Its GPIO15 goes to the touch path and floats at 213-802 mV.
  - `touch` and `sleep_touch` SKIP.
  - The NVS hand-over works both ways. A monitor-style reset during the cell-only wait printed the pending result at the next boot. A run left to time out printed its result live, and the next boot printed nothing.
- **Afterwards:** the board was set back to `board v4.2`.

### Not covered (no way to measure it from the MCU)

- USB 5V presence up to v4.4: /5V has no GPIO there (v4.5: `usb`).
- GPIO15 during deep sleep (v4.5 B3): the firmware is asleep. Use a meter. (`levels` reads GPIO39/GPIO34 in the parked rail-off state, the closest an awake MCU gets.)
- VBAT_SW: no divider; proven through the LEDs. (VCC_SW is readable through R6 on GPIO36 since 1.2.3.)
- Charger current, and the reverse-polarity FET (v4.2+).
- The /MUTE_N and XSMT levels (v4.3+): no GPIO. `mute` times what drives them (POWER_CTRL, I2S, VCC_SW); `clicks` is the ear test; a scope on TP7/TP8 is the real check.
- A DW01A cut itself: the board just loses power (`prot` logs around it; the meter on TP2 → TP6 sees it).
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
| v4.4 | v4.3 pin map. JP1-JP4 are 0805 0R positions: JLC fits JP3 (`BTN39 UP`), so the knob needs no bridge; JP1/JP2/JP4 open. |
| v4.5 | v4.4 pin map, the final board (amendment 2), **default since 1.4.0**. I2C pull-ups on VCC_SW: with the rail off, VCC_SW < 100 mV and SDA/SCL LOW are PASS criteria. Ships pre-configured: JP2 `BTN39` bridged centre + UP (R10 2.2K since amendment 3), JP1 `SW34` open, JP5 (`VCC_SW` / `TOUCH34_PWR` / `VCC`) bridged centre + VCC (TTP223 always on), cuttable necks. GPIO15 = USB sense (`usb`), no touch pad. 13 dB amp, DW01A protection. See [Board v4.5](#board-v45-130-140). |

## Sample output (format)

```
soundapp hardware test firmware 1.2.0 (built Dec  3 2026 23:40:00)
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
  [rail] ON (ramp 75 ms @ 20000 Hz, brownout held to +1500 ms, I2S silence +0 ms)
  1 kHz, LEFT (J3), level 40 % (0.0426 FS)
  ? Clean 1 kHz tone from the LEFT speaker (J3) only? [y/n, Enter=skip] y
  [rail] OFF
  => PASS  1kHz L @40%: heard ok
...
== sleep_timer: deep sleep 5 s, timer wake
  ... deep sleep now (timer 5 s). Keep the monitor open.

soundapp hardware test firmware 1.2.0 (...)
profile talelight, board v4.2 -- wake cause 4, reset reason 8

== sleep_timer (after wake): cause timer, slept 5xxx ms
  => PASS  wake timer after 5xxx ms (5000 armed)
continuing `all` at test 26/28
...
SUMMARY  profile talelight, board v4.2, fw 1.2.0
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
- The soundapp PCB change logs ([`pcb/next/soundapp-v4.5/CHANGES.md`](../pcb/next/soundapp-v4.5/CHANGES.md) and the [v4.2 → v4.5 migration guide](../pcb/next/soundapp-v4.5/FIRMWARE_MIGRATION_4.2_to_4.5.md); the earlier revisions are in the design repo).
