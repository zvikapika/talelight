# TaleLight PCB: soundapp v4.4 ("AudioApp 4.4")

A 75 × 75 mm, 2-layer, 1.6 mm board that carries a **Wemos/Lolin D32** (ESP32) and a **GY-PCM5102** I2S DAC module on
headers, with an on-board **PAM8403** amplifier, a microSD socket, the switched peripheral rail, a 32.768 kHz RTC
crystal, single-cell 18650 protection (DW01A + FS8205A), ESD protection on the user inputs, and connectors for the
speaker, LED strip, OLED/knob module, TTP223 touch module, battery and USB-C power. Designed in **KiCad 10**.

Licence: [CC BY-NC-SA 4.0](../LICENSES/CC-BY-NC-SA-4.0.txt).

| Path | What |
|---|---|
| `soundapp-v4.4/soundapp-v4.4.kicad_pro` / `.kicad_sch` / `.kicad_pcb` | the KiCad project (+ `soundapp.kicad_sym`, `soundapp.pretty/`, library tables) |
| `soundapp-v4.4/fab/soundapp-v4.4-gerbers.zip` | gerbers + drill files (Protel extensions) for the PCB order |
| `soundapp-v4.4/fab/soundapp-v4.4-bom-jlc.csv` | BOM for JLCPCB assembly (LCSC part numbers) |
| `soundapp-v4.4/fab/soundapp-v4.4-cpl-jlc.csv` | pick-and-place (CPL) for JLCPCB, rotations checked against JLC's footprints |
| `soundapp-v4.4/fab/soundapp-v4.4-schematic.pdf` | the schematic |
| `soundapp-v4.4/renders/` | 3D renders (top, iso) and annotated top / bottom views |
| `soundapp-v4.4/soundapp-v4.4.step` | 3D model of the assembled board |
| `soundapp-v4.4/production/` | the same BOM/CPL as exported by the KiCad Fabrication Toolkit, netlist (IPC-D-356), and a Seeed Fusion PCBA set (`seeed/`) |
| `soundapp-v4.4/CHANGES.md` | what changed from v4.3, with the calculations (rail drive, mute timing, protection, gain) |
| `soundapp-v4.4/scripts/` | the scripts that generated v4.4 from v4.3, and the checks |

The gerbers were regenerated from `soundapp-v4.4.kicad_pcb` with `kicad-cli` 10.0.7 for this repo; apart from their
timestamps they are identical to the set used for the design review.

## Ordering from JLCPCB

1. https://jlcpcb.com → **Order now** → **Add gerber file** → upload `fab/soundapp-v4.4-gerbers.zip`. JLC reads the
   size (75 × 75 mm) and **2 layers** from it. Keep **FR-4, 1.6 mm**; quantity 5 is the minimum. Colour and surface
   finish are up to you.
2. Turn on **PCB Assembly**, assemble the **top side**, and continue.
3. Upload `fab/soundapp-v4.4-bom-jlc.csv` (BOM) and `fab/soundapp-v4.4-cpl-jlc.csv` (CPL). JLC matches every line by its
   LCSC number. The BOM has 37 lines and 78 placements; every part was in stock on 2026-12-04. The connectors and pin
   headers are through-hole parts that JLC solders by hand.
4. On the placement preview, check that the parts sit on their pads (the rotations were checked by script, but it costs
   nothing to look), then add to cart.
5. Not on the BOM, by design (you fit them yourself): the **D32** and the **PCM5102** module (U1, U2, plugged into their
   headers), and the DNP footprints J12, J13, JP1, JP2, JP4.

Cost estimate (a calculation from JLC's prices on 2026-12-04, not a quote; without shipping, customs and VAT):
**≈ $80 for 5 boards (≈ $16 each), ≈ $108 for 10 (≈ $11 each)**. About $34 of that is JLC's fee for the 11 "extended"
parts, which is per order, not per board.

## Jumpers

| Jumper | Function | As ordered |
|---|---|---|
| **JP3** | BTN39 UP: 10 K pull-up on GPIO39 (the knob's push button) | **fitted by JLC** (0 Ω). The TaleLight knob needs it. |
| JP2 | SW34 DN: pull-down on GPIO34 | open. The TTP223 drives GPIO34 push-pull, so it needs neither JP1 nor JP2. |
| JP1 | SW34 UP (bottom side) | open. Don't fit it with a TTP223: it would fight the module's output. |
| JP4 | BTN39 DN | open |

## Connections that matter for TaleLight

- **TTP223 touch module** on **J10**: signal on pin 3 (GPIO34). Use the module **as it comes** (A/B pads open): it is
  then active HIGH, push-pull, which is what the firmware expects. Power it from **J22** (always-on 3V3) so it can wake
  the light from deep sleep.
- **Knob** (rotary encoder with push button) on **J7 / J8 / J9**: encoder A, encoder B, push button (GPIO39, JP3
  fitted).
- **OLED** on the I2C header **J11** (SDA 21, SCL 14).
- **Speaker** on one of the two amplifier outputs, **J3** (left) or **J4** (right), JST XH. Mind the polarity: **J3 has +
  on pin 1, J4 has + on pin 2** (net names OUTL_P / OUTR_P in the schematic).
- **LED strip** on **J5** (data on GPIO13).
- **Battery** on **J2**, USB-C 5 V in on **J1** (JST XH).

## Before you trust a new board: three bench checks

v4.4 passed an independent design review ("READY for a first-article order", 2026-12-04). Three behaviours of the new
cell-protection circuit can only be decided on real hardware, so check them on your first board before it goes into a
light a child will use:

- **G1 - inserting a cell:** the protection chip can power up "latched off" when a cell is put in while the board is
  attached. Then the board stays dead until USB is plugged in once. Check: insert a cell, see that it starts.
- **G2 - full load:** at 100 % volume with the LEDs on and Wi-Fi busy, a nuisance over-current trip is possible in the
  worst case. Check: play loud with the lamp on, on a half-charged cell.
- **G3 - a cell put in backwards with USB connected:** test it only with a current-limited bench supply, never with a
  real cell.

If G1 or G2 fails, a wire from test point **TP2 (BAT_N)** to **TP6 (GND)** bypasses the protection and gives the
behaviour of the earlier v4.3 board, so a board is never wasted. Details: `soundapp-v4.4/CHANGES.md` §2 and §9.

Bring-up is easiest with the serial test firmware: [`../test-firmware/`](../test-firmware/README.md).
