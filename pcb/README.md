# TaleLight PCB: soundapp v4.2 ("AudioApp 4.2")

A 75 × 75 mm, 2-layer, 1.6 mm board that carries a **Wemos/Lolin D32** (ESP32), a **GY-PCM5102** I2S DAC module and a
plug-in **PAM8403 amplifier module** on sockets, with a microSD socket, the switched peripheral rail, a 32.768 kHz RTC
crystal, a P-MOSFET reverse-polarity guard on the battery input, solder jumpers for the input pull-ups, and connectors
for the speaker, LED strip, OLED/knob module, TTP223 touch module, battery and USB-C power. Designed in **KiCad 10**.
**This is the board of the TaleLight build** (and of the Instructable); it has been built and tested.

A newer board revision exists in [`next/`](next/README.md) (soundapp v4.5). It is **not used in this build** and has
not been built or tested yet.

Licence: [CC BY-NC-SA 4.0](../LICENSES/CC-BY-NC-SA-4.0.txt).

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
| `next/` | soundapp v4.5, a later revision: **not used in this build**, not built or tested yet |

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
It runs from the switched battery rail and its gain is fixed (about 20 dB). In the admin console, leave the light's
**Board revision** at **up to v4.3** (the default): that is the setting for this board.

Buy a few: they are cheap, and a faulty module shows up as a steady hiss.

## Solder jumpers (bottom side)

GPIO34 and GPIO39 have no internal pull resistors. Each has a 10 K pull-up and a 10 K pull-down on the board, connected
only when you bridge its solder jumper with a blob of solder. **Bridge one per pin, never UP and DN together.** All four
are open as delivered.

| Jumper | Silkscreen | TaleLight build |
|---|---|---|
| JP3 | `BTN39 UP` | **bridge it**: connects R10 (10 K) to the always-on 3.3 V. The knob's push button switches GPIO39 to GND and needs this pull-up, and it is what lets the knob wake the light (see knob wake below). |
| JP4 | `BTN39 DN` | open |
| JP2 | `SW34 DN` | bridge it **or leave it open**: the TTP223 drives GPIO34 both ways. DN only keeps the pin defined when the module is unplugged. |
| JP1 | `SW34 UP` | open. Don't bridge it with a TTP223: it would fight the module's output. |

## Knob wake on v4.2: bridge BTN39 UP

The knob can wake the light from deep sleep only if GPIO39 reads a clean HIGH while the light sleeps, so that a press
(the module's `PSH` switch to GND) pulls it LOW. GPIO39 has no internal pull-up, and the screen module's `VCC` (J11, the
switched rail) is off in sleep, so the pull-up has to come from the board: **bridge `BTN39 UP` (JP3)**. It connects
R10 (10 K) to the always-on 3.3 V. That is all knob wake needs; the screen module is used as it comes. Measured on the
author's bench (FW 3.7.66): the knob wakes the board with only JP3 bridged; GPIO39 to 3.3 V reads 17 K before and 6.3 K
after the bridge (in circuit, everything plugged in).

**Where:** bottom side, the 2 x 2 group under the D32 socket J14 (x 164 / 170, y 64.7 / 68.7). Seen from the bottom,
`BTN39` is the upper row and `UP` the left pair, right under J14's square pin 1.

**Check:** with the light asleep, J9 pin 3 (`/BTN`) reads about 3.3 V to GND (J9 pin 1). The test firmware's `levels`
test (with `board v4.2` set) reads GPIO39 with the rail off: above 2.475 V (about 3.3 V) is a PASS. Then `sleep` checks
that the knob and the TTP223 both wake the board.

**If the knob still doesn't wake the light** and GPIO39 sits at about 2.2 V in sleep, your screen module has a pull-up
of its own on `PSH` (the author's modules have none). Unplug the module and measure `PSH` to `VCC` on it: about 10 K
means it does. That resistor goes to the module's `VCC`, which sits at about 1.1 V in sleep (the I2C pull-ups on the
always-on 3.3 V feed the OLED), so with R10 GPIO39 ends up at about 2.2 V, below the ESP32's 2.475 V HIGH threshold.
Remove that one resistor from the module.

## Connections that matter for TaleLight

- **TTP223 touch module** on **J10**: GND pin 1, signal pin 3 (GPIO34). Use the module **as it comes** (A/B pads
  open): it is then active HIGH, push-pull, which is what the firmware expects. Power it from **J22** pin 1 (the
  always-on 3V3, the same net as the D32 socket's J14 pin 1), not from J10 pin 2 (switched), so it can wake the light
  from deep sleep.
- **Knob** (rotary encoder with push button) on **J7 / J8 / J9**: encoder A, encoder B, push button (GPIO39: `BTN39 UP`
  bridged).
- **OLED** on the I2C header **J11** (SDA 21, SCL 14).
- **Speaker** on **J3** (J4 also works; the audio is mono), JST XH. Mind the polarity: **J3 has + on pin 1, J4 has + on
  pin 2**. The outputs are bridged: never connect a speaker lead to GND.
- **LED strip** on **J5** (data on GPIO13 through R11).
- **Battery** on **J2** (+ on pin 2), USB-C 5 V in on **J1** (JST XH). The board has a reverse-polarity FET (Q4) but no
  cell-protection IC: use a good flat-top cell and recharge it when the light shows its low-battery red flash.

### The screen module

A SAMIROB "0.96/1.3 inch white OLED + EC11 rotary encoder module, IIC" (AliExpress item 1005008817896911, option
**1.3 inch white**): blue PCB 64.9 × 35.0 mm, 1.3 in white 128 × 64 OLED (SH1106, I2C 0x3C), EC11 encoder with push
switch and knob, two keys **BACK** and **CONFIRM**, a loose 9-pin header. The enclosure is drawn from this module. Its
pins, in the order printed on it:

| Module pin | What it is | Board (v4.2) | GPIO |
|---|---|---|---|
| `CON` | CONFIRM key (to GND when pressed) | **not connected** (TaleLight doesn't use it) | (26) |
| `SDA` | OLED I2C data | J11 pin 3 | 21 |
| `SCL` | OLED I2C clock | J11 pin 4 | 14 |
| `PSH` | knob push switch (to GND when pressed) | J9 pin 3 (`IO_D 39`) | 39 |
| `TRA` | encoder A | J7 pin 3 (`IO_A 18`) | 18 |
| `TRB` | encoder B | J8 pin 3 (`IO_B 19`) | 19 |
| `BAK` | BACK key (to GND when pressed): closes a menu, hold 5 s = forget Wi-Fi; optional | no header: D32 pin 5 (socket J15 pin 9) | 5 |
| `GND` | ground | J11 pin 1 | - |
| `VCC` | 3.3 V (switched rail VCC_SW) | J11 pin 2 | - |

Bring-up is easiest with the serial test firmware: [`../test-firmware/`](../test-firmware/README.md). With 1.4.0, type
`board v4.2` once (1.4.0's default is v4.5; the setting is remembered).
