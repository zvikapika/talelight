# soundapp v4.2 → v4.5: what changed, and what firmware must do (cumulative)

For firmware developers of **any** product built on the soundapp board (LOLIN D32, classic ESP32, no PSRAM):
TaleLight, TalkieClockie, a future StoryBox, and anything after them. Read it top to bottom if your product last ran on
v4.2 (or v3); jump to the step you need otherwise.

- **Boards covered:** soundapp v4.2 ("AudioApp 4.2": Zvika's built and tested board, and the
  Instructable board), v4.3, v4.4 (ordered, frozen) and v4.5 (silk "AudioApp 4.5", reviewed READY in
  `pcb/soundapp-v4.5/REVIEW_v4.5.md`; amendment 3 of 2026-12-09, R10 10K → 2.2K, is included). v3 (the TalkieClockie fleet board) appears in the settings table (section 3) for
  comparison. Each revision's design notes are in `pcb/soundapp-v<rev>/CHANGES.md`.
- **Firmware reference:** TaleLight FW **3.7.62** (3.7.63 for the Board revision setting; `firmware/` in this repo), TalkieClockie FW **1.9.91**
  (TalkieClockie firmware, not in this repo), soundapp test firmware **1.3.0** (`test-firmware/`). Every setting
  name, constant and file name below is taken from those sources (checked 2026-12-08).
- **Status (2026-12-08):** v4.2 is built and benched. No v4.3, v4.4 or v4.5 board has been built yet. Everything about
  those revisions comes from the netlists and the code; none of it is measured.
- **Copies:** this guide is maintained with the board files; this is the TaleLight repo's copy. TalkieClockie and
  StoryBox are sibling products on the same board; their firmware is not part of this repo, and their sections are kept
  for reference only.

Contents:
1. [What changed, per step](#1-what-changed-per-step) (summary table, then the raw diffs)
2. [What firmware must do, per step](#2-what-firmware-must-do-per-step)
   - [2.1 v4.2 → v4.3](#21-v42--v43-on-board-amp-and-the-mute-rc)
   - [2.2 v4.3 → v4.4](#22-v43--v44-amp-gain-q1-drive-cell-protection-esd-test-points)
   - [2.3 v4.4 → v4.5](#23-v44--v45-usb-sense-on-gpio15-i2c-pull-ups-on-vcc_sw-pre-configured-jumpers)
3. [Per-board settings table (v3 / 4.2 / 4.3 / 4.4 / 4.5)](#3-per-board-settings-table)
4. [Device-specific: light indication of charging / charged](#4-device-specific-light-indication-of-charging--charged)
5. [Compliance checklists per product](#5-compliance-checklists-per-product)
6. [Open items](#6-open-items)
7. [How the diffs were made](#7-how-the-diffs-were-made)

---

## 1. What changed, per step

### 1.1 Summary table

Generated on 2026-12-08 from the real files of each pair (section 7): the schematic netlists (`kicad-cli sch export
netlist`, compared net by net and part by part), the board footprints, holes and outline (`cmpboards.py`) and the
board silk texts. For every pair the PCB pad nets give exactly the same net diff as the schematic. Each row was then
checked against that revision's `CHANGES.md` (1.2 lists what `CHANGES.md` does not say).

| Step | What changed (netlist / footprints) | Why | Firmware impact |
|---|---|---|---|
| **4.2 → 4.3** | **Amp on the board:** plug-in PAM8403 module U3 and its sockets J16-J19 removed (9 socket holes gone); **U4 PAM8403DR-H** (SOP-16) added with its datasheet circuit: inputs C13/C14 100n + R17/R18 10K (gain 20.1 dB, as the module), C12 VREF 1 µF, C6-C8 10 µF + C9-C11 100n + C5 220 µF on new net `/VDD_AMP` behind **FB1** ferrite from VBAT_SW | Hiss and clicks with the module (no decoupling, input ground through the modules, no SHDN pin) | No amp-enable GPIO (`AUDIO_SW_PIN` -1 as before). Same 20 dB gain: no volume change |
| | **AGND star:** new `/AGND` from the DAC module to U4 pin 11, joined to GND only at **NT1** (net tie) | Clean analog ground | none |
| | **Mute RC:** new net **`/MUTE_N`** = R19 100K from VCC_SW, C15 1 µF + R20 1M to GND, fast discharge D1 + R22 100R into **POWER_CTRL** (GPIO27), clamp D2 to VCC_SW. `/MUTE_N` drives **U4 SHDN** (pin 12) and, through R21 33K, the DAC's **XSMT** (new net `/XSMT` = J21 pin 3, which was VCC_SW on v4.2) | Click-free rail edges without a GPIO | **Audio sequencing required** (2.1): I2S silence from rail-on, fade before rail-off, GPIO27 driven LOW before reset/sleep |
| | Silk "AudioApp 4.3"; outline, every other part and hole unchanged | | |
| **4.3 → 4.4** | **Q1 drive:** R1 100R → **4.7K**, new **R23 100K** Q1 base pull-down | GPIO27 sourced 17.6-20.4 mA and sagged to 2.5-2.8 V | none (GPIO27 now 0.55 mA, stays at 3.28 V; same ramp works). Mute RC timing measured from rail fully on, see 2.2 |
| | **Cell protection:** J2 pin 1 (cell −) moves from GND to new net **`/BAT_N`**; **U5 DW01A** + **Q5 FS8205A** (low side, nets `/PROT_D`, `/PROT_OC`, `/PROT_OD`), R24 100R + C16 100n (U5 VCC), R25 1K (CS). Q4 (reverse polarity, v4.2) kept | Over-discharge / over-current / short protection | Battery thresholds unchanged (DW01A cuts at 2.4-2.6 V, below the firmware's 3.0 V). VBAT reads ~6 mV low per 100 mA of load. A cut = total power loss (2.2) |
| | **ESD:** D3-D10 RCLAMP0521P TVS on `/TOUCH_PAD` (GPIO15 through new **R26 510R**), `/SW` (34), `/BTN` (39), `/ENC_A`/`/ENC_B` (18/19), `/I2C_SDA`/`/I2C_SCL` (21/14), `/NEOPIXEL` | ESD on user-reachable lines | Capacitive touch baseline +2-4 %, delta −2-4 %: re-check touch thresholds on the first article. Nothing else |
| | **Pull select:** the four 2-pad bottom solder jumpers become **0R 0805 positions**: JP1 SW34 UP (bottom, DNP), JP2 SW34 DN, **JP3 BTN39 UP (fitted by JLC)**, JP4 BTN39 DN (top, DNP) | One BOM for both products, no hand bridge for the knob | Knob boards come with the GPIO39 pull-up: knob wake works out of the box |
| | **Amp gain 20.1 → 12.8 dB:** R17/R18 10K → **47K**, C13/C14 100n → **47n** | Less hiss, more headroom | **−7.3 dB unless the firmware compensates:** TaleLight: set **Board revision = v4.4** (3.7.63+; 3.7.55-3.7.62: `ampGainDb` 13); TalkieClockie 1.9.88+: `ampGainDb` = 13 |
| | **Test points** TP1-TP18 (bottom pads): VBAT, BAT_N, VBAT_SW, VCC, VCC_SW, GND ×2, MUTE_N, XSMT, LCK/DIN/BCK, GPIO27, OUTL±/OUTR±, VDD_AMP. Speaker nets get names (`/OUTL_P` …). Silk: "+"/"−" at J3 and J4 (J4: + on pin 2), "AudioApp 4.4", new B.Silk jumper legend | Bench work | none |
| **4.4 → 4.5** | **I2C pull-ups R8/R12 → VCC_SW** (were VCC) | With the rail off they back-powered the OLED / any I2C module (VCC_SW ~1.05 V) | I2C only with the rail on; SDA/SCL read ~0 V with it off (2.3.3) |
| | **GPIO15 = USB-present sense:** R27 100K from `/5V` (D32 VBUS), R28 150K + C17 100n to GND. **Native touch removed:** R26, D3, J12 (and its hole), net `/TOUCH_PAD` gone | Charging indication | **Never capacitive touch on v4.5**; touch = TTP223 on GPIO34 (`touchInput: digital`). GPIO15 = input, no pull (2.3.1) |
| | **Pull select = 3-pad bottom solder jumpers:** **JP1 SW34** (open as shipped), **JP2 BTN39** (bridged centre + UP as shipped, 0.25 mm cuttable neck). JP3/JP4 removed | Cheaper to change by hand; ships pre-configured | Same electrical defaults as v4.4 for BTN39; nothing to solder (2.3.2) |
| | **JP5 TOUCH PWR** (new, 3-pad, bottom): J10 pin 2 is net `/TOUCH_PWR` (was VCC_SW), bridged to **VCC** as shipped (silk VCC_SW / TOUCH34_PWR / VCC) | The TTP223 can wake the device without J22 wiring | Touch wake on GPIO34 HIGH works on every v4.5 as shipped |
| | Silk "AudioApp 4.5", "TOUCH"/"GPIO15" near the old J12 removed; outline and all other parts unchanged | | No firmware-readable revision (2.3.4) |
| | **R10 10K → 2.2K** (amendment 3, 2026-12-09, BOM only: C17520, no gerber change) | Review S1: GPIO39 was mid-rail in deep sleep against the TaleLight knob module's own pull-up to VCC_SW | Clean HIGH on GPIO39 in sleep (about 2.7+ V vs a 10K module pull-up; ~0.27 mA in sleep): `armKnobWake()` arms as intended. No code change |

### 1.2 Diffs that the CHANGES.md files do not mention

Everything in the three diffs is covered by the `CHANGES.md` of the newer board, with these small exceptions (none
affects firmware):

| Step | Diff | What CHANGES.md says |
|---|---|---|
| 4.2 → 4.3 | The 9 THT pin holes of sockets J16-J19 (and the U3 module overlay pads on them) are gone | Says the sockets are removed; does not list the holes. Enclosures are unaffected (they were socket holes) |
| 4.3 → 4.4 | The speaker nets are renamed: `Net-(J3-Pin_1)` / `Net-(J3-Pin_2)` / `Net-(J4-Pin_1)` / `Net-(J4-Pin_2)` → `/OUTL_P` / `/OUTL_N` / `/OUTR_N` / `/OUTR_P` (same pins) | Lists the test points on them, not the rename |
| 4.3 → 4.4 | **TP5 (VCC_SW) is a 1.0 mm pad** (`TestPoint_Pad_D1.0mm`); the other 17 test points are 1.5 mm | "TP1-TP18 are bare 1.5 mm pads" |
| 4.3 → 4.4 | JP1 moved to the bottom at (170.3, 55.2), JP2-JP4 to the top at new positions (they were all bottom solder jumpers at (164/170, 64.7/68.7)) | Says where they are, not that they moved |
| 4.4 → 4.5 | none | |

### 1.3 Raw diffs

<details><summary>v4.2 → v4.3: part diff and net diff (41 nets unchanged)</summary>

```
Parts
ADDED   C5 220uF CP_Elec_6.3x5.9      ADDED   C6/C7/C8 10uF 0805      ADDED   C9/C10/C11 100nf 0603
ADDED   C12 1uF 0603                  ADDED   C13 100nf 0805          ADDED   C14 100nf 0603
ADDED   C15 1uF 0603                  ADDED   D1/D2 B5819WS SOD-323   ADDED   FB1 CBW321609U101T 1206
ADDED   NT1 NetTie_2                  ADDED   R17/R18 10K             ADDED   R19 100K, R20 1M, R21 33K, R22 100R
ADDED   U4 PAM8403DR-H SOIC-16
REMOVED J16 (1x03 socket), J17/J18/J19 (1x02 sockets), U3 PAM8403_module (DNP overlay)

Nets
/AGND           - J16.2 U3.2                + C12.2 NT1.1 U4.11
/LOUT           - J16.3 U3.3                + C13.1
/ROUT           - J16.1 U3.1                + C14.1
/MUTE_N         NEW: C15.1 D1.2 D2.2 R19.2 R20.1 R21.2 U4.12
/POWER_CTRL     + R22.2
/VDD_AMP        NEW: C10.1 C11.1 C5.1 C6.1 C7.1 C8.1 C9.1 FB1.2 U4.13 U4.4 U4.5 U4.6
/XSMT           NEW: J21.3 R21.1 U2.13
VCC_SW          - J21.3 U2.13               + D2.1 R19.1
VBAT_SW         - J19.1 U3.4                + FB1.1
GND             - J19.2 U3.5                + C5-C11.2 C15.2 NT1.2 R20.2 U4.15 U4.2
Net-(C13-Pad2)  NEW: C13.2 R17.1            Net-(C14-Pad2) NEW: C14.2 R18.1
Net-(D1-K)      NEW: D1.1 R22.1             Net-(U4-INL) NEW: R17.2 U4.7   Net-(U4-INR) NEW: R18.2 U4.10
Net-(U4-VREF)   NEW: C12.1 U4.8
Net-(J3-Pin_1)  NEW: J3.1 U4.1   Net-(J3-Pin_2) NEW: J3.2 U4.3   Net-(J4-Pin_1) NEW: J4.1 U4.14   Net-(J4-Pin_2) NEW: J4.2 U4.16
Net-(J17-Pin_1/2), Net-(J18-Pin_1/2)  GONE (module outputs to J3/J4)
```
</details>

<details><summary>v4.3 → v4.4: part diff and net diff (36 nets unchanged)</summary>

```
Parts
CHANGED R1   100R -> 4.7K            CHANGED R17/R18 10K -> 47K          CHANGED C13/C14 100nf -> 47nF
CHANGED JP1  2-pad solder jumper "SW34 UP"  -> 0R R_0805_NoPaste, DNP (bottom)
CHANGED JP2  2-pad solder jumper "SW34 DN"  -> 0R 0805, DNP (top)
CHANGED JP3  2-pad solder jumper "BTN39 UP" -> 0R 0805, FITTED (top)
CHANGED JP4  2-pad solder jumper "BTN39 DN" -> 0R 0805, DNP (top)
ADDED   U5 DW01A, Q5 FS8205A (SOT-23-6), R23 100K, R24 100R, R25 1K, C16 100nf, R26 510R 0603
ADDED   D3-D10 RCLAMP0521P (SOD-882 = DFN1006-2), TP1-TP18 (TP5 1.0 mm, others 1.5 mm)

Nets
/BAT_N        NEW: C16.2 J2.1 Q5.1 TP2.1 U5.6        GND  - J2.1  + D3-D10.1 Q5.3 R23.2 R25.2 TP6.1 TP18.1
/PROT_D       NEW: Q5.2 Q5.5    /PROT_OC NEW: Q5.4 U5.3    /PROT_OD NEW: Q5.6 U5.1
Net-(U5-CS)   NEW: R25.1 U5.2   Net-(U5-VCC) NEW: C16.1 R24.2 U5.5      /VBAT + R24.1 TP1.1
Net-(Q1-B)    + R23.1
/GPIO15       - J12.1  + R26.1                      /TOUCH_PAD NEW: D3.2 J12.1 R26.2
/SW + D4.2    /BTN + D5.2    /ENC_A + D6.2    /ENC_B + D7.2    /I2C_SDA + D8.2    /I2C_SCL + D9.2    /NEOPIXEL + D10.2
/OUTL_P NEW: J3.1 TP13.1 U4.1   /OUTL_N NEW: J3.2 TP14.1 U4.3   /OUTR_N NEW: J4.1 TP15.1 U4.14   /OUTR_P NEW: J4.2 TP16.1 U4.16
Net-(J3-Pin_1/2), Net-(J4-Pin_1/2)  GONE (renamed above)
Test points: /BCK +TP11  /DIN +TP10  /LCK +TP9  /MUTE_N +TP7  /XSMT +TP8  /POWER_CTRL +TP12  /VDD_AMP +TP17
             VBAT_SW +TP3  VCC +TP4  VCC_SW +TP5
```
</details>

<details><summary>v4.4 → v4.5: part diff and net diff (57 nets unchanged)</summary>

```
Parts
REMOVED D3 RCLAMP0521P, J12 (touch pin, DNP), R26 510R, JP3 0R (fitted), JP4 0R (DNP)
CHANGED JP1  0R DNP -> 3-pad SolderJumper-3_P1.3mm_Open "SW34"
CHANGED JP2  0R DNP -> 3-pad SolderJumper-3_P1.3mm_Bridged12_Neck0.25mm "BTN39" (factory-bridged centre + UP)
ADDED   JP5  3-pad SolderJumper-3_P1.3mm_Bridged12_Neck0.25mm "TOUCH PWR" (factory-bridged centre + VCC)
ADDED   R27 100K, R28 150K, C17 100nF
CHANGED R10  10K C17414 -> 2.2K C17520 (amendment 3, 2026-12-09; nets unchanged)

Nets
VCC          - R8.2 R12.2 JP1.2 JP3.2      + R9.1 R10.1 JP5.1
VCC_SW       - J10.2                       + R8.2 R12.2 JP5.3
/TOUCH_PWR   NEW: J10.2 JP5.2
/5V          + R27.1
/GPIO15      - R26.1                       + R27.2 R28.1 C17.1
GND          - D3.1 JP2.1 JP4.1            + R28.2 C17.2 R15.1 R16.1
/TOUCH_PAD   GONE (was D3.2 J12.1 R26.2)
/SW          - R9.1 R15.1                  + JP1.2 (jumper centre)
/BTN         - R10.1 R16.1                 + JP2.2 (jumper centre)
Net-(JP1-A)  unchanged: JP1.1 - R9.2 (SW34 UP)       Net-(JP1-B) NEW: JP1.3 - R15.2 (SW34 DN)
Net-(JP2-A)  NEW: JP2.1 - R10.2 (BTN39 UP)           Net-(JP2-B) was JP2.2 - R15.2, now JP2.3 - R16.2 (BTN39 DN)
Net-(JP3-A), Net-(JP4-B)  GONE
```

Reading the jumper rows: in v4.4 the 10K resistor sat between the **pin** and the 0R, and the 0R went to the rail. In
v4.5 the resistor sits between the **jumper's side pad** and the rail, and the jumper's centre pad is the pin. The
electrical result of a bridge is the same: a 10K pull to VCC (UP) or to GND (DN). Since amendment 3 the BTN39 UP
pull (R10) is 2.2K.
</details>

---

## 2. What firmware must do, per step

The steps are cumulative: a v4.5 board needs everything in 2.1, 2.2 and 2.3. Rules that hold on every revision (soft
start, bus parking) are written out once, in 2.3.3.

### 2.1 v4.2 → v4.3: on-board amp and the mute RC

**What the hardware does on its own.** There is no mute GPIO. The amp and the DAC are muted by `/MUTE_N`, an RC that
charges from VCC_SW and is discharged through D1 + R22 by POWER_CTRL (GPIO27):

| Event | Time (v4.3 values; v4.4 bracket in 2.2) |
|---|---|
| U4 SHDN released (`/MUTE_N` > 1.5 V) | ~63 ms after VCC_SW is steadily on (τ = (R19 ‖ R20) × C15 = 91 ms, settles at 3.0 V) |
| DAC XSMT released (> 0.7 × DVDD = 2.31 V) | ~135 ms after VCC_SW is steadily on; the PCM5102A then runs its own soft un-mute |
| Mute on rail-off (GPIO27 driven LOW) | `/MUTE_N` < 0.4 V within ~0.35 ms |
| GPIO27 floating (reset, boot, deep sleep) | rail off; `/MUTE_N` follows VCC_SW down through D2, R20 pulls it to 0 V, only as fast as VCC_SW collapses |

During TaleLight's 20 kHz soft-start ramp the PWM low phases keep `/MUTE_N` discharged, so the timers above start at
the **end** of the ramp (TaleLight: 150 ms after the ramp starts).

**What firmware must do:**

1. **I2S silence before the un-mute.** Start the I2S driver (clocks + zeroed DMA) as soon as the rail is fully on, at
   every switch-on, so the DAC is clocked and outputting zeros before SHDN (~63 ms) and XSMT (~135 ms) release. A lazy
   I2S start on the first playback does not do that. TaleLight 3.7.44+ (`rail_seq.h`, `railSoftOn()`): silence starts
   right after the rail is fully on, ~151 ms after the ramp starts, ~45-60 ms before the amp and ~120-135 ms before the
   DAC un-mute.
2. **Fade, then silence, then rail-off.** On every rail-off path: fade a running sound to zero
   (`AUDIO_STOP_FADE_MS` = 30 ms, let the faded tail play), clock out zeros (`AUDIO_RAIL_OFF_SILENCE_MS` = 50 ms),
   uninstall the I2S driver, wait `AUDIO_RAIL_OFF_QUIET_MS` = 40 ms, then POWER_CTRL LOW. The CHANGES.md minimum is
   "stop audio, or at least 20 ms of zeros, before GPIO27 goes low".
3. **Drive GPIO27 LOW, don't let it float,** for at least 1 ms before `esp_restart()` or deep sleep, so the mute is the
   fast one (D1/R22, 0.35 ms) and not the slow VCC_SW collapse. TaleLight: `RAIL_OFF_LOW_HOLD_MS` = 5 ms, then INPUT;
   every `esp_restart()` goes through a shutdown hook that does the same quiet-down and leaves GPIO27 LOW
   (`railRegisterRestartHook()`, 3.7.44).
4. **No amp module, no amp pin.** U4's MUTE pin is tied inactive and its SHDN is driven only by `/MUTE_N`. Firmware keeps
   `AUDIO_SW_PIN` = -1 (no amp-enable GPIO), as on v4.2. The gain is unchanged (20.1 dB): no volume change.
5. **XSMT and the DAC module.** v4.2 tied the module's XSMT header pin (J21 pin 3) to VCC_SW; v4.3 drives it from
   `/MUTE_N` through R21 33K. The GY-PCM5102 module must have its **H3L (XSMT) solder jumper unbridged** (Zvika's
   modules are), so the board controls XSMT. If a module arrives bridged to H, remove that bridge: left bridged, XSMT
   stays high as on v4.2 and only the amp's SHDN gives the click-free behaviour. No firmware difference either way.

On v3/v4.2 (no mute network) the same stream is harmless: the DAC is clocked from rail-on, and a sound cut by a
rail-off fades instead of clicking. Clicks at the rail edges are still expected there (the test firmware's `clicks`
test reports them as INFO on boards below v4.3, FAIL on v4.3+).

### 2.2 v4.3 → v4.4: amp gain, Q1 drive, cell protection, ESD, test points

**Amp gain 20.1 dB → 12.8 dB: compensate in firmware, per device.** The PAM8403 gain is 2 × 142K / (18K + R); with
R17/R18 = 47K it is 4.37× instead of 10.14×, **7.32 dB less**. The firmware cannot detect the board, so the setting is
per device. It **is implemented** in both products (the v4.4 CHANGES.md proposal "Amp gain: 20 dB (≤ v4.3) / 13 dB
(v4.4)" became the field `ampGainDb`):

| | TaleLight (FW 3.7.55+) | TalkieClockie (FW 1.9.88+) |
|---|---|---|
| Setting | **3.7.63+: admin console Board revision** (`boardRev` = `le43` "up to v4.3" (default) \| `v44` "v4.4" \| `v45` "v4.5"); the light derives `ampGainDb` 13 from v4.4 / v4.5, 20 otherwise, and the server still sends the derived `ampGainDb` for 3.7.55-3.7.62. (3.7.55-3.7.62: a separate **Amplifier gain** setting, `ampGainDb` `20` \| `13`.) | `ampGainDb`: `20` (default) \| `13`, from `tcGetConfiguration` / `/config.json` → `DeviceConfig::amp13` |
| Stored | server `tale-light/<deviceId>/config/ampGainDb`; on the light NVS `tl`/`amp13` (1 = 13 dB) and `/config/device.json` | `/config.json` |
| Effect of 13 | gain ceiling `AUDIO_MAX_GAIN` 0.1066 × `kAmpGain13Comp` (65/28 = 2.321) = 0.2474 (−12.1 dBFS at 100 %), clamped to full scale (`amp_gain.h`) | volume step × 65/28 in 1/64 steps: 100 % = step 19 (−10.55 dBFS) instead of 8 (`amp_gain.h`) |
| When applied | at the next sync, at once (also mid-tale), no restart | at the next configuration fetch |

With `ampGainDb` = 13, every volume step drives the speaker as hard as on a 20 dB board, so maximum loudness is
unchanged and nothing clips digitally. **Without it, a v4.4/v4.5 board is 7.3 dB quieter.** Set it to 13 on every
v4.4 and v4.5 unit; leave 20 on v3-v4.3 (TaleLight: Board revision = v4.4 / v4.5). The boost is in the light only:
the server's loudness normalisation (-20 LUFS at upload) is the same file for every board, so nothing is applied twice.

**R1 100R → 4.7K + R23 100K (Q1 drive): no firmware change.** GPIO27 now sources 0.55 mA instead of 17.6-20.4 mA and
stays at 3.28 V; Q1 is still overdriven ~270-380×. Rail turn-on (~0.1 µs gate discharge) and turn-off (R2 10K, ~28 µs)
are as before, so the 20 kHz soft-start PWM is unaffected. R23 keeps the rail off while GPIO27 floats. `/MUTE_N` now
reaches its full 3.00 V (XSMT margin 0.69 V). The mute timing, bracketed over tolerances (`v4.4/scripts/timing_v4.4.txt`):

| Event (after the rail is fully on) | Time |
|---|---|
| U4 SHDN > 1.5 V | 34-70 ms |
| DAC XSMT > 0.7 × DVDD | 60-148 ms |
| Mute on rail-off (GPIO27 LOW) | ≤ 0.42 ms |

- TaleLight (150 ms ramp, silence at ~151 ms): SHDN at 184-220 ms and XSMT at 210-298 ms after the ramp starts, ≥ 33 ms
  after the silence. The v4.4 review adds that `/MUTE_N` does not start from 0 V after the ramp (D1's floor and the
  ~99 % duty of the last steps leave 0.3-0.45 V), so the un-mute comes ~5-8 ms earlier; the margin holds.
- TalkieClockie (1.9.90+: 75 ms soft start, first audio `ANNOUNCEMENT_START_DELAY_MS` = 200 ms after the rail is fully
  on): XSMT releases at ≤ 148 ms. Its I2S is not started as a silence stream at rail-on (see 6, open item O4).

**Cell protection (U5 DW01A + Q5 FS8205A): know where it cuts, don't fight it.**

| Protection | DW01A threshold | Delay | vs the firmware |
|---|---|---|---|
| Over-discharge | 2.40-2.60 V (release 2.80-3.00 V) | 55 ms typ | Only a backstop. Both products already sleep below `BATTERY_CRITICAL_MV` = 3000 (resting) and flash/sleep below `BATTERY_LOW_MV` = 3300; TaleLight pauses hourly syncs below `HOURLY_SYNC_MIN_MV` = 3500; TalkieClockie leaves LOW/CRITICAL only at `BATTERY_RESUME_MV` = 3700 |
| Overcharge | 4.25-4.35 V | 110 ms | The D32's TP4054 stops at 4.2 V |
| Over-current | 130-170 mV across Q5 (2.2-3.6 A at a 3.0 V cell) | 7 ms typ | The worst normal load (LEDs full white + 100 % volume) is ~1.9 A |
| Short circuit | 0.82-1.75 V across Q5 | 400 µs typ | TalkieClockie's old hard switch-on inrush (~15 A for 0.1 ms) stayed below it; both products now soft-start |

- **The thresholds need no change.** The D32 measures VBAT against board GND, which now sits Q5's drop above cell −:
  the reading is **~6 mV low per 100 mA** of load (~60 mV at a 1 A peak). The low-battery checks use resting VBAT, so
  this is negligible there.
- **What a cut looks like to firmware: nothing.** When the DW01A trips, the whole board loses power (no warning, no
  log). After over-discharge the cell sits below 3.0 V in a sleeping device; the next start is a **power-on reset**
  (RTC memory and RTC time gone) once the cell recovers or a charger is connected. Firmware must treat that as a cold
  boot (re-sync time, no trust in `RTC_DATA_ATTR` state).
- **Bench gates (not firmware, but they can look like firmware bugs):** the v4.4 review found that a cell (re)insertion
  with the board attached can power the DW01A up latched off, and an over-current trip may not release until a
  charger is connected. A unit that "won't boot after a battery swap" may be this. Gates G1-G3 in the v4.4 review;
  none is benched yet (6, O6).

**ESD parts (D3-D10, R26): re-check touch, nothing else.** Each RCLAMP0521P adds 0.4 pF and ≤ 0.5 µA leakage.
- Capacitive touch (GPIO15 on v4.4, now through R26 510R + D3): D3 adds 0.4 pF to the ~10-20 pF of pad, wire and pin,
  a 2-4 % baseline shift, and shrinks the touch delta by the same 2-4 %. R26's ~10 ns time constant is negligible.
  TaleLight's threshold is relative (`touchPressDropPct`, a press = a drop of N % from the baseline), so it follows
  the baseline; the smaller delta is within the slider's range. **Re-check the thresholds on the first article (B5)**,
  for TaleLight and TalkieClockie.
- GPIO34 (D4), GPIO39 (D5), encoder (D6/D7), I2C (D8/D9), LED data (D10): 0.5 µA against a 10K pull is a 5 mV shift;
  no firmware effect.

**Test points TP1-TP18: no firmware change.** They make the bench checks possible: TP12 (GPIO27), TP7 (`/MUTE_N`), TP8
(XSMT) and TP9-TP11 (I2S) for the mute timing on a scope; TP2-TP6 for the protection drop; TP5 (VCC_SW) for the rail-off
level.

**Pull select as 0R parts (JP1-JP4):** JP3 (BTN39 UP) is fitted by JLC, so knob boards get the GPIO39 pull-up to the
always-on VCC and the knob wake works without hand work. JP1/JP2/JP4 are open: GPIO34 has no pull (right for a
TTP223). On v4.4 the TTP223's header pin J10.2 is still **VCC_SW**: for touch wake the module must be powered from J22
(always-on 3V3).

### 2.3 v4.4 → v4.5: USB sense on GPIO15, I2C pull-ups on VCC_SW, pre-configured jumpers

Sources in the board design: the v4.5 change itself, the jumper amendment, the pre-configured defaults (amendment 2)
and the JP5 silk labels. TaleLight FW **3.7.62** is the first firmware written for v4.5; bus parking comes from 3.7.61. TalkieClockie 1.9.91 already follows the same rail rules (`rail_pins.h`).

#### 2.3.1 GPIO15 = USB present

ESP32 VIH = 2.48 V, VIL = 0.83 V, absolute max 3.6 V. The divider ratio is 150 / 250 = 0.6:

| D32 VBUS | GPIO15 |
|---|---|
| 5.00 V | 3.00 V (HIGH) |
| 5.25 V (USB max) | 3.15 V typ., 3.18 V worst case |
| 4.75 V (USB min) | 2.85 V (HIGH) |
| 4.13 V | 2.48 V (the VIH limit) |
| no USB | 0 V (LOW; the D32's own R5 100K pulls VBUS down) |

- C17 with the 60K Thevenin source gives τ ≈ 6 ms: plug bounce and RF are filtered. On unplug the level decays with
  the D32's own C6 10 µF on VBUS (τ ~0.7 s, v4.5 review), not the divider's RC.
- Load: 20 µA from USB while plugged in, nothing from the cell. /5V is the D32 header pin 15 (VBUS, also the TP4054
  input); 5 V fed on J1 is the same net and also reads HIGH.
- **Configure:** `pinMode(15, INPUT)`. **No pull-up, no pull-down**, neither digital nor RTC. The internal pull-up
  (~45K) against R28 150K lifts an absent USB to ~2.2-2.5 V, which reads as "present" or undefined.
- **Read:** HIGH (~3.0-3.15 V) = USB present = the TP4054 can charge. LOW = on battery. Debounce it (TaleLight: 200 ms).
- **Never** call `touchRead()`, `touchAttachInterrupt()` or `esp_sleep_enable_touchpad_wakeup()` on GPIO15 (T3) on a
  v4.5 board. It is a divider node with 100 nF on it; any touch reading of it is meaningless.
- **Touch input on v4.5 = the TTP223 on J10, GPIO34 (`/SW`)**: digital, push-pull, **active HIGH**, input-only pin (no
  internal pulls on GPIO34-39). Both products support it as `touchInput: digital` (TaleLight `touch_input.h`;
  TalkieClockie `touch_input.h` / `DeviceConfig.touchInputDigital`). On v4.5 the TTP223 is powered from the always-on
  VCC as shipped (JP5), so it works in deep sleep and can wake the device. No J22 wiring is needed.
- **Deep sleep:** if GPIO15 is not a wake source, leave it an input with RTC pulls off (`rtc_gpio_pullup_dis(15)`,
  `rtc_gpio_pulldown_dis(15)`). If it is, see 2.3.5.
- **Strapping (MTDO):** GPIO15 at reset only decides whether the ROM prints its boot log on U0TXD (LOW = silent), plus
  SDIO-slave timing (never used). Boot mode and flash voltage are not affected (GPIO0/2/12). With USB in, GPIO15 is
  HIGH at reset and the log prints; on the cell only, the reset pull-up against the divider gives ~2.2 V, so the log
  may or may not print. Cosmetic. GPIO15 comes out of reset with its pull-up on: drop it at boot and wait ≥ 50 ms
  (C17 through ~86K) before judging the sense (test firmware 1.3.0 lesson).

#### 2.3.2 Solder jumpers (v4.5 ships pre-configured)

None of the jumpers is in the BOM/CPL; the two defaults that join pads are a 0.25 mm copper neck in the footprint.

| Jumper | As shipped | Effect |
|---|---|---|
| **JP2 BTN39** (GPIO39, J9 knob) | **centre + UP bridged** (neck) | R10 **2.2K** to the always-on VCC: GPIO39 idles HIGH with the rail off (about 2.7+ V even against the TaleLight knob module's own 10K to VCC_SW), the knob can wake the device |
| **JP1 SW34** (GPIO34, J10 TTP223) | **open** | No pull. The TTP223 drives the pin (push-pull, active HIGH, idles LOW) |
| **JP5 TOUCH PWR** (J10 pin 2; silk VCC_SW / TOUCH34_PWR / VCC) | **centre + VCC bridged** (neck) | The TTP223 runs from the always-on 3V3: powered in deep sleep, can wake the device on GPIO34 HIGH |

**No soldering at assembly for TaleLight, TalkieClockie or StoryBox.** Change a default only for these cases:

| Product / case | JP2 BTN39 | JP1 SW34 | JP5 TOUCH PWR |
|---|---|---|---|
| TaleLight (knob + TTP223) | as shipped | as shipped | as shipped |
| TalkieClockie (TTP223, no knob) | as shipped (GPIO39 idles HIGH through R10 2.2K; arm no wake on it) | as shipped | as shipped |
| StoryBox (future; TTP223 assumed) | as shipped, unless GPIO39 is used for something that must not be pulled up: then cut | as shipped | as shipped |
| J10 left empty (no TTP223) | | solder centre + DN, so GPIO34 does not float | |
| The TTP223 must be off in deep sleep | | | cut centre–VCC, solder centre + VCC_SW: no touch wake then |
| A pull-down on GPIO39 instead | cut centre–UP, solder centre + DN | | |
| Microswitch to GND on J10 | | solder centre + UP (active LOW: neither firmware supports that today) | |

Rules: cut the neck with a knife (meter: open), then solder one side only. Never bridge all three pads: on JP1/JP2 that
ties VCC to GND through 20K and leaves the pin at mid-rail; on JP5 it shorts VCC to VCC_SW. Firmware cannot make up for
a missing pull on GPIO34/39. Never SW34 UP with a TTP223: it fights the idle-LOW output, ~330 µA continuously, deep sleep
included. A microswitch on J10 goes to VCC with DN: both firmwares fix the digital input as active HIGH (TaleLight
`kDinActiveHigh`, TalkieClockie `DIGITAL_INPUT_ACTIVE_LOW = false`).

**If a default is cut (or a jumper left open):**
- **BTN39 cut on a knob board:** the knob works while awake only if the knob module has its own pull-up. With the rail
  off GPIO39 has no defined level. TaleLight (3.7.61+, `armKnobWake()`) samples GPIO39 for `KNOB_ARM_CHECK_MS` (30 ms)
  after the rail cut and arms the knob wake only if it reads HIGH: no wake loop, but also **no knob wake**, and on a
  floating pin a HIGH sample is still possible.
- **JP5 moved to SW:** the TTP223 is unpowered in deep sleep and GPIO34 floats (JP1 open). Arm no GPIO34 wake on such
  a unit, or bridge JP1 DN.
- **SW34 open with no module:** GPIO34 floats. Any wake armed on it can fire at random. TalkieClockie's `constants.h`
  comment ("an undriven line reads HIGH = pressed via R9") describes v3/v4.1, where R9 was hard-wired; it does not hold
  on v4.2 and later.

Compared with v4.4: v4.4 boards came with JP3 (BTN39 UP) fitted and the TTP223 header pin on VCC_SW. v4.5 boards come
with BTN39 UP bridged (same behaviour) and the TTP223 on the always-on VCC (new: touch wake without J22 wiring).

#### 2.3.3 Switched-rail rules (all revisions; v4.5 makes I2C rail-only)

The rail (POWER_CTRL, GPIO27 → Q3 VCC_SW and Q2 VBAT_SW) feeds the OLED (J11), the SD holder and its pull-ups R3-R7,
the DAC module, the encoder/knob headers (J7-J9 pin 2), the amp and the LED strip. On v4.5 the I2C pull-ups are on it
too; J10 pin 2 (the TTP223) is not (JP5 = VCC as shipped).

1. **I2C only with the rail on.** On v4.5, with the rail off, SDA/SCL sit at ~0 V through the unpowered module: a Wire
   transaction or scan fails or sees a stuck bus. Call `Wire.begin()` only after the rail is fully on and settled
   (TaleLight: `railSoftOn()` = 150 ms ramp + `RAIL_LED_SETTLE_MS` 20 ms, then `setupOled()`). TalkieClockie never
   starts I2C. (Up to v4.4 the lines idled HIGH through R8/R12 to VCC and back-powered the module.)
2. **Before every rail-off: stop the drivers, park the pins, then POWER_CTRL LOW** (TaleLight 3.7.61 `bus_park.cpp`,
   inside `railSeqOff()` on every path: sleep, the `esp_restart()` hook, a rail that was never on):
   - `Wire.end()`, `SD.end()` + `SPI.end()`, encoder interrupts detached, I2S uninstalled (after the 2.1 fade/silence).
   - SDA 21, SCL 14, SD_CS 23, SD_MOSI 22, SD_CLK 25, LCK 4, DIN 16, BCK 17, ENC_A 18, ENC_B 19: input, output disabled,
     **no pulls**. Never HIGH and never an internal pull-up into a dead rail.
   - LED data 13: driven **LOW** (WS2812 idle), never HIGH into the unpowered strip.
   - TalkieClockie 1.9.91 does the same with `kRailPins` in `rail_pins.h` (`RPA_FLOAT` / `RPA_LOW`), also at the top of
     every boot (`RAIL_OFF_BOOT`), which clears reset-default pulls such as GPIO14's (MTMS has a weak pull-up after
     reset: ~60 µA into R8 → VCC_SW on v4.5 until parked). Do the boot-time park as well.
   - Leave out of the plan: POWER_CTRL 27, GPIO15 (USB sense), the wake inputs 34 and 39, SD_MISO 36, VBAT ADC 35, the
     crystal 32/33, flash/strapping/UART pins.
3. **Soft start.** Ramp POWER_CTRL with 20 kHz PWM, 0 → 100 % duty, then plain HIGH, with the brownout detector held off
   for the ramp + `RAIL_BROWNOUT_SETTLE_MS` (1500 ms). TaleLight `RAIL_ON_RAMP_MS` 150 ms (75 steps); TalkieClockie
   75 ms (75 steps, 1.9.90). Both values are fine on every revision; on v4.5 the I2C pull-ups rise with VCC_SW during
   the ramp, which is harmless.
4. **Deep sleep isolation.** `rtc_gpio_isolate()` the RTC-capable pins of the park list (TaleLight: 14, 25, 4) and
   release the holds at the top of `setup()` (TaleLight `railParkReleaseHolds()`) before anything touches I2C, SD or
   I2S. No RTC pull-up or `gpio_hold` may keep a parked pin HIGH. `gpio_deep_sleep_hold_en()` auto-holds every digital
   pad in its current state, so park first.
5. **What v4.5 fixes and what remains.** With the plan above and R8/R12 on VCC_SW, VCC_SW should fall below 100 mV with
   the rail off (test firmware 1.3.0 PASS criterion; bench check B1, not yet measured). Left on purpose: with BTN39
   bridged UP, R10 holds `/BTN` at VCC, and the knob module on J9 (VCC_SW) sees it (TaleLight: ~0.27 mA through the
   screen module's own pull-up since R10 is 2.2K, review S1). The TTP223 on J10 runs from VCC (JP5) and drives GPIO34 only, an input-only
   pin, so it feeds nothing into the rail.

#### 2.3.4 Knowing that the board is v4.5

There is **no hardware revision a firmware can read**. `HW_ID` is `"PCBV3"` for every board from v3 to v4.5, and OTA
is scoped by `HW_ID`, so one binary runs on all of them. The revision has to come from the config, set by a person
per device. TaleLight uses this mechanism, and any product should do the same:

1. **A per-device admin setting, default = the oldest board.** TaleLight 3.7.63+: **Board revision** (`boardRev` =
   `le43` "up to v4.3" (default) | `v44` "v4.4" | `v45` "v4.5"; `firebase/functions/board_rev.js`, firmware
   `board_rev.h`, NVS `tl`/`brev`). The light derives charge sense ON from v4.5 only (NVS `tl`/`chgs`), together with
   the 13 dB amp gain (2.2) and the digital touch input: saving v4.5 resets `touchInput` to digital, the deviceState
   sends `touchInput: digital` for a v4.5 light, and the server refuses `touchInput: capacitive` on v4.5 (400).
   (3.7.62 had a separate **Charge sense** setting, `chargeSense`; the server still sends the derived `chargeSense`
   for 3.7.62.)
2. **Digital touch input required.** The feature is active only while `touchInput` is digital (GPIO34). With
   capacitive input, GPIO15 belongs to the touch driver.
3. **A boot self-test of the divider** (`chgBootInit()`, `chgDividerPresent()` in `charge_state.cpp`): read GPIO15 with
   the internal pull-down, then with the pull-up, 0.5 ms each. On v4.5, C17 holds the node (τ ≈ 4.5 ms against the
   ~45K internal pull), so both reads agree. On v3-v4.4, GPIO15 goes only to the open touch pin (v4.4: through R26), so
   the reads follow the pulls and disagree → charge sense stays off. Then GPIO15 goes back to a plain input, no pull.
4. Setting changes: TaleLight applies OFF at the next sync, ON from the light's next wake (that boot's touch driver may
   already own the pad).

TaleLight's revision field is `boardRev` (3.7.63); TalkieClockie has none yet (separate `touchInput` / `ampGainDb`).

**What firmware must not do on v3-v4.4 boards:** there GPIO15 **is** the native touch pad (T3). Never treat it as USB
sense there (it floats: the reading is random), and never disable the capacitive path for a board that uses it.
Default to "charge sense off" for every existing unit.

#### 2.3.5 The charge state machine (generic)

The reference implementation is TaleLight's pure, host-tested `ChargeTracker` (`firmware/include/charge_state.h`,
`firmware/src/charge_state.cpp`, 19 native tests in `test/test_charge_state`). The values are the `ChargeCfg` defaults
and the `CHG_*` constants in `constants.h`:

| State | Condition |
|---|---|
| `ON_BATTERY` (`CHG_ON_BATTERY`) | USB absent (or charge sense off) |
| `CHARGING` (`CHG_CHARGING`) | USB present, and VBAT below the full line **or still rising** |
| `CHARGED` (`CHG_CHARGED`) | USB present, VBAT ≥ full line, steady for the hold time |

| Parameter | Value | Name |
|---|---|---|
| USB debounce | GPIO15 must hold a new level **200 ms** | `usbDebounceMs` |
| USB read at boot / sleep entry | boot: sampled 5 ms (**30 ms** after a USB wake), present only if every sample is HIGH; sleep entry: sampled **30 ms**, present if any sample is HIGH | `CHG_USB_SETTLE_MS`, `chgBootInit()`, `chgArmUsbWake()` |
| VBAT sample | every **2 s** while USB is in; each = 16 averaged ADC reads on GPIO35 (×2 divider) | `CHG_VBAT_SAMPLE_MS`, `BATTERY_ADC_SAMPLES` |
| VBAT filter | EMA: `filt = (3·filt + new) / 4` | `feedVbat()` |
| Full line | filtered VBAT **≥ 4150 mV** | `fullMv` |
| Full hold | **3 min** at/above the line without rising | `fullHoldMs` = 180000 |
| "Still rising" | a rise of **> 15 mV** over the hold restarts the hold | `riseMv` |
| Back to CHARGING | filtered VBAT **< 4080 mV** for **1 min** (the TP4054 restarts at ~4.05 V); a short dip (a tale playing) keeps CHARGED | `rechargeMv`, `rechargeHoldMs` = 60000 |
| Start state | every plug-in and every boot with USB starts at **CHARGING** | `begin()`, `feedUsb()` |

- **VBAT while charging is not the cell voltage.** It reads ~30-100 mV high under charge current and ~4.2 V in the
  TP4054's CV phase (an estimate, not measured on v4.5). Derive no battery % while USB is in. TaleLight shows none and
  reports `charging`/`charged` plus the raw filtered mV.
- **No USB, no cell:** VBAT is the charger output (4.15-5.2 V, unsteady); the state machine calls it CHARGING/CHARGED.
  Acceptable for an indication; don't log it as a cell reading.
- **Low battery on USB:** do not force the low-battery sleep while USB is present (TaleLight `abortIfBatteryLow()`
  returns early when `chgKeepAwake()`).

**Stay awake while USB is present.** In deep sleep the rail is off, so no LED can show anything. TaleLight never
deep-sleeps while charge sense is active and USB reads present ("dormant", `chgDormantEnter()`): screen off and lamp
hidden as in sleep, Wi-Fi off, LEDs show the charge state, any input wakes it as from sleep, and the hourly and 02:00
syncs run from `loop()` on the plan a sleep would have armed. Unplugged while dormant → deep sleep at once. Bench note:
a USB serial cable counts as "charging", so a device with the feature on never sleeps on the bench.

**USB plug-in wakes the device** (`chgArmUsbWake()`, `chgPlanWakeLayout()`, `chgClassifyWake()`). GPIO15 is RTC_GPIO13,
so it can be an ext0 or ext1 source, active HIGH. The classic ESP32 has one ext0 pin and one ext1 mask with a single
mode (ALL_LOW or ANY_HIGH), so the wake sources share:
- TaleLight's normal sleep: ext0 = GPIO34 HIGH (TTP223), ext1 = GPIO39 ALL_LOW (knob).
- With charge sense: **ext1 ANY_HIGH {GPIO34, GPIO15}** + the knob moved to **ext0 LOW**. With no input wake armed:
  ext0 = GPIO15 HIGH. With the input's release wake armed (ext0 LOW on GPIO34): no USB wake for that sleep.
- After the wake, `setup()` maps the raw cause back to input / knob / USB from the layout saved in RTC memory
  (`rtcChgLayout`) and `esp_sleep_get_ext1_wakeup_status()`. A press wins over a plug-in at the same instant.
- RTC pulls on GPIO15 off in sleep.
- A product with no knob (TalkieClockie) has ext1 free: ext1 ANY_HIGH on GPIO15 (plus GPIO34 if its ext0 is taken).

**No wake loop** (TaleLight 3.7.62): never arm the GPIO15 HIGH wake while GPIO15 reads HIGH. TaleLight never sleeps with
USB in; if a sleep is entered with USB present anyway (console `sleep`), no USB wake is armed and the timer is capped at
`CHG_USB_SLEEP_TIMER_S` = 60 s. A USB wake that finds no USB goes back to sleep; after `CHG_FALSE_WAKE_MAX` = 3 in a
row the USB wake is no longer armed until any other wake (`rtcChgFalseWakes`).

#### 2.3.6 Things that did not change in 4.4 → 4.5

The pin map (all GPIOs except 15), the LED strip on GPIO13, the battery ADC on GPIO35 (×2 divider), the RTC crystal on
32/33, the SD/I2S/encoder pins, the mute network on GPIO27, the amp gain, the cell protection, the outline and holes
(only J12's 1.0 mm hole at (121.0, 90.5) is gone).

---

## 3. Per-board settings table

What to set, solder and expect per board revision. Setting names and values are the real ones from the firmware
(TaleLight 3.7.62 / TalkieClockie 1.9.91 / test firmware 1.3.0). v4 and v4.1 are v3 plus small changes (v4.1 adds J22,
the always-on 3V3 header) and behave like v3 here.

| | **v3** (TalkieClockie fleet) | **v4.2** ("AudioApp 4.2") | **v4.3** | **v4.4** | **v4.5** |
|---|---|---|---|---|---|
| **TaleLight: set Board revision =** (admin console, `boardRev`, FW 3.7.63+; sets amp gain, charge sense and, on v4.5, the digital touch input in one go) | **up to v4.3** (`le43`, the default) | **up to v4.3** | **up to v4.3** | **v4.4** (`v44`) | **v4.5** (`v45`) |
| **Touch input hardware** | native pad on GPIO15 (J12, direct), or a TTP223 on J10 → GPIO34 | same as v3 | same as v3 | native pad on GPIO15 through R26 510R + D3 TVS (J12), or TTP223 on GPIO34 | **TTP223 on GPIO34 only** (GPIO15 = USB sense) |
| **`touchInput`** (TaleLight admin **Touch input**; TalkieClockie `touchInput` → `touchInputDigital`) | `capacitive` ("Native touch (GPIO15)") or `digital` ("Digital touch module (GPIO34, active high)"), whichever is fitted | same | same | same | **`digital` (required)** |
| ↳ firmware default | TaleLight: `digital` for a light with no stored value (3.7.39+; server `TOUCH_INPUT_DEFAULT`), `capacitive` for legacy config files. TalkieClockie: `touchInputDigital = false` (capacitive) | | | | same defaults: a TalkieClockie v4.5 unit must be provisioned `digital` |
| **TTP223 supply for touch wake** | D32 3V pin (always on); J10.2 is VCC_SW | **J22** (always-on 3V3); J10.2 is VCC_SW | J22 | J22 | **J10.2 via JP5** (VCC as shipped); J22 spare |
| **SW34 pull (GPIO34)** | R9 10K to VCC, hard-wired: remove R9 with a TTP223 (else 0.33 mA always) | 2-pad bottom jumpers JP1 SW34 UP / JP2 SW34 DN, **both open** as shipped | same as v4.2 | 0R positions JP1 UP (bottom) / JP2 DN (top), **both DNP** | 3-pad **JP1 SW34, open** as shipped |
| **BTN39 pull (GPIO39)** | R10 10K to VCC, hard-wired | 2-pad JP3 BTN39 UP / JP4 BTN39 DN, **both open** as shipped: **bridge JP3 by hand** on knob boards | same as v4.2 | **JP3 0R fitted by JLC (UP)**, JP4 DNP | 3-pad **JP2 BTN39, bridged centre + UP** (cuttable neck); R10 **2.2K** (amendment 3) |
| **JP5 TOUCH PWR** (silk TOUCH34_PWR) | – | – | – | – | **bridged centre + VCC** (cuttable neck) |
| **Charge sense** (TaleLight: derived from Board revision since 3.7.63; 3.7.62 `chargeSense`, NVS `tl`/`chgs`) | `false` (no sense hardware) | `false` | `false` | `false` | `true` optional (TaleLight 3.7.62+, needs `touchInput: digital`; self-test at boot). TalkieClockie: none yet |
| **Amp** | plug-in PAM8403 module (no SHDN), plug-in GY-PCM5102 DAC (XSMT tied to VCC_SW) | same as v3 | on-board U4, 20.1 dB, mute RC on SHDN + XSMT | on-board U4, **12.8 dB** | same as v4.4 |
| **`ampGainDb`** (TaleLight: derived from Board revision since 3.7.63, 3.7.55-3.7.62 admin **Amplifier gain**, NVS `tl`/`amp13`; TalkieClockie 1.9.88+) | `20` | `20` | `20` | **`13`** | **`13`** |
| **Audio sequencing needed** | no mute hardware: the 3.7.15 quiet-down (50 ms zeros, I2S off, 40 ms, rail off) helps; rail-edge clicks expected | same as v3 | **yes** (2.1): I2S silence from rail fully on, fade 30 ms + 50 ms zeros + 40 ms quiet before rail-off, GPIO27 driven LOW ≥ 1 ms (TaleLight 5 ms) before INPUT/reset; GY-PCM5102 H3L open | yes, same as v4.3 | yes, same as v4.3 |
| **GPIO27 (POWER_CTRL) load** | R1 100R: ~18-20 mA, pin sags to 2.5-2.8 V | same | same | R1 4.7K + R23: 0.55 mA | same as v4.4 |
| **Cell protection on board** | none (Q4 reverse polarity from v4.2) | Q4 only | Q4 only | Q4 + DW01A/FS8205A: cuts at 2.4-2.6 V; VBAT reads ~6 mV/100 mA low | same as v4.4 |
| **Knob wake** (GPIO39 LOW; TaleLight 3.7.61+ arms it only if GPIO39 reads HIGH 30 ms after the rail cut) | yes (R10) | **only if JP3 BTN39 UP was bridged by hand** | same as v4.2 | yes (JP3 fitted) | yes (JP2 bridged); TaleLight's S1 resolved by R10 2.2K (see below) |
| **Touch wake** | capacitive: touch-pad wake. TTP223: ext0 GPIO34 HIGH if powered from always-on 3V3 | same; TTP223 on J22 | same | same; ESD re-check (B5) | **TTP223 ext0/ext1 GPIO34 HIGH**, works as shipped |
| **Known leaks in sleep** (rail off, pins parked as in 2.3.3) | R8/R12 (VCC) back-power the OLED/I2C module: VCC_SW ~1.05-1.2 V, ~1 mA; R9 vs an idle TTP223: 0.33 mA unless R9 removed | I2C back-feed as v3; SW34 UP with a TTP223 would add 0.33 mA (don't) | as v4.2 | as v4.2, plus R10 (JP3) → TaleLight screen module's own pull-up to VCC_SW: ~0.15 mA; DW01A supply current (a few µA) | I2C path **removed** (target VCC_SW < 100 mV); R10 (2.2K) → screen module ~0.27 mA remains (TaleLight, S1); DW01A; TTP223 a few µA (intended); GPIO15 divider: 0 from the cell |
| **Test firmware** (`test-firmware/`) | `board v3` | `board v4.2` | `board v4.3` | `board v4.4` | **`board v4.5`** (needs ≥ 1.3.0, final texts ≥ 1.4.0, the default there; 1.2.3 stops at v4.4) |
| ↳ product profile | `profile tl` (TaleLight) or `profile tc` (TalkieClockie), any board | | | | |

Notes:
- **S1 (v4.5 review), resolved by R10 2.2K:** on TaleLight, R10 10K (VCC) against the screen module's own SW pull-up
  (~10K to VCC_SW) put GPIO39 at ~1.7-1.8 V in deep sleep, in the undefined band, so `armKnobWake()` would refuse to
  arm (no knob wake) or a marginal HIGH would give spurious wakes. Amendment 3 (2026-12-09, BOM only) made R10 2.2K:
  GPIO39 now sits at about 2.7+ V (VIH 2.475 V) for ~0.27 mA in sleep. No firmware change and no module rework needed;
  confirm the level on the first article.
- Settings that do not depend on the board: `screenRotation` (0 | 180, for an OLED mounted upside down),
  `touchPressDropPct` (capacitive sensitivity), volume, brightness.
- TalkieClockie's admin/config names: `touchInput` (`"digital"` → `touchInputDigital`), `ampGainDb` (20 | 13).

---

## 4. Device-specific: light indication of charging / charged

### 4.1 TaleLight (FW 3.7.62, as implemented)

Spec by Zvika (2026-12-08): while on the charger the light keeps **all** its normal functions. The
**only** change is that the LEDs indicate charging / charged. Nothing on the OLED changes. Active only with
`chargeSense` on, `touchInput` digital and the divider self-test passed (2.3.4).

**Priority** (`applyLeds()`, `firmware/src/main.cpp`), first match wins:

| # | Situation | LEDs |
|---|---|---|
| 1 | A tale is playing | The playback rainbow. No charge cue. (While playing, a charge state change is applied only when playback stops.) |
| 2 | Unseen new tales, and the light is awake (not dormant) | The new-tales purple pulse, as before |
| 3 | Night light on (lamp level 1-3), awake | **CHARGING:** the user's level with a sine breathing around it (below). **CHARGED or on battery:** the constant level. No green. |
| 4 | Lamp off (or hidden because the light is dormant on USB) + CHARGING | **Amber breathing** |
| 5 | Lamp off (or dormant) + CHARGED | **Dim green, constant** |
| 6 | Otherwise | Off |

"Dormant" = idle on USB where the light would otherwise be in deep sleep (2.3.5). The lamp is hidden then, exactly as in
sleep, so a dormant light shows amber/green whatever the lamp was. A tap wakes it with the touch wake's lamp step, as
from sleep. Sync and OTA colour cues behave as before.

**Lamp breathing while charging** (`chargeLampPulse()` in `charge_state.cpp`; `ledLampChargePulse()` in `main.cpp`).
The lamp's level table is non-linear. These are drive values out of 255, before the brightness %:
`LAMP_LEVEL_PWM_1/2/3` = **45 / 92 / 255**, colour `LAMP_COLOR` = **0xFFC81C** (R255 G200 B28). The pulse of level *i*
runs between low *i* and high *i*:

- lowest level: low = L1 × 0.8, high = L1 + (L2 − L1) × 0.2
- middle level(s): low = Li − (Li − Li−1) × 0.2, high = Li + (Li+1 − Li) × 0.2
- top level: low = Ltop − (Ltop − Ltop−1) × 0.2, high = min(Ltop × 1.2, cap)
- cap = the top level at 100 % brightness, i.e. today's maximum strip drive: `255 × 100 / brightnessPct`
  (`chargeLampCapPwm()`). If the cap is below the level, high = the level (it then only breathes down).

The pulse is applied on the drive value **before** the brightness %. This firmware has no gamma and no power-limiter
stage: the level table itself is the perceptual scale. Each channel clamps at 255.

| Level | Drive (of 255) | Low | High at brightness ≤ 83 % (incl. the default 40 %) | High at 100 % brightness |
|---|---|---|---|---|
| 1 | 45 | 36.0 | 54.4 | 54.4 |
| 2 | 92 | 82.6 | 124.6 | 124.6 |
| 3 | 255 | 222.4 | 306.0 | 255 (cap) |

(The top level's high is 306 while the cap 25500 / brightness ≥ 306, i.e. at brightness ≤ 83 %; above that, high = the
cap, falling to 255 at 100 %. Brightness is capped at 100 % in firmware.)

Approximate strip RGB at the default brightness 40 % (± 1 count from rounding):

| Level | Low | Level (steady) | High |
|---|---|---|---|
| 1 | (14, 11, 2) | (18, 14, 2) | (22, 17, 2) |
| 2 | (33, 26, 4) | (37, 29, 4) | (50, 39, 5) |
| 3 | (89, 70, 10) | (102, 80, 11) | (122, 96, 13) |

**Amber (lamp off, CHARGING):** `COLOR_CHARGING` = **0x401200** (R64 G18 B0) at the peak, about lamp level 1's light.
Breathing between **10 %** (`CHG_AMBER_FLOOR_X1000` = 100) and **100 %** of that colour, then scaled by the brightness %
like every status colour: at 40 % ≈ (3, 1, 0) → (26, 7, 0). R:G ≈ 3.5:1 because green carries ~1.7× the light of red
per count on this WS2812B strip.

**Dim green (lamp off, CHARGED):** `COLOR_CHARGED` = **0x001A00** (G26), constant, scaled by the brightness %
(≈ (0, 10, 0) at 40 %).

**Shape and timing** (`breatheValue()` in `charge_state.cpp`; `BreatheEffect` in `led_util.cpp`):
- Sine breathing, `v = low + (high − low) × ½ × (1 − cos θ)`, one full cycle (low → high → low) per
  `LED_CHARGE_BREATHE_MS` = **3.5 s**. Same period for the lamp pulse and the amber.
- The phase starts **at** the current value and rises: the lamp pulse starts at the level, the amber at its floor, so
  there is no jump. A tap's crossfade lands on the plain level and the pulse takes over after it.
- Re-applying the same range keeps the phase; a brightness change does not restart it.
- Frames go through the strip frame gate: at most one frame per `LED_MIN_FRAME_MS` = **33 ms** (30 fps), and no frame
  identical to the last one sent.

**Also reported** (not shown on the light): every deviceState request adds `&charge=on_battery|charging|charged&vbat=<mV>`
(signed); the admin console shows it. Remote log `ev=chg`.

Not verified on hardware: no v4.5 board existed when this was written.

### 4.2 TalkieClockie: still to be defined

No charging indication is specified or implemented for TalkieClockie (FW 1.9.91). Its hardware differs from TaleLight:
8 LEDs (`LED_COUNT` 8) on GPIO13, no OLED (it never starts I2C), no knob, and the touch input defaults to **capacitive
on GPIO15** (`device_config.cpp`: `touchInputDigital = false`). Before a TalkieClockie runs on v4.5, its firmware has to
decide:

1. **Touch input on v4.5:** TalkieClockie units on v4.5 must run `touchInput: digital` (TTP223 on GPIO34). Decide how
   that is ensured (admin setting per unit, or a refusal like TaleLight's 400 when charge sense and capacitive are both
   set), and make sure no code path calls `touchRead()` / touch-pad wake on GPIO15 on such a unit.
2. **Whether to indicate charging at all**, and the on/off setting for it (default off, per device, as TaleLight).
3. **The LED look** for CHARGING and CHARGED on its 8-LED strip: colours, levels, breathing or constant, and its
   brightness scaling.
4. **Priority** against its own LED effects (e.g. the announcement's purple sparkle, the sync and OTA cues).
5. **Sleep policy on USB:** stay awake (as TaleLight) or not, and how its hourly announcement / sync schedule runs while
   awake.
6. **Wake layout:** with no knob, ext1 is free: e.g. ext1 ANY_HIGH on GPIO15 for the plug-in wake, ext0 for the TTP223.
   The no-wake-loop rules in 2.3.5 still apply.
7. **Thresholds:** reuse TaleLight's `ChargeTracker` values (4150 mV / 3 min / 4080 mV / 1 min / 200 ms) or justify
   others.
8. **Reporting** to its backend, if any.

Until then TalkieClockie on v4.5 must at least follow 2.1-2.3.3 (no touch on GPIO15, `ampGainDb` 13, the jumpers, the
rail rules it already implements).

---

## 5. Compliance checklists per product

Ticked = verified in that product's code on 2026-12-08 (file/constant named). Unticked = not done, not verified, or a
bench item. Re-tick for your own release.

### 5.1 TaleLight (FW 3.7.62)

**All boards from v4.3**
- [x] I2S silence (clocks + zeros) right after the rail is fully on, at every switch-on (`railSoftOn()`, 3.7.44).
- [x] Fade (`AUDIO_STOP_FADE_MS` 30) + zeros (`AUDIO_RAIL_OFF_SILENCE_MS` 50) + I2S off + `AUDIO_RAIL_OFF_QUIET_MS` 40
      before every rail-off (`railOff()`).
- [x] GPIO27 driven LOW `RAIL_OFF_LOW_HOLD_MS` (5 ms) before INPUT / reset; `esp_restart()` shutdown hook
      (`railRegisterRestartHook()`).
- [ ] Bench B4: no click at rail-on/off on a real v4.3+ board (TP7/TP8/TP9-11 on a scope).

**From v4.4**
- [x] `ampGainDb` setting exists (3.7.55, admin **Amplifier gain**, default 20; 13 → ceiling × 2.321, clamped).
- [x] TaleLight 3.7.63: one admin setting, **Board revision**, replaces Amplifier gain + Charge sense (default up to v4.3).
- [ ] Provisioning: every v4.4 light set to **Board revision = v4.4** and every v4.5 light to **v4.5** (per device, by the admin).
- [x] Battery thresholds above the DW01A cut (`BATTERY_CRITICAL_MV` 3000 > 2.6 V).
- [ ] Bench B5: capacitive touch thresholds re-checked with D3/R26 (v4.4 lights using `capacitive`).
- [ ] Bench G1-G3: DW01A power-up latch / OC trip / reversed cell with USB (v4.4 review).

**v4.5**
- [x] With charge sense active: GPIO15 `INPUT`, no digital or RTC pull, awake and in deep sleep, and no `touchRead()`
      of it (`tinSetPadReserved(gChgActive)`, 3.7.62).
- [ ] With charge sense **off**, a v4.5 light in digital mode still runs `touchSenseBegin()` = `touchRead()` on GPIO15
      (the capacitive driver "stays initialised" for a live switch back): against rule 2.3.1. No known harm, but fix it
      (O7).
- [x] `chargeSense` off by default, per device; server refuses it with `capacitive` (`charge_sense.js`).
- [x] Divider self-test at boot (`chgDividerPresent()`).
- [ ] Provisioning: every v4.5 light set to **Board revision = v4.5** (3.7.63+: charge sense on and touch input
      digital in one go; a stored `capacitive` is reset and refused).
- [x] Digital touch active HIGH, debounce 30 ms fixed (`tinNormalize()`); GPIO34 wake armed only if released after the
      rail cut; knob wake armed only if GPIO39 HIGH (`armKnobWake()`).
- [x] `Wire.begin()` only after the rail is on; drivers stopped and pins parked before every rail-off
      (`bus_park.cpp`, 3.7.61); RTC-capable parked pins isolated, holds released at boot (`railParkReleaseHolds()`).
- [ ] Park at the top of every boot (as TalkieClockie's `RAIL_OFF_BOOT`): not found in 3.7.62 (minor: GPIO14's reset
      pull-up feeds ~60 µA into VCC_SW on v4.5 until the first rail cycle).
- [x] Charge state machine, stay awake on USB, plug-in wake, no wake loop (2.3.5).
- [ ] Log text names the v4.5 jumper: `armKnobWake()` still says "JP3/R10 open?" (on v4.5 it is JP2).
- [ ] Admin console **Touch input** wiring help mentions v4.1/v4.2/v3 only (J22, SW34): add "v4.5: J10 as-is (JP5 =
      VCC), nothing to solder; v4.4: power the module from J22".
- [ ] Bench on a real v4.5: plug-in wake, self-test, thresholds vs a real TP4054 curve, VCC_SW < 100 mV rail off, S1
      (GPIO39 level in deep sleep with the screen module: expect ~2.7 V with R10 2.2K).

### 5.2 TalkieClockie (FW 1.9.91)

**All boards from v4.3**
- [x] Soft start 75 ms / 75 steps, 20 kHz, brownout held off (`RAIL_ON_RAMP_MS`, `railSoftOn()`).
- [x] Pins parked before rail-off and at every boot (`kRailPins`, `rail_pins.h`, `RAIL_OFF_BOOT`).
- [x] First audio `ANNOUNCEMENT_START_DELAY_MS` (200 ms) after the rail is fully on, after XSMT (≤ 148 ms).
- [ ] I2S silence from rail-on and a fade before rail-off (2.1): not implemented as such (blocking plays, I2S
      uninstalled before the plain-LOW rail cut); whether that is click-free on v4.3+ is unverified (O4).
- [x] GPIO27 driven LOW before every `esp_restart()`: `railOffBeforeRestart()` for its own restarts, and the
      `railShutdownHandler()` (registered by `railPinsBoot()`) for library restarts (WiFiManager, OTA).

**From v4.4**
- [x] `ampGainDb` setting exists (1.9.88, default 20; 13 → step × 65/28).
- [ ] Provisioning: every v4.4 / v4.5 unit set to `ampGainDb: 13`.
- [x] Battery thresholds above the DW01A cut (`BATTERY_CRITICAL_MV` 3000, `BATTERY_RESUME_MV` 3700).
- [ ] After a DW01A cut (power-on reset): time re-synced before the first announcement: not verified.
- [ ] Bench B5 (capacitive thresholds with D3/R26) and B2 (rail-on without a DW01A trip) on v4.4.

**v4.5**
- [ ] Default or provisioning ensures `touchInput: digital`: default is capacitive (`touchInputDigital = false`).
- [ ] No `touchRead()` / touch-pad wake on GPIO15 when digital (to verify in its code before a v4.5 release).
- [x] Digital input active HIGH (`DIGITAL_INPUT_ACTIVE_LOW = false`), ext0 wake on GPIO34.
- [x] Wake on GPIO34 armed only after the arm check following the rail cut (`DIN_ARM_SETTLE_MS` 120).
- [ ] `constants.h` comment on `DIGITAL_INPUT_PIN` ("R9 10k pull-up", "J10 = [1 GND, 2 VCC_SW, 3 /SW]", "undriven
      reads HIGH") updated for v4.2+ / v4.5 (JP1 open, J10.2 = always-on VCC via JP5).
- [ ] GPIO15 as `INPUT` without pulls (awake and RTC) if it is not used.
- [ ] Charging indication: the eight decisions of 4.2.

### 5.3 StoryBox (future product on this board)

- [ ] Uses `HW_ID` "PCBV3" (one binary for v3-v4.5) and per-device settings for what differs: `touchInput`,
      `ampGainDb`, and `chargeSense` if it indicates charging.
- [ ] Touch = TTP223 on GPIO34, active HIGH, `touchInput: digital` by default on v4.5; never `touchRead()` GPIO15 there.
- [ ] Audio sequencing of 2.1 (I2S silence from rail-on, fade, GPIO27 LOW before reset/sleep), with `AUDIO_SW_PIN` -1.
- [ ] `ampGainDb` 13 on v4.4+ (gain ceiling × 65/28, clamped to full scale).
- [ ] Soft start (20 kHz PWM ramp 75-150 ms, brownout held off); bus park before every rail-off and at boot; no I2C, SD
      or I2S with the rail off.
- [ ] Battery thresholds ≥ 3.0 V resting; no battery % while on USB; cold-boot handling after a protection cut.
- [ ] Jumpers as shipped on v4.5 (2.3.2); on v4.2/v4.3 bridge BTN39 UP by hand only if GPIO39 is a button to GND.
- [ ] If it indicates charging: the 2.3.5 rules (debounce, thresholds, stay awake, plug-in wake, no wake loop).
- [ ] Bench on a real board with the test firmware (`board v4.5`, `profile` = the nearest product).

---

## 6. Open items

Found while writing this guide (2026-12-08). None needs a PCB change.

| # | Item | Where | Status |
|---|---|---|---|
| O1 | The amp-gain setting **is implemented** (TaleLight 3.7.63: Board revision v4.4 / v4.5; `ampGainDb` 20 \| 13: TaleLight 3.7.55-3.7.62, TalkieClockie 1.9.88), but its default is the oldest board (20 dB): every v4.4/v4.5 unit must be set by hand, or it plays 7.3 dB quiet. Same for `touchInput: digital` on v4.5 TalkieClockie units. | provisioning | open (review S2) |
| O2 | **Test firmware gap:** 1.3.0 predates v4.5 amendment 2. `board v4.5` prints "all open as shipped" and "TaleLight knob: JP2 BTN39 centre+UP" (it is already bridged), knows nothing about JP5, and `sleep_din` still says "The TTP223 must be powered from J22" (on v4.5 J10.2 is VCC via JP5). | `test-firmware/` `main.cpp` `printBoardNotes()`, `hwtest_logic.cpp` `knobPullHint()`/`dinPullHint()`, `tests_sleep.cpp` | **fixed in test firmware 1.4.0** (final v4.5 texts, `din` with the rail off; plus `levels` S1, `sleep`, `mute`, `prot` G1-G3; not yet run on a board) |
| O3 | **Test firmware gap:** the `volume` test plays at the product's 20 dB ceiling (`profileMaxGain()` 0.1066 / 0.1333) on every board; there is no 13 dB option, so on v4.4/v4.5 it is 7.3 dB below what the product plays with `ampGainDb` 13. | `test-firmware/src/main.cpp` | **fixed in 1.4.0**: tones × 65/28 on `board v4.4` / `v4.5` |
| O4 | TalkieClockie does not start an I2S silence stream at rail-on or fade before rail-off (2.1); its first audio comes after XSMT. Unverified whether that clicks on v4.3+. | TalkieClockie firmware | bench B4 |
| O5 | TaleLight small text items: `armKnobWake()` log names JP3 (v4.5: JP2); the admin **Touch input** wiring help covers v3/v4.1/v4.2 only; `touch_input.h` header comment still calls capacitive the default (it is digital since 3.7.39). No park at the top of boot (minor, 5.1). | TaleLight firmware | open |
| O6 | Bench gates never run: v4.4 G1-G3 (DW01A latch / OC / reversed cell), B4 (mute timing), B5 (touch with ESD parts), v4.5 B1 (VCC_SW < 100 mV), S1 (knob level in sleep with the TaleLight screen module: resolved by R10 2.2K, confirm ~2.7 V), S4 (USB-absent margin warm). | first articles | open |
| O7 | TaleLight on v4.5 with `chargeSense` **off** and `touchInput: digital` still initialises the capacitive driver on GPIO15 (`tinBegin()` calls `touchSenseBegin()` unless `tinSetPadReserved()` was set, which happens only when charge sense is active). That `touchRead()`s the divider node. No known harm, but against 2.3.1. Fix (review S2's "better" option): reserve the pad whenever `chgDividerPresent()` sees the divider, whatever the setting. | `firmware/src/touch_input.cpp` `tinBegin()`, `main.cpp` `tinSetPadReserved(gChgActive)` | open |
| O8 | Correction to the v4.5 review S2: TaleLight's factory default is **digital**, not capacitive (3.7.39); TalkieClockie's is capacitive. A TaleLight with a stored `capacitive` still needs the admin change. | `REVIEW_v4.5.md` S2 | noted here |

---

## 7. How the diffs were made

All from a clean checkout of the board design (2026-12-08), KiCad 10 (`kicad-cli`).

```sh
K=~/Applications/KiCad/KiCad.app/Contents/MacOS/kicad-cli
KP=~/Applications/KiCad/KiCad.app/Contents/Frameworks/Python.framework/Versions/3.9/bin/python3
for v in 4.2 4.3 4.4 4.5; do
  $K sch export netlist --format kicadxml -o net_$v.xml soundapp/v$v/soundapp-v$v.kicad_sch
done
S=pcb/soundapp-v4.5/scripts
python3 $S/netdiff.py net_4.2.xml net_4.3.xml                     # schematic nets
$KP $S/netdiff.py pcb/soundapp-v4.2/soundapp-v4.2.kicad_pcb pcb/soundapp-v4.3/soundapp-v4.3.kicad_pcb   # PCB pad nets
$KP $S/cmpboards.py pcb/soundapp-v4.2/soundapp-v4.2.kicad_pcb pcb/soundapp-v4.3/soundapp-v4.3.kicad_pcb # footprints, outline, holes
# (same for 4.3 -> 4.4 and 4.4 -> 4.5) + a part diff (ref -> value / footprint / DNP) of the netlists
# and a diff of the PCB_TEXTs on F.Silk / B.Silk.
```

Results: the PCB pad-net diff equals the schematic diff for every pair; Edge.Cuts is identical for every pair; holes
change only where 1.1/1.2 say (4.2 → 4.3: the J16-J19 socket holes; 4.4 → 4.5: J12's hole). `cmpboards.py` reports no
moved footprint except the pull-select jumpers (4.3 → 4.4, 4.4 → 4.5).
