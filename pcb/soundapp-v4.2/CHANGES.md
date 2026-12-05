# soundapp v4.2 (silk "AudioApp 0.44")

This is a copy of `soundapp/v4.1` (AudioApp 0.43, main `ab03a20`) plus the two changes below (reverse-polarity protection, then selectable GPIO34/GPIO39 pulls). v4.1 is unchanged, because it may already be uploaded to JLC; its history is in `../v4.1/CHANGES.md`.

The project files are renamed to `soundapp-v4.2.*`. The board's silkscreen version text now reads "AudioApp 0.44". The schematic and PCB have no title-block revision fields.

## Change: reverse-polarity protection for the Li-ion battery (Q4 + R14)

### Circuit

| Ref | Part | Pins / nets |
|---|---|---|
| **Q4** | DMP2035U-7, P-MOSFET, SOT-23, LCSC **C110499** | Drain (3) on **/BAT_IN**, which is J2 pin 2, battery +. Source (2) on **/VBAT**, the load side. Gate (1) on **Net-(Q4-G)**. |
| **R14** | 10K 0805, LCSC C17414 (the same BOM line as the other 10K resistors) | Pin 1 on Net-(Q4-G), pin 2 on GND. |

- **/VBAT loads:** /VBAT still feeds the D32's VBAT pin (U1 pad 32 / J14 pin 16), the source of the Q2 high-side switch (VBAT_SW) and the R2 pull-up. The D32's onboard charger also charges the cell through /VBAT.
- **Correct polarity:** Q4's body diode conducts from drain to source. The gate is held at GND, so Vgs = -V(/VBAT), between -3.0 and -4.2 V. The channel turns fully on and shorts out the body diode, so the drop is I x Rds(on) instead of a diode's roughly 0.3-0.7 V.
- **Reversed cell:** /BAT_IN sits at -Vcell. The source is at about 0 V and Vgs is about 0, so the FET is off. The body diode is reverse-biased, so it blocks too. Leakage is at most 1 µA (IDSS).
  - **Limitation:** with USB plugged in AND a reversed cell, the charger output can pull /VBAT up to Q4's threshold. Q4 then conducts in linear mode at the charger's trickle current (TP4054: about 10 % of 500 mA, roughly 50 mA). That is about 0.2 W in Q4, which it survives but should not run that way for long. Without Q4, the reversed cell would sit straight on the charger and regulator.
- **Charging:** a MOSFET channel conducts in both directions. While charging, the charger drives /VBAT (the source) to at least the cell voltage, so Vgs = -V(/VBAT) and the channel is on. Charge current flows source to drain through the channel, not through the body diode.
  - Q4 is enhanced by the charger's own output voltage, so this also works with a deeply discharged cell or one whose protection circuit has tripped.
  - **Termination and battery detection:** the cell sees 4.20 V minus I x Rds. At the C/10 termination current (about 50 mA) that is 1.5-2.3 mV, well inside the charger's ±1 % (±42 mV) regulation tolerance. With no cell fitted, J2 sees the charger output just as it did before, so nothing the charger senses changes.
- **No gate zener:** |Vgs| can be at most 4.2 V, and the DMP2035U is rated for Vgs(max) ±8 V. It also has an internal gate protection diode (3 kV ESD).

### Part choice

Checked against the JLC parts API and each manufacturer's datasheet on 2026-11-22. Rds(on) figures are from the datasheets, typ / max.

| Part | LCSC | Type | Stock | $ @1 | Vds | Rds @ -4.5 V | Rds @ -2.5 V |
|---|---|---|---|---|---|---|---|
| **DMP2035U-7 (Diodes Inc.)** | **C110499** | Extended | 216,174 | 0.134 | -20 V | 23 / 35 mΩ | **30 / 45 mΩ** |
| AO3415A (AOS) | C133233 | Extended | 231,339 | 0.098 | -20 V | — / 41 mΩ | 42 / 53 mΩ |
| MDD2301 (MDD) | C427391 | Preferred extended | 124,630 | 0.033 | -20 V | 33 / 45 mΩ | 46 / 60 mΩ |
| AO3401A (AOS, already used for Q2/Q3) | C15127 | Basic | 1,197,617 | 0.082 | -30 V | — / 60 mΩ | — / 85 mΩ |

- **Why DMP2035U:** it is the only high-stock SOT-23 P-FET that meets the ≤ 30-40 mΩ target at -2.5 V (30 mΩ typ), with Vds ≥ -20 V. It also has the same G-S-D SOT-23 pinout as Q2/Q3.
- **Other options:**
  - No Basic or Preferred part comes close. The Basic AO3401A would almost double the drop.
  - MDD2301 avoids the extended-part fee but drops about 50 % more voltage.
  - Lower-Rds SOT-23 parts have little stock: WST2339 had 1,327 and SI2323CDS (TECH PUBLIC) had 940. The SI2333 class is only -12 V.

### Voltage drop and Q4 dissipation

Worst-case Vgs is about -3.0 V at an empty cell, so the -2.5 V datasheet values (30 typ / 45 max mΩ) are used as a conservative bound.

**Load estimate:**

| Load | Current |
|---|---|
| LED strip: 13 x WS2812B (TaleLight `LED_COUNT` 13 since FW 3.7.58) at full white, 60 mA each | about 0.78 A (the totals below were worked out for 16 LEDs, 0.96 A, and are kept as a conservative bound) |
| Audio peak: PAM8403 into an 8 Ω speaker | about 0.5 A (about 1 A into 4 Ω) |
| ESP32 Wi-Fi TX peak, plus SD and DAC | about 0.35 A |
| **Total, max** | **about 1.8 A** |
| Typical: a tale playing, lamp at the default 40 %, Wi-Fi mostly idle | about 0.4 A |
| Charging | ≤ 0.5 A (D32 charger) |

| Current | Drop typ / max | Q4 power typ / max |
|---|---|---|
| 0.4 A (typical) | 12 / 18 mV | 5 / 7 mW |
| 0.5 A (charging) | 15 / 23 mV | 8 / 11 mW |
| 1.8 A (peak) | 54 / 81 mV | 97 / 146 mW |
| 2.3 A (peak with a 4 Ω speaker) | 69 / 104 mV | 160 / 240 mW |

- **Full cell:** at 4.2 V (Vgs -4.2 V, about 23 / 35 mΩ) the 1.8 A peak drops 41 / 63 mV.
- **Heat:** RθJA is 153.5 °C/W, so the 1.8 A peak (146 mW max) raises the junction about 22 °C. Peaks are short, so the average is far lower.

### PCB

- **Q4:** top side at (127.6, 58.5), rotated 180°, the same orientation as Q2. It sits in the gap between J2's bottom edge, the J14 header and Q2. J2 has not moved.
- **R14:** top side at (126.2, 62.6), rotated 180°. It sits under the D32 module footprint, next to J14 pin 16, like R11.
- **Routing:**
  - **BAT_IN:** J2 pin 2 runs on B.Cu as a 1.5 mm track (≈ 9.5 mm long) to two 0.8/0.4 mm vias beside Q4's drain, then 1.0 mm on F.Cu into the drain. The B.Cu GND pour is refilled around it.
  - **Source:** Q4's source joins the existing 1.0 mm /VBAT run that links Q2's source and the D32 VBAT pin (J14 pin 16). That run is unchanged.
  - **R2 pull-up:** the R2 branch of /VBAT, which used to start at J2 pin 2, now passes to the right of J2 pin 2 (1.0 mm). It rejoins /VBAT at the same node.
  - **Gate:** 0.25 mm track to R14. R14's GND end goes through a 0.6/0.3 mm via to the B.Cu GND pour.
  - **Rerouted:** the Net-(Q1-C) track (from Q2's gate) used to run diagonally (124,60.5) -> (128,64.5) through R14's spot. It now runs (124,60.5) -> (124,64) -> (124.5,64.5) -> (128,64.5).
- **Silkscreen:** "LiPo" moves 0.5 mm right to (130,58) so it clears Q4. Q4's reference sits next to it. R14's reference is vertical, to the left of R14.
- **Schematic:** Q4 sits between J2 pin 2 (new label BAT_IN) and the VBAT label. R14 goes from Q4's gate to GND. J13's value text moved left so it no longer crosses Q4's gate wire, which is purely cosmetic.

### Checks (kicad-cli 10.0.7)

- **ERC:** 34 violations (8 errors, 26 warnings). This is identical item for item to v4.1, so there are 0 new findings.
- **DRC (with schematic parity):** 206 violations, 0 unconnected, 5 parity issues, with the same 71 errors as before.
  - There are 0 new items compared with v4.1's 207.
  - The one item that went away is v4.1's silk_overlap between "AudioApp 0.43" and J16's reference. "AudioApp 0.44" no longer touches it.
- **Production files:** `production/` was regenerated with the Fabrication Toolkit CLI (auto translate, auto fill, exclude DNP).
  - The only BOM/CPL changes are the new Q4 line (C110499) and R14 joining the 10K line.
  - The BOM has 21 lines and 43 refs, and the CPL has exactly those 43 refs. Every line has an LCSC number. No LCSC number and no Value+Footprint pair repeats across lines.
  - **CPL rotations:** Q4 = 0, the same as Q2, since both have the same footprint, PCB orientation and SOT-23 G-S-D pinout. R14 = 180.
  - The EasyEDA footprint API returned 403 today, so Q4's pin 1 was not checked against JLC's own model. Please glance at Q4 in JLC's placement viewer: pin 1 (gate) should land on the pad next to R14 / the J14 header.
  - Gerbers and drill files are in the gitignored `production/soundapp-v4.2.zip`.
- **STEP:** `soundapp-v4.2.step` was re-exported with the same options as v4.1. The microSD model is missing, as it was before.

## Change: selectable pull-up / pull-down on GPIO34 (/SW) and GPIO39 (/BTN) (JP1-JP4, R15, R16)

GPIO34 and GPIO39 are input-only pins with no internal pull resistors. In v4.1 both had a fixed 10K pull-up: R9 on /SW (J10, the TTP223 / digital-input header) and R10 on /BTN (J9, the encoder push button). A TTP223 module is push-pull and active-HIGH by default. Against R9, its idle LOW output wasted 3.3 V / 10K = 0.33 mA all the time, including in deep sleep. Now each pin has its own pull-up and pull-down, and each one only connects when you bridge its solder jumper.

### Circuit

| Ref | Part | Connection |
|---|---|---|
| **R9** | 10K 0805, C17414 (unchanged part) | /SW -> **JP1** (`SW34 UP`) -> VCC |
| **R15** (new) | 10K 0805, C17414 | /SW -> **JP2** (`SW34 DN`) -> GND |
| **R10** | 10K 0805, C17414 (unchanged part) | /BTN -> **JP3** (`BTN39 UP`) -> VCC |
| **R16** (new) | 10K 0805, C17414 | /BTN -> **JP4** (`BTN39 DN`) -> GND |

- VCC is the always-on 3V3 (D32 3V pin), not VCC_SW, so a pull-up still works in deep sleep.
- All four resistors are assembled by JLC. R15 and R16 join the existing 10K BOM line.
- The jumpers are bare copper: no part, and nothing for JLC to place.
- **The factory default is all four jumpers open, so both pins FLOAT.** No trace needs cutting.
- To select a pull, put one blob of solder across the jumper. Use **one jumper per pin, never UP and DN together.** With both bridged, the two 10Ks form a divider and draw 0.165 mA.
- To undo a bridge, remove the blob with solder wick.

| What is on the pin | Bridge |
|---|---|
| Encoder push button on J9 (switches /BTN to GND) | **BTN39 UP** (required, see the firmware note) |
| TTP223 module on J10 (push-pull, active-HIGH, the module default) | **SW34 DN**, or nothing at all, because the module drives the pin both ways. DN keeps the pin defined when the module is unplugged. No current flows at idle. |
| TTP223 switched to active-LOW, or a microswitch / button to GND on J10 | **SW34 UP** (the v4.1 behaviour) |
| A switch to 3V3 on J10 | **SW34 DN** |

### Firmware note: what a floating pin does (checked in exmachina-talelight-nextgen `7bdadd8`)

- **GPIO39, the knob:** every deep sleep arms GPIO39 as an `ext1` wake, `ESP_EXT1_WAKEUP_ALL_LOW`, unconditionally (`goToSleep()` and `goToSleepLiveMode()`). While awake it is read as a plain `INPUT`.
  - The `rtc_gpio_pullup_en(39)` call does nothing, because GPIO39 has no internal pull.
  - **So on a board with a knob and an open BTN39 UP, the pin floats.** Expect random "Wake: knob" wakes, each costing a boot, audio setup and the home screen. Awake, expect phantom knob presses.
  - Nothing is damaged and boot is not blocked (39 is not a strapping pin). But battery life and UI suffer. **Bridge BTN39 UP on every knob build.**
- **GPIO34, the digital input:** it is only sampled, and only armed as an `ext0` wake, when the admin setting "Touch input" = Digital (`TIN_DIGITAL`). In capacitive-touch mode the firmware never reads it, so floating does no harm.
  - In Digital mode with nothing driving the pin, a floating input gives random taps and wakes. The 3.7.35 arm check skips the `ext0` wake only if it sees an active sample just before sleep.
  - With a TTP223 plugged in, the module drives the pin, so floating is a non-issue.
  - Match the admin "active HIGH/LOW" setting to the jumper you bridged: DN + active-HIGH for a stock TTP223, UP + active-LOW for a switch to GND.

### PCB

- **Jumpers:** all four are on the **bottom side** (B.Cu), in a 2 x 2 group under the J14 header, at x 164 / 170 and y 64.7 / 68.7. The top side near R9/R10/J9/J10 has no free space; the bottom there was bare GND pour.
  - Seen from the bottom, the rows are BTN39 (upper) and SW34 (lower), with UP on the left and DN on the right.
  - Silkscreen (B.Silkscreen, readable from the bottom): `BTN39 UP`, `BTN39 DN`, `SW34 UP` and `SW34 DN` sit next to their jumpers, with `bridge ONE per pin` underneath.
- **Jumper footprint:** a new project library `soundapp.pretty` (registered in `fp-lib-table`), `SolderJumper-2_P1.85mm_Open_RoundedPad1.5x2.0mm`.
  - Two 1.5 x 2.0 mm rounded pads with a **0.35 mm gap**, so the pad pitch is 1.85 mm.
  - A single solder-mask opening spans both pads and the gap, so one dab of solder bridges it.
  - JLC's minimum copper spacing is about 0.1 mm, so 0.35 mm is well clear.
  - The GND pads of the DN jumpers have thermal-relief spokes to the pour, so they still heat easily with a hand iron.
  - The footprint is excluded from the BOM and from the position files.
- **Resistors:**
  - R9 (166.94, 56.46) and R10 (167.04, 59.35) did not move. Their pin-1 ends still sit on /SW and /BTN.
  - Their old top-side VCC tracks to pad 2 are removed. Each pad 2 now runs through a 0.6/0.3 mm via to the A pad of JP1 / JP3.
  - The B pads of JP1 / JP3 get VCC on B.Cu straight from J14 pin 1 (VCC), with a 0.4 mm track.
  - R16 (161.6, 69.0) and R15 (161.6, 71.6) are new, on the top side, 0°, under the D32 module footprint in a free pocket below J14 pins 4/5, next to R13.
  - Each has two vias: pin 1 to /BTN or /SW on B.Cu, and pin 2 to JP4 / JP2.
  - On B.Cu, /BTN reaches J14 pin 4 and /SW reaches J10 pin 3. /SW deliberately does not go to J14 pin 5, because the U1 module footprint has a pad on that same spot on its own unconnected net. Joining it there would add a new DRC short.
- **No-pour pockets:** four small B.Cu rule areas (keep-out of zone fill only) cover the pockets that the new tracks fully enclose. Without them, the board's no-net B.Cu helper zone would fill those pockets with floating copper islands.
- **Schematic:**
  - JP1 / JP3 sit between R9 / R10 and their VCC symbols.
  - R15 + JP2 and R16 + JP4 are a new pull-down block below J14, connected through `SW` / `BTN` labels.
  - A text note explains the selection.
  - The jumper symbols are Jumper:SolderJumper_2_Open, with in_bom no and in_pos_files no.

### Checks (kicad-cli 10.0.7)

- **ERC:** 34 violations, identical item for item to the v4.2 baseline (0 new).
- **DRC (with schematic parity):** 206 violations, 0 unconnected, 5 parity issues. This is identical item for item to the v4.2 baseline (0 new, 0 gone).
- **Production files:** `production/` was regenerated with the Fabrication Toolkit CLI (`-t -f -e`).
  - The BOM is still 21 lines. The only change is that R15 and R16 join the 10K / C17414 line, which now has 11 parts. There are 45 refs, and the CPL has exactly the same 45 refs.
  - JP1-JP4 are in neither file. No LCSC number and no Value+Footprint pair repeats across lines.
  - CPL rotation for R15 / R16 is 0.
  - Gerbers and drill files are in the gitignored `production/soundapp-v4.2.zip`.
- **STEP:** `soundapp-v4.2.step` was re-exported with the same options.

- Board label "AudioApp 0.44" -> "AudioApp 4.2" (matches the soundapp/v4.2 revision). DRC count unchanged (206, pre-existing).
