# soundapp v4.4 (silk "AudioApp 4.4")

v4.4 is a copy of `soundapp/v4.3` (AudioApp 4.3, main `e689876`) with the improvements proposed in the v4.3 pre-production review (kanban t_d2371953). v4.3 itself is unchanged.

- **Project files:** renamed to `soundapp-v4.4.*`.
- **Labels:** the silkscreen reads "AudioApp 4.4". The title blocks read "soundapp (AudioApp 4.4)", rev 4.4.
- **Mechanical:** the outline, all holes and every connector and existing part are at the same position and rotation as in v4.3. This was checked by script (`scripts/cmpboards.py`). The TaleLight dev/0.12.0 and TalkieClockie dev/0.6.3 enclosures fit unchanged.
- **New parts:**
  - On top: all SMD and at most 1.45 mm tall (SOT-23-6). Most sit under the D32 module, which has an 8.5 mm gap.
  - On the bottom: copper test-point pads only, plus the JP1 footprint. JP1 is not fitted.

All schematic and PCB changes are scripted (`scripts/`, see `scripts/README.md`). The scripts regenerate v4.4 from the frozen v4.3 files. The v4.3 change log is in `../v4.3/CHANGES.md`.

## 1. Q1 drive: R1 100 Ω → 4.7 K, new R23 100 K base pull-down

| Ref | v4.3 | v4.4 | LCSC |
|---|---|---|---|
| R1 (GPIO27 → Q1 base) | 100R | **4.7K** 0805 | C17673 (Basic; same line as R8/R12) |
| R23 (Q1 base → GND) | – | **100K** 0805 | C149504 (Basic; same line as R19) |

**GPIO27 / POWER_CTRL:**
- **Current:** GPIO27 now sources **0.55 mA**. v4.3 drew 17.6-20.4 mA, which pulled the pin down to 2.5-2.8 V.
- **Pin level:** the pin stays at **3.28 V**.
- **Base drive:** Ib is 0.54 mA. Q1 needs 1.5-2.1 µA (Ic 0.29-0.41 mA at hFE 200), so it is still overdriven about 270-380×.
- **Turn-on threshold:** about 0.73 V at the pin.
- **R23 role:** keeps Q1 off while GPIO27 floats (reset, deep sleep, flashing).

**MUTE_N:** D1 is now reverse-biased by 0.28 V while the rail is on. In v4.3 it sat at the edge of conduction into the drooping pin.
- MUTE_N now reaches its full divider level of **3.00 V**, against 2.6-2.9 V in v4.3.
- That leaves an XSMT high margin of **0.69 V** (threshold 0.7 × 3.3 = 2.31 V).

**Mute RC:** the values are unchanged (R19 100K, R20 1M, C15 1 µF, D1 + R22 100R). Bracket over tolerance and an optional SHDN pull-up (`scripts/calc.py`, `scripts/timing_v4.4.txt`):

| Event (after the rail is fully on) | Time |
|---|---|
| U4 SHDN > 1.5 V | 34-70 ms |
| DAC XSMT > 0.7 × DVDD | 60-148 ms |
| Mute on rail-off (GPIO27 low through D1/R22): MUTE_N < 0.4 V | ≤ 0.42 ms (unchanged) |

- **TaleLight (FW 3.7.44+):** the rail soft-starts over 150 ms, and the PWM low phases hold MUTE_N at 0 V. I2S silence starts at about 151 ms.
  - SHDN releases at **184-220 ms** and XSMT at **210-298 ms** after rail-on starts.
  - Both are therefore at least 33 ms after the silence starts. ✅
- **TalkieClockie:** the rail is switched hard, and audio starts at `ANNOUNCEMENT_START_DELAY_MS` = 200 ms. XSMT releases at ≤ 148 ms, leaving 52 ms of margin. ✅ (unchanged)

**Rail switching speed:**
- **Turn-on:** Q1 can still sink ≥ 100 mA (Ic-limited), so the AO3401A gates (2 × 645 pF, about 2 × 6 nC) discharge in about 0.1 µs, as in v4.3.
- **Turn-off:** R2 10K, τ = 12.9 µs, about 28 µs through the Miller plateau. Unchanged.
- **Q1 storage time:** Q1 stores about 35× less base charge, so it releases faster than in v4.3.
- **Soft start:** the 20 kHz soft-start PWM is unaffected.

## 2. Cell protection: U5 DW01A + Q5 FS8205A (low side), coordinated with Q4

| Ref | Part | LCSC | Function |
|---|---|---|---|
| U5 | DW01A, SOT-23-6 (PUOLOP) | C351410 (76 k in stock) | Protection IC. VCC = VBAT through R24, GND = cell −. |
| Q5 | FS8205A dual NMOS, SOT-23-6 (Tech Public) | C2830320 (147 k in stock) | Back-to-back switches in the cell − lead. |
| R24 | 100R 0805 | C17408 | VCC filter (the DW01A datasheet application circuit). |
| C16 | 100n 0603 | C14663 | VCC filter. |
| R25 | 1K 0805 | C17513 | CS pin (VM) to P− (GND). |

**Order along the cell path:**
- **Positive lead:** cell + → J2.2 → **Q4** (the existing P-MOSFET reverse-polarity stage, high side) → VBAT.
- **Negative lead:** cell − → J2.1 (**net /BAT_N**, previously GND) → **Q5** FET1 S1 → common drain → FET2 S2 → GND (P−).
- **Gate drive:** OD drives FET1 (G1) and OC drives FET2 (G2).
- **U5 sensing:** U5 senses between VBAT and BAT_N, so it sees the cell less Q4's drop.
- **Reverse polarity:** Q4 still blocks a reversed cell. Q5's body diodes are back-to-back and add no reverse path.
- **J2 change:** only the net name of J2.1 changes. Its footprint, position and pinout are as in v4.3.

**Series resistance and voltage drop** (FS8205A Rds(on) 19.5/25 mΩ typ/max at VGS 4.5 V, 25/31.5 mΩ at 2.5 V; gate drive = cell voltage):

| Cell | 2 × Rds(on) | + copper (~14 mΩ) | Drop at 1 A | Cell → VBAT at 1 A (incl. Q4) | OC trip (VEDI 130-170 mV) |
|---|---|---|---|---|---|
| 4.2 V | 41-52 mΩ | 55-66 mΩ | 55-66 mV | 78-89 mV | 2.5-4.2 A |
| 3.6 V | 44-56 mΩ | 58-70 mΩ | 58-70 mV | 85-97 mV | 2.3-3.9 A |
| 3.0 V | 47-60 mΩ | 62-74 mΩ | 62-74 mV | 92-104 mV | 2.2-3.6 A |

**Protection thresholds** (DW01A datasheet Rev B), against the single 18650 and the firmware:

| Protection | Threshold | Delay | How it relates to the board |
|---|---|---|---|
| Overcharge | 4.25-4.35 V (release 4.05-4.15 V) | 110 ms typ | The D32's TP4054 charger stops at 4.2 V. |
| Over-discharge | 2.40-2.60 V (release 2.80-3.00 V) | 55 ms typ | Only a backstop: both firmwares sleep at `BATTERY_CRITICAL_MV` = 3000. |
| Overcurrent | 130-170 mV across Q5 | 7 ms typ (20 max) | |
| Short circuit | 0.82-1.75 V across Q5 | 400 µs typ (600 max) | |

A 0 V cell can be charged once the charger voltage reaches 1.2 V.

**Loads and inrush:**
- **Sustained load:** the worst normal load (LED strip full white plus the amp at full volume) is about 1.9 A. The minimum OC trip at a 3.0 V cell is 2.2 A.
- **Inrush (TalkieClockie hard switch):** v4.3 was estimated at about 15 A for 0.1 ms. Across Q5 that is 0.62-0.78 V, below the 0.82 V minimum short threshold, and it lasts far less than the 400 µs short delay. TaleLight soft-starts anyway. Both are on the bench list.

**Firmware effects:**
- **No change needed:** the D32 measures VBAT against board GND.
- **Battery reading under load:** GND now sits Q5's drop above cell −. The reading is about 6 mV low per 100 mA of load, so about 60 mV low at a 1 A peak.

## 3. ESD protection: D3-D10 RCLAMP0521P-N (Semtech, C316043, DFN1006-2)

Each is a bidirectional TVS: 5 V working voltage, **0.4 pF**, 0.5 µA leakage, IEC 61000-4-2. Each sits next to its connector pin, with its own GND via.

| Ref | Net | Pin |
|---|---|---|
| D3 | /TOUCH_PAD (J12) | GPIO15, touch T3 |
| D4 | /SW (J10.3) | GPIO34 |
| D5 | /BTN (J9.3) | GPIO39 |
| D6 / D7 | /ENC_A / /ENC_B (J7.3 / J8.3) | GPIO18 / 19 |
| D8 / D9 | /I2C_SDA / /I2C_SCL (J11) | GPIO21 / 22 |
| D10 | /NEOPIXEL (J5.3, after R11) | WS2812 data |

**R26 510R 0603** (C23193, Basic) is placed in series between U1/J15.15 (GPIO15) and J12/D3.
- Espressif recommends 470 Ω-2 kΩ in series with a touch pad.
- The TVS clamps on the pad side, and R26 limits the residual current into the chip.

**Effect on capacitive touch:**
- D3 adds 0.4 pF to the roughly 10-20 pF of pad + wire + pin parasitic, a 2-4 % baseline shift.
- The touch delta shrinks by the same 2-4 %.
- R26's time constant with the pad, about 10 ns, is negligible against the touch sensor's charge/discharge cycle.
- Both firmwares' touch thresholds should still be re-checked on the first article (bench item B5).

## 4. JP1-JP4 → 0 Ω 0805 parts, and 18 test points

The v4.2/v4.3 bottom solder jumpers are removed. The same pull-up and pull-down circuits are now 0805 0 Ω positions.

| Ref | Function | Default (both products) | Where |
|---|---|---|---|
| JP1 | SW34 UP (R9 → VCC) | DNP | Bottom, `soundapp:R_0805_2012Metric_NoPaste`, hand-fit 0R or solder bridge |
| JP2 | SW34 DN (R15 → GND) | DNP | Top |
| **JP3** | **BTN39 UP (R10 → VCC)** | **Fitted by JLC: 0R C17477 (Basic)** | Top |
| JP4 | BTN39 DN (R16 → GND) | DNP | Top |

One BOM covers both products:
- **TaleLight knob boards:** need JP3, so the hand bridge (review must-do A0) goes away.
- **TalkieClockie:** a 10K pull-up on the unused, input-only GPIO39 is harmless, and the TTP223 drives GPIO34 push-pull, so it needs neither JP1 nor JP2.
- **Option:** to make JP2 or JP4 JLC-placed instead, remove their DNP flag.

**Why 0805 and why JP1 is on the bottom:** the review suggested 0603. 0805 fits the space under the D32 module next to R15/R16. JP1 stays on the bottom because no top position exists next to R9 without moving parts. It is DNP, so it has no paste and never triggers bottom-side assembly.

**Test points:** TP1-TP18 are bare 1.5 mm pads on the bottom, labelled on B.Silk. They are excluded from the BOM and CPL.

| TP | Net | TP | Net | TP | Net |
|---|---|---|---|---|---|
| TP1 | VBAT | TP7 | MUTE_N | TP13 / TP14 | OUTL+ / OUTL− |
| TP2 | BAT_N (cell −) | TP8 | XSMT | TP15 / TP16 | OUTR− / OUTR+ |
| TP3 | VBAT_SW | TP9-TP11 | LRCK / DIN / BCK | TP17 | VDD_AMP |
| TP4 | VCC (always-on 3V3) | TP12 | GPIO27 (POWER_CTRL) | TP18 | GND (at the amp) |
| TP5 | VCC_SW | TP6 | GND | | |

## 5. Amp gain 20.1 dB → 12.8 dB (R17/R18 10K → 47K, C13/C14 100n → 47n)

**Gain:** the PAM8403 gain is 2 × 142K / (18K internal + R). With R = 47K it is **4.37× (12.8 dB)**, down from 10.14× (20.1 dB). The difference is **7.32 dB**.

**Parts:**
- R17/R18: 47K, C17713 (Basic).
- C13: 47n 0805, C53134 (Basic).
- C14: 47n 0603, C1622 (Basic). C13 and C14 keep their v4.3 footprints.

**Input high-pass:** 52 Hz, against 57 Hz before. Keeping 100n would have given 24 Hz and a bigger turn-on pop.

**Headroom** (PCM5102A full scale 2.1 Vrms = 2.97 Vpk; PAM8403 BTL clips at about 0.89 × VDD, from 2.5 W at 1 % THD into 4 Ω at 5 V):

| VDD | BTL clip | Amp clips above (v4.3) | Amp clips above (v4.4) |
|---|---|---|---|
| 4.2 V | 3.75 Vpk | −18.1 dBFS | −10.8 dBFS |
| 3.6 V | 3.22 Vpk | −19.4 dBFS | −12.1 dBFS |
| 3.0 V | 2.68 Vpk | −21.0 dBFS | −13.7 dBFS |

**Firmware compensation:** required on v4.4 boards only. Multiply the 100 % digital gain ceiling by **10^(7.32/20) = 2.321**:

| Firmware | `AUDIO_MAX_GAIN` | v4.4 ceiling | Digital headroom left |
|---|---|---|---|
| TaleLight | 0.1066 (−19.4 dBFS) | 0.2475 (−12.1 dBFS) | 12 dB |
| TalkieClockie | 0.1333 (−17.5 dBFS) | 0.3094 (−10.2 dBFS) | 10 dB |

- **Loudness:** with compensation, the amp output at 100 % volume is identical to v4.3: 3.21 Vpk (TaleLight) and 4.02 Vpk (TalkieClockie). **Maximum loudness is therefore unchanged**, and there is no digital clipping.
- **Noise:** noise added after the DAC (the DAC's analog floor, the line run, the amp's input noise) is amplified 7.3 dB less.
- **Without the firmware change,** a v4.4 board is 7.3 dB quieter.
- **TalkieClockie at 100 %** already asks for 4.02 Vpk, which is above the amp's clip level at any cell voltage below about 4.5 V. This is the same on v4.3 and v4.4.

**Proposed mechanism:** the firmware cannot detect the board revision, so the setting is per device. Add an admin/device setting **"Amp gain: 20 dB (≤ v4.3) / 13 dB (v4.4)"**, default 20 dB, so existing boards don't change. When it is set to 13 dB, the firmware multiplies its gain ceiling (`AUDIO_MAX_GAIN` / `maxGainTask`) by 2.321. The firmware work is a separate task, not part of this change.

## 6. Cheap fixes from the review

| Item | Fix |
|---|---|
| DAC module vs C4 plan overlap (0.76 mm) | Documented, not moved: C4 would have to move, and the enclosure forbids that. The DAC module sits on its sockets; check the fit on the first article (B7). |
| Speaker polarity | "+" / "−" marks next to J3 (+ on pin 1) and J4 (**+ on pin 2**). |
| Silkscreen clarity | "TOUCH" and "GPIO15" moved clear of J12/D3/J20 and enlarged to 1.0 mm. The J12 reference and J13's "+/−" text are at 1.0 mm, so the 4 v4.3 `text_height` warnings are gone. "WS2812" and "I2C" moved clear of the new parts. The "REF**" texts on the mounting holes are hidden. |
| JP3 note for TaleLight knob boards | Obsolete: JP3 is fitted by JLC. The B.Silk legend reads "JP2/JP3/JP4 = 0R on top; JP3 fitted: BTN39 UP; JP2/JP4 open (DNP)", plus "JP1 SW34 UP 0R, DNP" next to JP1. |

## 7. Checks (KiCad 10.0)

**ERC: 18** (8 errors, 10 warnings). This is **identical** to v4.3: every item is the same as before, with none added and none removed.

**DRC** (`--schematic-parity`):
- **Totals:** 165 = 62 errors + 98 warnings + 5 parity warnings, with **0 unconnected**.
- **Against v4.3:** v4.3 had 169 + 5 parity. **No item is new.**
- **Gone:** 4 v4.3 items (the `text_height` warnings).
- **Remaining:** the 62 errors are all the v4.3 module-overlay items, classified in the review.

**Copper and zones:**
- The new B.Cu stubs to the test points and JP1 left small no-net copper islands. Each is covered by a B.Cu "no-pour pocket" rule area, as in v4.2, so there is no `isolated_copper`.
- B.Paste is empty: JP1 uses a no-paste footprint.

**BOM / CPL** (`production/`, Fabrication Toolkit CLI `-t -f -e`):
- **Size:** 37 lines and 78 placements. Every BOM ref is in the CPL and vice versa.
- **Consistency:** every line has an LCSC number. No LCSC number appears on two lines, and no line shares the same value + footprint with another.
- **Excluded:** DNP parts (U1, U2, J12, J13, JP1, JP2, JP4), the TPs and NT1 are not in the BOM or CPL.
- **Gerbers and drill files** are in the gitignored `production/*.zip`.

**CPL rotations** were checked against the EasyEDA/JLC footprints (`scripts/rotcheck.py`):

| Ref | CPL rotation | How | Worst pad offset |
|---|---|---|---|
| U5 | 270 | `FT Rotation Offset` 90 cancels the toolkit's SOT-23 +180 | 0.012 mm |
| Q5 | 180 | | 0.21 mm (pad pitch) |
| D3-D10 | as on the PCB | | 0.025 mm |

**STEP:** `soundapp-v4.4.step`, with board, tracks, pads, zones, silkscreen and soldermask. The J6 microSD model is missing, as before.

## 8. Cost (JLC, calculated 2026-12-04, not a live quote)

| Item | 5 boards | 10 boards |
|---|---:|---:|
| v4.3 estimate | $67.75 | $92.98 |
| SMT joints 122 → 162 | +0.32 | +0.64 |
| Extended-part fees 8 → 11 (C351410, C2830320, C316043) | +9.21 | +9.21 |
| Components (live JLC prices + attrition) | 20.16 → 23.29 | 35.10 → 40.43 |
| **Total** | **≈ $80.41** | **≈ $108.16** |
| **Per board** | **≈ $16.08** | **≈ $10.82** |

Shipping and VAT are not included.

## 9. First-article bench checklist (in addition to the v4.3 A1-A6 list; A0 is no longer needed)

1. **B1 cell protection:**
   - Measure TP2 (BAT_N) to TP6 (GND) at a 1 A load: expect 55-75 mV.
   - Short VBAT_SW through 0.1 Ω: the cell must disconnect within about 20 ms, and recover when the load is removed.
   - Use a bench supply on J2: it must cut at about 2.5 V and recover at about 2.9 V. Do not use the cell for this.
2. **B2 rail-on with no DW01A trip:**
   - TalkieClockie firmware (hard switch), at a full cell and at 3.3 V.
   - TaleLight firmware (soft start).
   - Also full white LEDs plus 100 % volume at 3.3 V: the protection must not trip.
3. **B3 GPIO27:** TP12 ≥ 3.2 V with the rail on. TP7 (MUTE_N) reaches about 3.0 V, and TP8 (XSMT) is high.
4. **B4 mute timing** on a scope (TP7/TP8/TP5): SHDN and XSMT release after the I2S clocks start (TP9-TP11) on TaleLight. No click on rail-on or rail-off for either product.
5. **B5 touch:** check the raw touch value and thresholds on J12 with the real electrode. Both firmwares must still detect touch and wake.
6. **B6 gain:**
   - At 100 % volume, OUTL+/− (TP13/TP14) should be about 7.3 dB below v4.3 until the firmware setting exists.
   - With the setting (×2.321), the level should match v4.3.
   - Hiss at idle should be lower.
7. **B7 mechanical:** DAC module vs C4 fit (0.76 mm plan overlap), and fit in both enclosures.
8. **B8 jumpers:** JP3 fitted, so GPIO39 is pulled up and the TaleLight knob wakes the device. JP1, JP2 and JP4 are open.
