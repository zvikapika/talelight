# soundapp v4.5 (silk "AudioApp 4.5")

> Public copy: v4.3 and v4.4 (the steps between v4.2 and v4.5) are not in this repo; [FIRMWARE_MIGRATION_4.2_to_4.5.md](FIRMWARE_MIGRATION_4.2_to_4.5.md) summarises them. Paths to `scripts/run.sh` and the v4.4 files refer to the design repo this board comes from; the scripts that produced v4.5 from v4.4 are not included here.

v4.5 is a copy of `soundapp/v4.4` (AudioApp 4.4, ordered from JLC, frozen) with three changes decided by Zvika on 2026-12-08. Before ordering, the same day, one change was amended: the pull-select jumpers are now one 3-pad solder jumper per pin, 3 mm further from the D32 pin row. A second amendment, still before ordering, makes the board **ship pre-configured**: BTN39 pulled up, the TTP223 powered from the always-on VCC, SW34 open, every default a cuttable copper neck (section 2a). A third amendment, BOM only, from review S1: **R10 10K → 2.2K**, so GPIO39 reads a clean HIGH in deep sleep (section 2b). v4.4 itself is unchanged.

**Firmware developers:** see [FIRMWARE_MIGRATION_4.2_to_4.5.md](FIRMWARE_MIGRATION_4.2_to_4.5.md), the cumulative guide from v4.2 (per-step diffs, what any product's firmware must do on v4.3 / v4.4 / v4.5: audio sequencing, amp gain, cell protection, GPIO15, jumpers, rail rules, board detection, charge state machine; a per-board settings table; per-product checklists) and TaleLight's charging / charged light spec. `FIRMWARE_MIGRATION_4.4_to_4.5.md` is now a pointer to it.

| Rev | Change |
|---|---|
| **4.5** | I2C pull-ups R8/R12 moved from VCC to **VCC_SW**; pull select = **one 3-pad bottom solder jumper per pin** (JP1 SW34, JP2 BTN39; centre = pin, UP side → 10K → VCC, DN side → 10K → GND), 3 mm further from the D32 pin row; new **USB-present sense on GPIO15** (R27 100K / R28 150K / C17 100n from the D32's USB 5V); native touch on GPIO15 retired (R26, D3, J12 removed); label AudioApp 4.5. **Ships pre-configured** (amendment 2): BTN39 pulled up (JP2 factory-bridged centre + UP), TTP223 powered from always-on VCC (new 3-pad **JP5 TOUCH PWR** on J10 pin 2, factory-bridged centre + VCC); SW34 open. Each default is a 0.25 mm copper neck: cut to change |
| **4.5** (amendment 3, BOM only) | **R10 2.2k** (was 10K; LCSC C17414 → **C17520**, same 0805 footprint): clean HIGH on GPIO39 in sleep: about 2.7+ V vs the knob module's 10k to VCC_SW; costs ~0.27 mA in sleep. Gerbers and CPL unchanged (section 2b) |

- **Project files:** renamed to `soundapp-v4.5.*`. The title blocks read "soundapp (AudioApp 4.5)", rev 4.5, 2026-12-08.
- **Scripted:** `scripts/run.sh` regenerates the schematic and the PCB from the frozen v4.4 files (`sch_edit.py`, `pcb_edit.py`, then the jumper amendment `sch_jp3.py`, `pcb_jp3.py`, then the pre-configured defaults `sch_preconf.py`, `pcb_preconf.py`, then R10 2.2K `r10_2k2.py`), then runs ERC/DRC against v4.4. Nothing was edited by hand in the KiCad GUI.
- **Mechanical:** the outline and every connector, part and hole are where they were in v4.4, except the parts listed below and the bottom jumpers (`scripts/cmpboards.py`). The only hole that goes away is J12's 1.0 mm touch-pin hole at (121.0, 90.5). J12 was DNP, so the TaleLight and TalkieClockie enclosures are not affected.
- **Assembly:** all new parts are top-side SMD and Basic JLC parts. They sit under the D32 module (8.5 mm gap). B.Paste stays empty, so there is still no bottom-side assembly.

## 1. I2C pull-ups R8 (SCL) / R12 (SDA) → VCC_SW

On every revision up to v4.4, R8/R12 (4.7K) went to the always-on VCC (the D32's 3V3). With the rail off, they back-powered the OLED or any other I2C module through SDA/SCL. On the bench, VCC_SW sat at about 1.05 V even with FW 3.7.61's pin parking.

**Schematic:** the power symbols on R8.2 and R12.2 are now VCC_SW. The values stay 4.7K (C17673), so the I2C bus stays general purpose with on-board pull-ups.

**PCB:** in v4.4, the VCC branch that fed R8.2 and R12.2 ran from J14.1 through (166.5, 60.5), (155.4, 67.0) and R8 to R12. It fed nothing else.
- **Removed:** the J14.1 → R8 part of that branch (9 segments).
- **Re-netted:** the R8 → R12 part (5 segments) is now VCC_SW.
- **New feed:** a 1.4 mm track from R12.2 to the existing VCC_SW via at (157.40, 89.90).

**Not changed:** the knob pull-up R10 on /BTN (GPIO39) stays on VCC (JP2 BTN39 centre + UP, factory-bridged since amendment 2), because the knob needs it to wake the device from deep sleep. J22 (always-on 3V3 header) also stays on VCC. Up to v4.4 the TTP223 took its always-on supply from J22 by hand wiring; since amendment 2 it gets it on J10 pin 2 through JP5 (section 2a).

**Firmware:** with the rail on, nothing changes. With the rail off, SDA/SCL now sit at about 0 V through the unpowered module instead of being pulled to 3.3 V. Bus scans and OLED access must therefore run with the rail on, which both firmwares already do.

## 2. Pull select: one 3-pad solder jumper per pin (bottom)

> Amendment 2 (section 2a) changes JP2's default to **bridged UP** (factory-bridged footprint with a cuttable neck) and adds JP5 TOUCH PWR. JP1 stays open. The rest of this section is the 3-pad layout as first amended.

The first v4.5 merge brought back the four v4.3 2-pad jumpers (JP1 SW34 UP, JP2 SW34 DN, JP3 BTN39 UP, JP4 BTN39 DN). Before ordering, Zvika amended this (2026-12-08): **one 3-pad jumper per pin**, moved away from the D32 pin row. v4.4's 0805 0R positions stay removed.

**Circuit:** the centre pad is the pin. One side pad goes through a 10K to VCC, the other through a 10K to GND.
- **Bridging:** centre + UP gives a pull-up, centre + DN a pull-down, and no bridge leaves the pin floating. Never bridge all three pads.
- **Pull-up rail:** the pull-ups stay on **VCC** (always-on 3V3), not VCC_SW, so the knob button can wake the device from deep sleep.
- **Resistors:** R9/R15 (SW34) and R10/R16 (BTN39), all 10K (R10 is 2.2K since amendment 3, section 2b), keep their symbols and board positions. Each resistor now sits between the jumper and the rail, so its rail end changed net.

| Ref | Pin | Pad 2 (centre) | Pad 1 (UP; on the left in the bottom view, right in the top view) | Pad 3 (DN) | Default |
|---|---|---|---|---|---|
| JP1 | SW34 (GPIO34) | /SW | Net-(JP1-A) → R9 → VCC | Net-(JP1-B) → R15 → GND | open |
| JP2 | BTN39 (GPIO39) | /BTN | Net-(JP2-A) → R10 → VCC (knob wake) | Net-(JP2-B) → R16 → GND | **bridged UP as built** (amendment 2, section 2a; cut to change) |

**Footprint:** KiCad stock `Jumper:SolderJumper-3_P1.3mm_Open_RoundedPad1.0x1.5mm`, on the **bottom as before** (nothing clashed there).
- **Open:** three separate 1.0 × 1.5 mm pads with 0.3 mm gaps and no copper bridge. All three pads share one mask opening, as in the stock footprint, so a solder blob can bridge one gap.
- **Schematic symbol:** `Jumper:SolderJumper_3_Open` (`in_bom no`, `in_pos_files no`).
- **BOM/CPL:** the footprint has `exclude_from_bom` + `exclude_from_pos_files`, so the jumpers are in neither the BOM nor the CPL.
- **Old footprint:** the custom `soundapp:SolderJumper-2_P1.85mm…` footprint stays in `soundapp.pretty` but is no longer used.

**Position:** both rows moved 3 mm down, away from the D32 (J14) row at y 62.09.

| | v4.5 as first merged | v4.5 amended |
|---|---|---|
| BTN39 row | JP3/JP4 at (170.0 / 164.0, 64.7) | JP2 at (167.0, **67.7**) |
| SW34 row | JP1/JP2 at (170.0 / 164.0, 68.7) | JP1 at (167.0, **71.7**) |
| Nearest jumper pad to the D32 row (pad to pad, copper outlines) | **0.62 mm** (JP4 pad 2 to U1.19 / J14.3) | **3.87 mm** (JP2 pad 1 to U1.17 / J14.1) |

- **Clearance target:** ≥ 1.5 mm pad to pad. It is met with 2.4 mm to spare.
  - On the bottom, the D32 row is the J14 socket pins (1.7 mm pads) plus the U1 overlay pads (1.2 × 2.0 oval, reaching 1.0 mm below the row). The header solder fillets sit on these pads.
  - The nearest jumper pad edge is at y 66.95. The row's lowest pad edge is at y 63.09.
- **Other neighbours:**
  - The nearest other bottom pad is again the D32 row.
  - The nearest mounting hole, (177.5, 54.0), is 16.2 mm from JP2 pad 1. That puts the TaleLight PCB-plate bosses (Ø9 around the three holes) about 11.7 mm away.
  - The cad-and-assembly docs list no other bottom keep-outs for the PCB plate.
  - B.Paste stays empty.
- **Silk (B.Silk, 1.0 mm):**
  - "DN" sits next to pad 3 and "UP" next to pad 1.
  - The pin name ("BTN39", "SW34") sits further out, past "DN". It ends at x 158.9, so the /SW via at (159.3, 71.9) falls in the gap and is not under text.
  - "bridge ONE side" sits below JP1.
  - The footprint's own silk outline and pin-1 mark are at the UP pad. The references are hidden, as on v4.3.

**Routing** (`scripts/pcb_jp3.py`; all jumper copper is on B.Cu):
- **UP:** the kept v4.3 runs from R9.2 (x 172.2) and R10.2 (x 170.93) are extended down to pad 1 of JP1 and JP2.
- **DN:** the kept R15.2 / R16.2 vias, at (163.6, 70.6) and (162.6, 66.7), run to pad 3.
- **/BTN centre:** a branch leaves the J14.4 B.Cu run (split at y 64.6), runs along y 65.2 and enters the JP2 centre pad from above.
- **/SW centre:** from the /SW via (159.3, 71.9), along y 73.4, into the JP1 centre pad from below.
- **Rail ends:**
  - R9.1 + R10.1 go to VCC through one new via at (168.09, 58.0), on the B.Cu VCC run from J14.1 to J22.
  - R15.1 + R16.1 go to GND through one new via at (161.35, 70.3).
- **Removed:**
  - The old signal feeds to those pads: /SW J10.3 → R9.1, /SW via → R15.1, /BTN J9.3 → R10.1, /BTN via → R16.1.
  - The v4.3 jumper stubs (VCC at x 169.07, GND at x 164.93) and the four 2-pad footprints.
- **D5:** D5.2 (TVS on /BTN) used to reach the /BTN via through R16.1. It now has its own 0.25 mm link to that via.
- **GND stitch:** the new feeds wall in the B.Cu pour between the two jumper rows.
  - Fix: a GND via at (170.9, 68.9) with an F.Cu link to the J6 shield pad (173.04, 67.22), which has its own GND via. This ties that pour to GND.
  - Without it, DRC reported the R15/R16 GND via as unconnected.
- **Zones:** two new no-net pockets, between the /BTN branch and the J14 row, got rule areas named "no-pour pocket (v4.5 3-pad jumpers)". The v4.2/v4.4 pockets stay.

**The bridges** (as amended in section 2a):
- Knob (BTN39): bridged centre + UP as built. Nothing to do.
- TTP223 (push-pull, active high) on SW34: open as built. Nothing to do. DN only on a board that leaves J10 empty.
- Microswitch to GND on J10: bridge SW34 centre + UP.

## 2a. Amendment 2: ships pre-configured

Zvika's goal (2026-12-08): no special soldering at assembly for TalkieClockie, TaleLight and the future StoryBox. The board ships pre-configured, and every default can be cut and re-soldered.

| Jumper | Pin / net | Default as built | Pads | To change |
|---|---|---|---|---|
| JP2 BTN39 | GPIO39 `/BTN` (J9 knob) | **centre + UP bridged**: R10 → VCC (2.2K since amendment 3, section 2b), knob pull-up and deep-sleep wake | 1 UP (Net-(JP2-A) → R10 → VCC), 2 centre /BTN, 3 DN (Net-(JP2-B) → R16 → GND) | cut the neck between centre and UP; solder centre + DN for a pull-down |
| JP1 SW34 | GPIO34 `/SW` (J10 TTP223) | **open** (unchanged) | as section 2 | solder a side if needed |
| **JP5 TOUCH PWR** (new) | J10 pin 2 = **`/TOUCH_PWR`** (the TTP223 supply) | **centre + VCC bridged**: the TTP223 runs from the always-on 3V3 | 1 VCC, 2 centre /TOUCH_PWR, 3 VCC_SW | cut the neck between centre and VCC, solder centre + VCC_SW: the TTP223 then runs from the switched rail (off in sleep) |

**Why these defaults:**
- **BTN39 pulled up:** the knob button is active LOW. A pull-up on the always-on VCC keeps GPIO39 HIGH with the rail off, so the knob can wake the device. v4.4 shipped the same way (JP3 0R fitted by JLC).
- **SW34 open:** the TTP223 output is push-pull and idles LOW. A 10K pull-up would draw about 0.33 mA all the time, deep sleep included. A pull-down is not needed while the module is fitted and powered.
- **TTP223 on VCC:** the module draws a few µA, stays powered in deep sleep, and can wake the device (ext0 on GPIO34 HIGH). On J10.2 = VCC_SW it was dead in sleep.

**Name:** the new jumper is **JP5**, not JP3. JP3/JP4 were v4.4's 0R pull jumpers (JP3 = BTN39 UP), so the name stays unambiguous across revisions.

**Schematic:**
- JP2 and JP5 use `Jumper:SolderJumper_3_Bridged12` ("3-pole Solder Jumper, pins 1+2 closed/bridged"), `in_bom no`, `in_pos_files no`. JP1 keeps `SolderJumper_3_Open`.
- J10 pin 2 is now the local net **`TOUCH_PWR`** (was the VCC_SW power symbol #PWR011). #PWR011 moved to JP5 pin 3; a new VCC symbol #PWR034 sits on JP5 pin 1.
- New note next to JP5. The pull-select note and the J22 note are updated (J22 is now a spare always-on 3V3).

**Footprint:** `soundapp:SolderJumper-3_P1.3mm_Bridged12_Neck0.25mm_RoundedPad1.0x1.5mm` (project library `soundapp.pretty`) for JP2 and JP5.
- It is KiCad's stock `SolderJumper-3_P1.3mm_Bridged12_RoundedPad1.0x1.5mm` with the copper strip narrowed from 0.6 mm to a **0.25 mm neck**. The neck crosses the 0.25 mm gap between pad 1 and pad 2 and overlaps both pads.
- The footprint has `(net_tie_pad_groups "1,2")`, so DRC accepts the two nets joined by the neck. ERC sees two separate nets (the symbol pins are passive), so the schematic has no shorted-net error either.
- Pads 1.0 × 1.5 mm, as JP1. The 1.5 × 1.5 mm mask opening over the centre pad plus the pads' own openings leave both gaps, and the neck, bare copper: it is visible and can be cut with a knife. JLC's 2-layer minimum is 0.127 mm track / 0.127 mm space, so the 0.25 mm neck is well inside.
- `exclude_from_bom` + `exclude_from_pos_files` and `allow_soldermask_bridges`, as the stock footprint. Neither jumper is in the BOM or CPL.

**JP5 position:** bottom, vertical, at **(165.6, 56.27)**, between the J9 column (x 163.0) and the B.Cu VCC trunk (x 168.09) from J14.1 to J22. Pad 3 (VCC_SW) is on top at y 54.97, the centre at 56.27, pad 1 (VCC) below at 57.57.

| Clearance (copper edge to edge) | |
|---|---|
| JP5 → nearest D32 row pad (U1.18 overlay / J14.2) | **3.03 mm / 3.17 mm** (rule ≥ 1.5 mm) |
| JP5 → J9.2, J9.3 | 1.00 mm |
| JP5 → J22.1 | 1.15 mm |
| JP5 → Net-(JP1-A) via | 3.35 mm (via moved from (168.95, 56.46) to (170.0, 57.65) for the labels, see Silk) |
| JP2 → D32 row (unchanged position) | 3.87 mm |
| new `/TOUCH_PWR` track → J9.2 / J9.3 | 0.30 mm (netclass 0.25 mm) |

**Routing** (`scripts/pcb_preconf.py`, all on B.Cu):
- The F.Cu VCC_SW stub J9.2 → J10.2 (2 segments, 0.5 mm) is removed. J10.2 becomes `/TOUCH_PWR`.
- JP5 pad 3 → J9.2: VCC_SW, 0.3 mm, straight left along y 54.97.
- JP5 centre → J10.2: `/TOUCH_PWR`, 0.25 mm, along y 56.27 between J9.2 and J9.3, then 45° up into J10.2.
- JP5 pad 1 → the J14.1 → J22 VCC trunk at (168.09, 58.0): 0.3 mm. (The R9.1/R10.1 VCC via that sat there was moved to (169.25, 58.52), see Silk.)
- JP2: only the footprint is swapped; its pads are at the same positions (checked in the script), so the section 2 routing is kept.

**Silk (B.Silk):** one label per JP5 pad, level with that pad, over the VCC trunk: "VCC_SW" (pad 3, top), "TOUCH34_PWR" (pad 2, centre = J10 pin 2) and "VCC" (pad 1, bottom). Read from the bottom they sit left of the jumper and are right-aligned: the ink edge facing the jumper lines up, for all three, with the jumper-side edge of the B.Cu VCC trunk (board x 167.84 = 168.09 - 0.25), so the text overlaps the mask-covered trunk. They are 0.8 mm high with a 0.15 mm stroke, narrowed to 0.6 mm wide (at full width "TOUCH34_PWR" crowded the M3 hole at (177.5, 54.0)). To keep the ink >= 0.15 mm off every via, two vias were nudged and their stubs re-drawn: Net-(JP1-A) (168.95, 56.46) → (170.0, 57.65), and the R9.1/R10.1 VCC via (168.09, 58.0) → (169.25, 58.52) with a B.Cu stub back onto the trunk. Nearest via to label ink: 0.21 mm (the VCC via below "VCC"). "UP bridged: cut to change" above JP2. The footprint outline and pin-1 mark are the stock ones. (Silk change 2026-12-08: the former "SW" / "VCC" labels and the "TOUCH PWR: VCC (default) / SW" line below JP5 were replaced. Close-up: `docs/soundapp-v4.5-jp5-labels-bottom.png`.)

**Zones:** the new tracks close two B.Cu pockets (between the `/TOUCH_PWR` track, the /SW run at x 159.39, the D32 row and the VCC trunk; and the strip between JP5 and the trunk). Both got rule areas "no-pour pocket (v4.5 TOUCH PWR jumper)". They hold no GND copper anyway: the GND pour there was an island.

**Per product (no soldering at assembly):**

| Product | JP2 BTN39 | JP1 SW34 | JP5 TOUCH PWR |
|---|---|---|---|
| TaleLight (knob + TTP223) | as built (UP) | as built (open) | as built (VCC) |
| TalkieClockie (TTP223, no knob) | as built: GPIO39 just idles HIGH through R10 (2.2K), no current | as built | as built |
| StoryBox (future, TTP223 assumed) | as built, or cut if GPIO39 is used for something that must not be pulled up | as built | as built |
| A board with J10 left empty | | optional DN, so GPIO34 does not float | |
| A TTP223 that must be off in sleep | | | cut VCC, bridge VCC_SW |

## 2b. Amendment 3: R10 10K → 2.2K (BOM only;, review S1)

Decided by Zvika 2026-12-08 from review S1 (`REVIEW_v4.5.md`), before ordering.

**Problem:** with the rail off, GPIO39 (`/BTN`, knob button) sits between R10 (to the always-on VCC through the factory-bridged JP2 UP) and the TaleLight knob/screen module's own pull-up (~10K) to VCC_SW, which is ~0-0.3 V in sleep now that the I2C back-feed is gone. With R10 = 10K that is ~1.6-1.8 V, in the ESP32's undefined band (VIH = 0.75 × 3.3 = 2.475 V): `armKnobWake()` refuses to arm, or a marginal HIGH gives spurious wakes.

**Fix:** R10 = **2.2K**: /BTN ≈ V_SW + (3.3 − V_SW) · R_mod / (2.2K + R_mod).

| R_mod (module pull-up to VCC_SW) | /BTN in deep sleep (V_SW 0-0.3 V) | vs VIH 2.475 V | Current in sleep |
|---|---|---|---|
| 10K (TaleLight module, as assumed in S1) | **2.70-2.76 V** | HIGH, ~0.23-0.28 V margin | **~0.25-0.27 mA** (3.3 V / 12.2K) |
| ≥ 30K | ≥ 3.07 V | HIGH | ≤ 0.10 mA |
| none (TalkieClockie, no knob) | 3.3 V | HIGH | 0 |
| 4.7K | ~2.25 V | still undefined (HIGH needs R_mod ≥ ~6.6K) | ~0.48 mA |

- **Cost:** the ~0.27 mA flows from VCC into VCC_SW through the module only while the rail is off and a module with its own pull-up is fitted; it also lifts VCC_SW slightly (judge B1 on a board without the knob module, as before).
- **Pressed:** the button pulls /BTN to GND through 2.2K: 1.5 mA while held (was 0.33 mA). Awake with the rail on, both pull-ups go to 3.3 V: no idle current.
- **Not changed:** R16 (BTN39 DN) and R9/R15 (SW34) stay 10K. JP2 stays factory-bridged UP.
- **Part:** 2.2K 1 % 0805 thick film, LCSC **C17520** (UNI-ROYAL 0805W8F2201T5E), **JLC Basic**, stock 2,543,771 on 2026-12-09 (JLC parts API). New BOM line `R10,0805,1,2.2K,C17520`; the 10K line (C17414) drops from 11 to 10 parts.
- **Files:** only R10's `Value` and `LCSC Part #` change, in the schematic symbol and the PCB footprint (`scripts/r10_2k2.py`, also the last stage of `run.sh`). The footprint value text is on F.Fab, so no copper, mask, paste, silk or drill layer changes.

## 3. USB-present / charging sense on GPIO15

| Ref | Value | Footprint | LCSC (JLC Basic) | Stock 2026-12-08 |
|---|---|---|---|---|
| R27 | 100K 1 % (/5V → GPIO15) | 0805 | C149504 (same line as R19/R23) | 3,029,704 |
| R28 | 150K 1 % (GPIO15 → GND) | 0805 | **C17470** (new line) | 433,227 |
| C17 | 100nF X7R (GPIO15 → GND) | 0603 | C14663 (same line as C1/C9-C11/C16) | 33,129,193 |

**Source net:** /5V is the D32's USB pin. On our board it is J14.15 = U1 pin 31 "VUSB", and the J1 5V JST is on the same net. In the LOLIN D32 V1.0.0 schematic (wemos.cc `sch_d32_v1.0.0.pdf`), header JP1 pin 15 is **VBUS**:
- VBUS comes straight from the micro-USB connector P2.1, and it also feeds the TP4054 charger (U5 VCC).
- VBUS reaches the ME6211 input VIN only through D2, a B5819.
- Pin 16 is VBAT, a separate net (J14.16 = /VBAT).

So the sense reads "5 V present at the D32's VBUS", which is exactly when the TP4054 can charge.

**Levels** (1 % parts; ESP32 VIH = 0.75 × 3.3 = 2.48 V, VIL = 0.83 V, absolute max 3.6 V):

| VBUS | GPIO15 |
|---|---|
| 5.00 V | 3.00 V |
| 5.25 V (USB max) | 3.15 V typ, 3.18 V worst case |
| 4.75 V (USB min) | 2.85 V |
| 4.13 V | 2.48 V = VIH (logic-high margin down to here) |
| none | 0 V |

- **Without USB:** the D32's own R5 100K pulls VBUS to GND, so with USB absent the pin sits at 0 V. Leakage back through the B5819 (reverse-biased by VIN ≈ VBAT) only matters above about 19 µA, which would lift GPIO15 to VIL. Bench check B3 below.
- **Load:** 20 µA from USB while plugged in. There is no load on the cell.
- **Filter:** C17 with the 60K Thevenin source gives τ = 6 ms. It filters plug bounce and RF pickup, and it keeps the pin at a defined level when the USB cable is unplugged.
- **Firmware:** read GPIO15 as a digital input with **no pull**. The internal pull-up (~45K) would lift a "no USB" pin to about 2.2 V. GPIO15 is RTC_GPIO13, so it can serve as an ext0/ext1 wake source on a rising edge.

**Strapping (MTDO):**
- **What GPIO15 sets at reset:** only (a) whether the ROM prints its boot log on U0TXD, and (b) the SDIO-slave timing, which matters only in SDIO boot mode, never used here. Flash voltage is set by GPIO12 (MTDI), and the boot mode by GPIO0/GPIO2.
- **At reset:**
  - With USB plugged in, GPIO15 is high, the default, and the boot log prints as before.
  - On battery only, the internal pull-up against 150K ‖ (100K + R5 100K) gives about 2.2 V, so the ROM log may or may not print. This is cosmetic.
- **The D32 itself:** GPIO15 goes only to header pin 15 (JP2.15 on the D32 schematic).

**Native touch retired:** the v4.4 touch path is removed: R26 510R, D3 RCLAMP0521P on /TOUCH_PAD, the J12 touch pin and their copper. The /TOUCH_PAD net is gone, and the "TOUCH"/"GPIO15" silk next to J12 is removed.
- **GPIO15 copper:** GPIO15 runs from J15.15/U1.2 along a bus at y 83.2 to the bottom pads of C17, R28 and R27. C17.2 and R28.2 share one GND via.
- **/5V copper:** /5V leaves J14.15 on B.Cu and runs diagonally parallel to the VBAT track (2.79 mm centre to centre on the diagonal; 2.54 mm only at the J14.15/J14.16 pins, which is the header pitch) to a via next to R27.1.
- **Touch on both products:** touch is now the TTP223 module on J10 (GPIO34, `/SW`). The schematic note reads "GPIO15 = USB sense (native touch no longer available)".

**Existing boards:** on v3 to v4.4 boards, GPIO15 is still native touch. Charge sense must stay off there (the firmware makes it a setting, default off).

## 4. Checks (KiCad 10.0)

**ERC: 18** (8 errors, 10 warnings), the same as v4.4 and as v4.5 before the jumper amendment (multiset diff: nothing added, nothing gone). After amendment 2 (pre-configured jumpers): still 18, identical multiset to the previous result.
- One `same_local_global_label` warning (the "VCC_SW" label vs a VCC_SW power symbol) now names #PWR014 instead of #PWR010, because R12's power symbol became VCC_SW. It is the same item.
- No new items.

**DRC** (`--schematic-parity`):
- **Totals:** 164 = 62 errors + 97 warnings + 5 parity warnings, with **0 unconnected**.
- **Against v4.4:** v4.4 had 165. **No item is new.**
- **Jumper amendment:** against v4.5 as first merged (164), the multiset is identical: nothing added, nothing gone, still 0 unconnected.
- **Amendment 2:** against the previous result (164), the multiset is identical again: no `shorting_items` from the necks (net-tie footprint), no new silk or clearance items, 0 unconnected, parity still 5 (the same 5).
- **Gone:** one v4.4 item, the `silk_overlap` of J12's reference with U2's silk.
- **Remaining:** the 62 errors are the v4.3/v4.4 module-overlay items (D32/DAC module pads over the J14/J15/J20/J21 sockets), classified in the v4.3 review.

**Copper and zones:**
- First merge: the zone refill left no no-net islands. The v4.4 pocket under the old JP1 position was removed.
- Jumper amendment: two no-net pockets got rule areas, and the pour between the jumper rows got a GND stitch (section 2).

**Net-by-net diff v4.4 → v4.5** (`scripts/netdiff.py`, run on the schematic netlist and on the PCB pads; both give the same result):

| Net | v4.5 change |
|---|---|
| VCC | − R8.2, − R12.2; jumpers: − JP1.2, − JP3.2 (2-pad jumpers), + R9.1, + R10.1 (pull-up rail ends) |
| VCC_SW | + R8.2, + R12.2 |
| /5V | + R27.1 |
| /GPIO15 | − R26.1; + R27.2, R28.1, C17.1 |
| GND | − D3.1; + R28.2, C17.2; jumpers: − JP2.1, − JP4.1 (2-pad jumpers), + R15.1, + R16.1 (pull-down rail ends) |
| /TOUCH_PAD | removed (was D3.2, J12.1, R26.2) |
| /SW | − R9.1, − R15.1; + JP1.2 (jumper centre) |
| /BTN | − R10.1, − R16.1; + JP2.2 (jumper centre) |
| Net-(JP1-A) | unchanged: JP1.1 – R9.2 (now SW34 UP of the 3-pad JP1) |
| Net-(JP1-B) | new: JP1.3 – R15.2 (SW34 DN) |
| Net-(JP2-A) | new: JP2.1 – R10.2 (BTN39 UP) |
| Net-(JP2-B) | was JP2.2 – R15.2; now JP2.3 – R16.2 (BTN39 DN) |
| Net-(JP3-A), Net-(JP4-B) | removed (JP3.1 – R10.2, JP4.2 – R16.2) |

The "jumpers" parts and the /SW, /BTN and JP rows come from the 3-pad jumper amendment. The first v4.5 merge had kept the v4.4 jumper nets. The schematic netlist and the PCB pads give the same diff. The other 57 nets are unchanged.

Amendment 2 on top of that (against the previous result; schematic netlist and PCB pads agree, 65 other nets unchanged):

| Net | Amendment 2 |
|---|---|
| /TOUCH_PWR | new: J10.2, JP5.2 (JP5 centre) |
| VCC | + JP5.1 |
| VCC_SW | − J10.2; + JP5.3 |

**BOM / CPL** (`production/`, Fabrication Toolkit CLI `-t -f -e -nI -nB`; `scripts/bomcheck.py`):
- **Size:** 36 lines and 78 placements. Every BOM ref is in the CPL and vice versa.
- **Consistency:** every line has an LCSC number. No LCSC number appears on two lines.
- **Diff against v4.4:**
  - Added: C17 (100nf line), R27 (100K line), R28 (new line C17470).
  - Removed: D3, JP3 (0R line C17477 gone), R26 (510R line C23193 gone).
- **Extended-part lines:** unchanged.
- **Jumper amendment:** `bom.csv` and `positions.csv` are byte-identical to the first v4.5 merge. The 3-pad jumpers are in neither. `designators.csv` drops JP3/JP4. `netlist.ipc` was regenerated.
- **Amendment 2:** `bom.csv` and `positions.csv` are byte-identical again (36 lines, 78 placements). `designators.csv` adds JP5. `netlist.ipc` differs only in J10.2 (VCC_SW → /TOUCH_PWR) and the three JP5 pads.
- **Amendment 3 (R10 2.2K):** `bom.csv` now has **37 lines** (78 placements): new line R10 2.2K C17520, and the 10K C17414 line has 10 parts. `positions.csv`, `designators.csv` and `netlist.ipc` are byte-identical to 54d26d7.

**CPL rotations:**
- All 75 unchanged placements are byte-identical to v4.4.
- C17 (rot 90), R28 (rot 90) and R27 (rot 270) are unpolarised 2-pad 0603/0805 parts. JLC's footprints for them are horizontal at 0°, like KiCad's, so 90/270 is correct. This matches R23/C16 on v4.4.

**Gerbers:** `production/soundapp_AudioApp_4.5_4.5.zip` (gitignored, as before). B.Paste has no flashes. Amendment 3: all 13 gerber/drill files are identical to 54d26d7 except their creation-date header lines.

**JLC order bundle (amendment 3, final):** `jlc/` holds the three files to upload: `soundapp-v4.5_gerbers.zip`, `soundapp-v4.5_bom.csv`, `soundapp-v4.5_cpl.csv` (copies of the Fabrication Toolkit output; the zip is committed here on purpose, so the ordered file is pinned; `jlc/README.md` has the checksums). Do not upload `netlist.ipc` (review: the module-overlay pads read as shorts).

**Checks after amendment 3:** ERC 18 and DRC 164 (62 errors / 97 warnings / 5 parity, 0 unconnected): multisets identical to 54d26d7. The netlist diff against 54d26d7 is R10's value and LCSC only (68 nets unchanged). A full `run.sh` rebuild gives the same parts and nets.

**Schematic PDF and renders:** `docs/soundapp-v4.5-schematic.pdf`, `docs/soundapp-v4.5-top.png`, `docs/soundapp-v4.5-bottom.png`. There are also close-ups of the jumper area, `docs/soundapp-v4.5-jumpers-top.png` and `docs/soundapp-v4.5-jumpers-bottom.png`, made with `pcb render --zoom 3 --pivot 1.7,2.0,0`. Since amendment 2 they also show JP5 (TOUCH PWR) and the two copper necks.

**STEP:** `soundapp-v4.5.step`.

**Not regenerated:** the v4.4 Seeed Fusion files (`v4.4/production/seeed/`) have no v4.5 counterpart.

## 5. Firmware notes

- **TaleLight:** charge/charged indication uses GPIO15 (USB present) plus VBAT on GPIO35. It only applies on v4.5+ boards, behind a setting.
- **TalkieClockie:**
  - **Touch:** on v4.5 boards, TalkieClockie must use the TTP223 digital input (`touchInput: digital`, GPIO34 on J10). It must never call `touchRead()`/touch wake on GPIO15 (T3).
  - **Pins:** GPIO15 was its native-touch pin and is now USB sense. The rest of its pin map (4, 13, 14, 16, 17, 18, 19, 21, 22, 23, 25, 27, 34, 35, 36; crystal 32/33) is unchanged and still fits.
  - **Free header GPIOs:** GPIO26, and the strapping pins GPIO0, GPIO2, GPIO5 and GPIO12. GPIO39 is free unless the knob is used.

## 6. First-article bench checklist (v4.5 additions)

1. **B1 I2C rail-off:**
   - Rail off with the OLED fitted: VCC_SW (TP5) must stay below 0.1 V. On v4.4 it sat at about 1.05 V.
   - Rail on: the OLED and an I2C scan work.
2. **B2 knob wake:** with BTN39 UP bridged (as built), the knob button wakes the TaleLight from deep sleep. With the real screen module, GPIO39 should read about 2.7 V or more in deep sleep (R10 2.2K, section 2b).
3. **B3 USB sense:**
   - GPIO15 is about 3.0 V with USB plugged in.
   - On cell only, GPIO15 is below 0.3 V (this checks B5819 leakage), both awake and in deep sleep.
   - Also feed 5 V on J1 and check that GPIO15 reads high.
4. **B4 boot:** the board boots from cell only and from USB, with and without the cell, 10 times each. A missing ROM boot log on battery is expected and harmless.
5. **B5 solder jumpers:** check every jumper with a meter. As built: JP2 centre–UP and JP5 centre–VCC read ~0 Ω (the necks), JP1 is open. Bridge one side per jumper only: centre-UP or centre-DN, never all three pads. On an unbridged jumper, the pin must read open to both VCC and GND through the jumper.
6. **B6 TTP223 always on:** with the rail off (deep sleep), J10.2 reads 3.3 V (VCC through JP5) and a touch wakes the device (GPIO34 HIGH). Cut-and-rebridge test on one board: cut JP2's and JP5's necks (meter: open), re-bridge with solder, re-check.

## 7. Independent review (before merge)

A separate review pass re-ran ERC/DRC for v4.4 and v4.5 and compared the violations by type, description and position. It also diffed the schematic and PCB nets, listed every added and removed track/via, compared JP1-JP4 with v4.3 and re-checked the BOM/CPL, gerbers and the numbers in this file. It covered the first merge, before the 3-pad jumper amendment (section 2).

- **Defects:** none.
- **Nits:**
  - This file's /5V-VBAT spacing wording was corrected.
  - The title-block "comment 1" line still describes v4.2 + PAM8403, as on v4.4.
