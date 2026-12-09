# Archived: TaleLight PCB soundapp v4.2 ("AudioApp 4.2")

> Superseded by [soundapp v4.5](../README.md) (2026-12-09). Kept for lights already built on v4.2; this is the README as it was for release v1.7.

A 75 × 75 mm, 2-layer, 1.6 mm board that carries a **Wemos/Lolin D32** (ESP32), a **GY-PCM5102** I2S DAC module and a
plug-in **PAM8403 amplifier module** on sockets, with a microSD socket, the switched peripheral rail, a 32.768 kHz RTC
crystal, a P-MOSFET reverse-polarity guard on the battery input, solder jumpers for the input pull-ups, and connectors
for the speaker, LED strip, OLED/knob module, TTP223 touch module, battery and USB-C power. Designed in **KiCad 10**.
This is the board the TaleLight build uses; it has been built and tested.

Licence: [CC BY-NC-SA 4.0](../../LICENSES/CC-BY-NC-SA-4.0.txt).

| Path | What |
|---|---|
| `soundapp-v4.2/soundapp-v4.2.kicad_pro` / `.kicad_sch` / `.kicad_pcb` | the KiCad project (+ `soundapp.pretty/` with the solder-jumper footprint, `fp-lib-table`) |
| `soundapp-v4.2/fab/soundapp-v4.2-gerbers.zip` | gerbers + drill files (Protel extensions) for the PCB order |
| `soundapp-v4.2/fab/soundapp-v4.2-bom-jlc.csv` | BOM for JLCPCB assembly (LCSC part numbers) |
| `soundapp-v4.2/fab/soundapp-v4.2-cpl-jlc.csv` | pick-and-place (CPL) for JLCPCB |
| `soundapp-v4.2/fab/soundapp-v4.2-schematic.pdf` | the schematic |
| `soundapp-v4.2/renders/` | 3D renders (top, bottom, iso), an annotated top view and the solder-jumper close-up |
| `soundapp-v4.2/soundapp-v4.2.step` | 3D model of the assembled board (the plug-in modules have no 3D model) |
| `soundapp-v4.2/production/` | the same BOM/CPL as exported by the KiCad Fabrication Toolkit, and the netlist (IPC-D-356) |
| `soundapp-v4.2/CHANGES.md` | what changed from v4.1 (reverse-polarity FET, selectable pulls), with the calculations |
| `soundapp-v4.2/scripts/` | `bomcheck.py` (BOM/CPL consistency), `cost.py` + `jlc.py` (live JLC part data), `jlc_parts_v4.2.csv` (stock and prices on 2026-12-05) |

The gerbers, the drill files, the schematic PDF and the STEP were regenerated from the KiCad files with `kicad-cli`
10.0.7 for this repo.

## Ordering from JLCPCB

1. https://jlcpcb.com → **Order now** → **Add gerber file** → upload `fab/soundapp-v4.2-gerbers.zip`. JLC reads the
   size (75 × 75 mm) and **2 layers** from it. Keep **FR-4, 1.6 mm**; quantity 5 is the minimum. Colour and surface
   finish are up to you.
2. Turn on **PCB Assembly**, assemble the **top side**, and continue.
3. Upload `fab/soundapp-v4.2-bom-jlc.csv` (BOM) and `fab/soundapp-v4.2-cpl-jlc.csv` (CPL). JLC matches every line by its
   LCSC number. The BOM has 21 lines and 45 placements; every part was in stock on 2026-12-05 (the scarcest, the microSD
   socket, had 2,719).
4. The connectors, pin headers and module sockets are through-hole parts. JLC fitted them in some of my batches; if your
   order doesn't offer it, deselect those lines and solder them yourself. They are all 2.54 mm headers/sockets and
   2.5 mm JST-XH sockets, easy joints.
5. On the placement preview, check that the parts sit on their pads and that the polarised ones (C4, the transistors
   Q1-Q4) match the pin-1 and + marks on the board, then add to cart.
6. Not on the BOM, by design: the **D32**, the **PCM5102** module and the **PAM8403** module (U1, U2, U3: you plug them
   in), the unused footprints J12 and J13, and the solder jumpers JP1-JP4 (bare pads).

Cost estimate (not a quote; without shipping, customs and VAT): **≈ $79 for 5 boards (≈ $16 each), ≈ $102 for 10**.
The parts are $16.10 for 5 boards (JLC parts API, 2026-12-05); about $40 is JLC's per-order fee of about $3.07 for each of
the 13 "extended" part lines, and the rest is the board and assembly setup as in the v4.4 calculation. 10 boards cost much
less per board.

## The amplifier module (U3)

U3 is a standard **PAM8403 mini amplifier board, 21 × 18 mm, no potentiometer**, with 5 pads on one short edge
(R, ⏚, L, then +5V, −) and 4 output pads on the other (two pairs). Solder a 2.54 mm male pin header into its 9 pads,
pins pointing down, chip side up, and plug it into the sockets J16 (input), J19 (power) and J17/J18 (outputs to J4/J3).
It runs from the switched battery rail and its gain is fixed (about 20 dB): leave the firmware's amplifier-gain
setting at its default.

Buy a few: they are cheap, and a faulty module shows up as a steady hiss.

## Solder jumpers (bottom side)

GPIO34 and GPIO39 have no internal pull resistors. Each has a 10 K pull-up and a 10 K pull-down on the board, connected
only when you bridge its solder jumper with a blob of solder. **Bridge one per pin, never UP and DN together.** All four
are open as delivered.

| Jumper | Silkscreen | TaleLight build |
|---|---|---|
| JP3 | `BTN39 UP` | **bridge it**: the knob's push button switches GPIO39 to GND and needs the pull-up |
| JP4 | `BTN39 DN` | open |
| JP2 | `SW34 DN` | bridge it **or leave it open**: the TTP223 drives GPIO34 both ways. DN only keeps the pin defined when the module is unplugged. |
| JP1 | `SW34 UP` | open. Don't bridge it with a TTP223: it would fight the module's output. |

## Connections that matter for TaleLight

- **TTP223 touch module** on **J10**: signal on pin 3 (GPIO34). Use the module **as it comes** (A/B pads open): it is
  then active HIGH, push-pull, which is what the firmware expects. Power it from **J22** (always-on 3V3) so it can wake
  the light from deep sleep.
- **Knob** (rotary encoder with push button) on **J7 / J8 / J9**: encoder A, encoder B, push button (GPIO39, `BTN39 UP`
  bridged).
- **OLED** on the I2C header **J11** (SDA 21, SCL 14).
- **Speaker** on **J3** (J4 also works; the audio is mono), JST XH. Mind the polarity: **J3 has + on pin 1, J4 has + on
  pin 2**. The outputs are bridged: never connect a speaker lead to GND.
- **LED strip** on **J5** (data on GPIO13 through R11).
- **Battery** on **J2** (+ on pin 2), USB-C 5 V in on **J1** (JST XH). The board has a reverse-polarity FET (Q4) but no
  cell-protection IC: use a good flat-top cell and recharge it when the light shows its low-battery red flash.

Bring-up is easiest with the serial test firmware: [`../test-firmware/`](../../test-firmware/README.md) (`board v4.2`).
