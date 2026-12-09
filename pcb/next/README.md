# soundapp v4.5 ("AudioApp 4.5"): a later board revision, NOT used in the TaleLight build

> **Not used in this build or in the Instructable.** The TaleLight build uses **AudioApp 4.2**
> ([`../README.md`](../README.md)). This folder holds a later revision for reference: it has been reviewed and
> ordered, but **no v4.5 board has been built or tested yet**.

A 75 × 75 mm, 2-layer, 1.6 mm board for a **Wemos/Lolin D32** (ESP32) and a **GY-PCM5102** I2S DAC module, both on
sockets. On the board itself: the **PAM8403 amplifier** (U4, with a mute RC so the rail switching doesn't click), a
**cell protection** (DW01A + FS8205A: over-discharge, over-current, short) next to a reverse-polarity FET, a microSD
socket, the switched peripheral rail, a 32.768 kHz RTC crystal, a **USB-present sense** on GPIO15 (for the charging
light), ESD diodes on the user-facing lines, test points, and connectors for the speaker, LED strip, OLED/knob module,
TTP223 touch module, battery and USB-C power. Designed in **KiCad 10**. The silkscreen says "AudioApp 4.5".

**Status (2026-12-09):** reviewed (READY for a first JLC order) and being ordered; no v4.5 board has been built or tested yet. The TaleLight build was first made
and tested on v4.2 (in [`../soundapp-v4.2/`](../README.md), with its own order files). v4.5 fixes what v4.2 needed by
hand (the knob pull-up jumper, the TTP223 power wire to J22, the I2C back-feed that kept the switched rail at about
1.1 V in sleep) and puts the amplifier on the board.

Licence: [CC BY-NC-SA 4.0](../../LICENSES/CC-BY-NC-SA-4.0.txt).

| Path | What |
|---|---|
| `soundapp-v4.5/soundapp-v4.5.kicad_pro` / `.kicad_sch` / `.kicad_pcb` | the KiCad project (+ `soundapp.pretty/` with the solder-jumper footprints, `soundapp.kicad_sym`, the lib tables) |
| `soundapp-v4.5/fab/soundapp-v4.5-gerbers.zip` | gerbers + drill files for the PCB order (the exact file that was ordered) |
| `soundapp-v4.5/fab/soundapp-v4.5-bom-jlc.csv` | BOM for JLCPCB assembly (LCSC part numbers): 37 lines, 78 placements |
| `soundapp-v4.5/fab/soundapp-v4.5-cpl-jlc.csv` | pick-and-place (CPL) for JLCPCB |
| `soundapp-v4.5/fab/soundapp-v4.5-schematic.pdf` | the schematic |
| `soundapp-v4.5/renders/` | KiCad renders: top, bottom, iso, an annotated top view, the jumper close-ups |
| `soundapp-v4.5/soundapp-v4.5.step` | 3D model of the assembled board (the plug-in modules have no 3D model) |
| `soundapp-v4.5/production/` | the same BOM/CPL as exported by the KiCad Fabrication Toolkit, the designators and the netlist (IPC-D-356; don't upload it to JLC: the module-overlay pads read as shorts) |
| `soundapp-v4.5/CHANGES.md` | what changed from v4.4, with the calculations (I2C pull-ups, 3-pad jumpers, pre-configured defaults, R10 2.2K, USB sense) |
| `soundapp-v4.5/FIRMWARE_MIGRATION_4.2_to_4.5.md` | everything that changed from v4.2 to v4.5 and what firmware must do about it, the per-board settings table, the charging-light spec |
| `soundapp-v4.5/scripts/` | `bomcheck.py` (BOM/CPL consistency), `cost.py` + `jlc.py` (live JLC part data) |
| `../soundapp-v4.2/` | soundapp v4.2 (plug-in PAM8403 module, hand-bridged jumpers): the board of the TaleLight build |

SHA-256 of the order files: gerbers `4fda487e3aa76a6b579d4cbf19c16e2c32c9db3114fd5480fbcf75047642dfc3`,
BOM `24c7465e3de5c1f495f7fdf5358ae0fe481f5c6fa75ab13f3d5b17aaaddd9755`,
CPL `fae7e0af3867ba33bd185136b279e4331d8cb5a4c2b8864dd4532093ee995931`.

## Ordering from JLCPCB (assembled)

1. https://jlcpcb.com → **Order now** → **Add gerber file** → upload `fab/soundapp-v4.5-gerbers.zip`. JLC reads the
   size (75 × 75 mm) and **2 layers** from it. Keep **FR-4, 1.6 mm**; quantity 5 is the minimum. Colour and surface
   finish are up to you.
2. Turn on **PCB Assembly**, assemble the **top side**, and continue.
3. Upload `fab/soundapp-v4.5-bom-jlc.csv` (BOM) and `fab/soundapp-v4.5-cpl-jlc.csv` (CPL). JLC matches every line by
   its LCSC number: 37 lines, 78 placements. All of them were in stock on 2026-12-09 (the scarcest was the amplifier
   U4, PAM8403DR-H C17337, with about 2,480).
4. **Through-hole parts:** the BOM includes the connectors, pin headers and module sockets (J1-J11, J14, J15,
   J20-J22). Keep them selected: JLC fits them by hand, and the cost estimate below includes that. If your order
   doesn't offer it, deselect those lines and solder them yourself: 2.54 mm headers/sockets and 2.5 mm JST-XH sockets,
   easy joints.
5. On the placement preview, check that the parts sit on their pads and that the polarised ones (C4, C5, U4, U5, the
   transistors Q1-Q5, the diodes) match the pin-1 and + marks on the board, then add to cart.
6. Not on the BOM, by design: the **D32** (U1) and the **PCM5102 module** (U2), which you plug in; J13 (an unused
   2-pin footprint); the solder jumpers JP1, JP2, JP5 (copper only, see below).

Cost estimate (not a quote; without shipping, customs and VAT): **≈ $80 for 5 boards (≈ $16 each), ≈ $108 for 10
(≈ $10.80 each)**. That is the components ($23.03 for 5 boards, JLC parts API, 2026-12-09) plus the PCB, setup,
stencil, solder joints, through-hole hand soldering and 11 "extended part" fees of about $3.07 each, from JLC's price
page (2026-10-22). If JLC also charges the 7 extended through-hole connector lines, add about $21.

## Solder jumpers: set at the factory, nothing to solder

The three jumpers are on the bottom side. Each is a 3-pad jumper whose default is a **thin copper neck** between two
pads, so the board works as delivered and every default can be changed with a knife and a blob of solder.

| Jumper | Silkscreen | As delivered | What it does |
|---|---|---|---|
| JP2 | `BTN39` UP / DN, "UP bridged: cut to change" | **centre + UP bridged** | the knob's push button (GPIO39, active LOW) gets its pull-up: R10 **2.2K** to the always-on 3V3, so it can wake the board from deep sleep |
| JP5 | `VCC_SW` / `TOUCH34_PWR` / `VCC` | **centre + VCC bridged** | J10 pin 2 (`TOUCH_PWR`) = the always-on 3V3: the TTP223 stays powered in deep sleep and can wake the board |
| JP1 | `SW34` UP / DN, "bridge ONE side" | **open** | GPIO34 (the TTP223 output, push-pull) needs no pull; a pull-up would cost about 0.33 mA all the time |

When to cut them (TaleLight never needs to):
- **JP5 → VCC_SW** if the touch module must be off in deep sleep (then it can't wake the board).
- **JP2 → DN or open** if GPIO39 is used for something that must not be pulled up.
- **JP1 UP** for a microswitch to GND on J10 instead of a TTP223; **JP1 DN** on a board with J10 left empty.

To change one: cut the neck with a sharp knife, check with a meter that the centre pad is open, then bridge the other
side. Never bridge all three pads.

## Connections that matter for TaleLight

- **TTP223 touch module** on **J10**: GND pin 1, power pin 2 (always on through JP5), signal pin 3 (GPIO34). Use the
  module **as it comes** (A/B pads open): active HIGH, push-pull, what the firmware expects. No wire to J22 any more
  (J22 stays as a spare always-on 3V3 header).
- **Knob** (rotary encoder with push button) on **J7 / J8 / J9**: encoder A (GPIO18), encoder B (GPIO19), push button
  (GPIO39).
- **OLED** on the I2C header **J11** (SDA 21, SCL 14). Since v4.5 its pull-ups are on the switched rail, so nothing
  back-powers the OLED when the rail is off.
- **Speaker** on **J3** (J4 also works; the audio is mono), JST XH. **J3 has + on pin 1, J4 has + on pin 2.** The
  outputs are bridged: never connect a speaker lead to GND.
- **LED strip** on **J5** (GND / VBAT_SW / data on GPIO13 through R11).
- **Battery** on **J2** (+ on pin 2), USB-C 5 V in on **J1** (JST XH). The cell's − goes through the protection
  (the DW01A cuts at about 2.4-2.6 V), + through the reverse-polarity FET Q4.
- **USB sense:** GPIO15 reads about 3.0 V while 5 V is present at the D32's VBUS (R27 100K / R28 150K / C17 100n). The
  firmware uses it for the charging light when the light's **Board revision** is set to v4.5 (admin console).

## Firmware settings for this board

TaleLight firmware 3.7.63+: set the light's **Board revision = v4.5** in the admin console
([docs/firebase-setup.md](../../docs/firebase-setup.md#set-the-lights-board-revision)). That sets the amplifier gain
compensation (this board's amp has 12.8 dB of gain, the v4.2 module had 20 dB), turns on the charging light and
selects the TTP223 touch input. Bring-up is easiest with the serial test firmware:
[`../test-firmware/`](../../test-firmware/README.md) (1.4.0+, where `board v4.5` is the default).
