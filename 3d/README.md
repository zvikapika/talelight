# 3D-printed parts (TaleLight enclosure, release 1.0.0, TTP223 build)

The enclosure was modelled in code (build123d) and checked against the PCB's KiCad file. Every part is here as **STL**
(to print) and **STEP** (to open or remix in any CAD program, e.g. FreeCAD or Onshape). The same files, zipped, are in
the [v2.0 release](https://github.com/zvikapika/talelight/releases/tag/v2.0) as `talelight-print-1.0.0.zip`.

Release 1.0.0 is the 0.12.0 TTP223 enclosure with one changed part: the battery holder `_clip6` has new clip pockets
for the 6.5 mm wide SDJZT leaf clips (pocket "6.9B-1": a 6.9 × 0.85 mm slot with room for the clip's locking tongue,
and a through-hole at each slot end that lets the clip's solder tail out through the top of the holder). Every other
part is byte-identical to 0.12.0.

Licence: [CC BY-NC-SA 4.0](../LICENSES/CC-BY-NC-SA-4.0.txt).

## Parts

| File | Qty | Material | Orientation on the bed | Supports |
|---|---|---|---|---|
| `ttp223/talelight_shell_ttp223.stl` | 1 | **translucent PETG** (the light shines through it) | upright, parting edge on the bed | yes, see below |
| `common/talelight_base.stl` | 1 | opaque PLA (any colour) | upright, floor on the bed | none in the walls |
| `common/talelight_pcb_plate.stl` | 1 | PLA or PETG | on its flat back face | none |
| `common/talelight_battery_holder_clip6.stl` | 1 | PLA or PETG | top face down (the STL is already in this pose) | none |
| `common/talelight_battery_lid.stl` | 1 | PLA (base colour) | outside face down | none (the 2.2 mm hinge tongue is a short overhang; enable support if it droops) |
| `common/talelight_caps.stl` | 1 file = 4 caps | PLA (base colour) | as in the file | none |
| `common/talelight_led_band_template.dxf` / `_A4.pdf` | - | paper, 1:1 | - | the shaping template for the LED band (a plastic strip cut from a food tub) |
| `ttp223/talelight_ttp223_assembly.step` | - | - | - | the whole assembly with named, coloured bodies (for reference, not for printing) |

The battery holder is `_clip6`, for the **6.5 mm wide** SDJZT leaf clips (0.42 mm steel, the same clip at + and −), the
clips I tested the pocket with. `_clip8` (8 mm wide clips, the 0.12.0 pocket) is kept for reference but has not been tested with
real clips. The old clip test coupon is gone: its pockets don't match the 1.0.0 holder, and the holder itself prints in
about half an hour.

## Print settings

Tested on a Bambu Lab H2D with a 0.4 mm nozzle.

- **Layer height:** 0.2 mm everywhere (0.16 mm on the shell for a smoother skin).
- **Shell:** translucent PETG, upright. Tree supports from the build plate only, inside under the top features, and
  under **speaker ledge #4** (the ledge in the top corner on the speaker's entry side): paint a support enforcer on that
  ledge's underside only, because its flat underside starts in mid-air. The rest of the speaker plane, the rails, the
  ledges and the stoppers need **no** supports: every underside is at least 45°, plus the 15 mm window bridge and a 1 mm
  flat strip under the top rail. **Exclude those from auto supports**, or support ends up trapped in the 3.40 mm speaker
  slot. Pull the ledge-#4 support out with pliers through the open back of the shell before you insert the speaker.
- **Top plateau:** the touch pad area is a flat plateau (Ø11, 1.5 mm proud, R1.0 edges) with a 0.5 mm groove ring
  around it. The groove is an open slot in the top skin: check it in the slicer preview. There is 3.05 mm of solid PETG
  over the TTP223 pad.
- **Base:** in the slicer preview, check the Ø11 USB-C hole, the top edge of the OLED window and the small bridges in the
  4 screw posts. The PCB-plate slit and the two LED-band slits are fit-critical (they taper so the parts jam in place).
- **Battery holder:** the clip slots (6.9 × 0.85 mm) and the small tail holes at their ends must stay open: no elephant's
  foot at the slot ends, and clear any stringing from the holes.
- **PCB plate:** flat faces matter (it slides into a 2.4 mm slit). Trim any insert melt on the back face flush.

## Hardware

| Item | Qty | Where |
|---|---|---|
| Heat-set insert M3 × 5 long × OD 5 | 4 + 3 + 1 | 4 shell bosses, 3 PCB-plate bosses (holes Ø4.7), 1 in the base crossbar for the battery-lid screw |
| Screw M3 × 16 (13-20 fit), head Ø ≤ 6 | 4 | base posts → shell bosses, from below (needs a driver with a shaft < 6 mm and ≥ 50 mm reach) |
| Screw M3 × 6, head Ø ≤ 6 | 3 | PCB → PCB plate |
| Screw M3 × 5 | 4 | screen module → base (self-threading into Ø2.5 pilots) |
| Screw ISO 4762 M3 × 8 socket head | 1 | battery lid (2.5 mm hex) |

Insert iron temperature to start from: ~210-220 °C for PLA, ~235-245 °C for PETG. Try one on a scrap print first.

The screen-module screws are reached through the 4 numbered access holes in the base's back wall (Ø4 inside): use a
driver with a shaft ≤ Ø3.6 (precision PH1 or 2.5 mm hex). The 4 printed caps close the holes.

## Assembly notes

- **TTP223 module:** with the shell upside down, put the board in pad side down, in the window 5.5 mm behind its seat,
  and slide it **forward** until it stops; then plug in the dupont lead.
- **Speaker** (Ø50 frame, 20 mm deep, 3.5 mm flange): solder the leads first. With the shell off the base, upright,
  seen from behind, the entry side is on your right (on your left when you face the grille). Bring the speaker up
  through the open bottom, centre about 19.5 mm toward the entry side, terminals toward the entry side; push it forward
  flat onto the levelling plane, then slide it sideways along the two rails until it stops on the two V stoppers. The
  rails squeeze the frame 0.25 mm per side and the 3.40 mm slot squeezes the flange: a firm push.
- **Battery:** one 18650, flat top, 65 mm long (64.5-65.5 recommended, 66.2 max: button-top and protected cells are too
  long). The holder end next to the lid hinge is **+**. Slide each 6.5 mm clip into its pocket (fold down, leaf
  toward the cell) until it clicks, with its solder tail going into the hole at the end of the slot; the tail comes out
  on the top of the holder. **Solder the lead to the tail after the clip is in place** (a quick joint, so the plastic
  doesn't soften), then plug the two leads into J2. Press the lid insert into the crossbar's 4.7 mm hole from below
  (flush) before the holder goes in; close the lid (key into the slot next to the crossbar) and drive the M3 × 8 until
  the head seats in the lid's counterbore.
- **LED band:** a strip of plastic cut from any polypropylene food tub (a 10 mm aluminium flat bar works too). Cut it
  10 mm wide (the slits are 12.4 mm long, so up to about 12 mm fits) and about 230 mm long, from a flat part of the tub
  wall. The two base slits are 15 mm deep and taper from 2.0 mm at the top to 1.2 mm at the bottom, so the band jams
  where the slit is as narrow as the band is thick. Measure the thickness: 1.2-1.8 mm, cut both legs at the matching
  tick of the template (1.2 / 1.4 / 1.6 / 1.8 mm). Thinner than 1.2 mm (thin tubs often are): wrap a few turns of tape
  around the last 15 mm of each leg until it measures 1.4-1.6 mm, and cut at that tick. Over
  2.0 mm doesn't go in. Shape the strip along the template line (print it at 1:1: `talelight_led_band_template_A4.pdf`)
  and warm each bend with a hair dryer or a heat gun on low so it keeps the shape. The strip carries 13 LEDs of a
  60/m WS2812B strip on its outer face. Plastic can't short anything it touches, unlike a metal band.

Step-by-step photos and renders are in the Instructable.
