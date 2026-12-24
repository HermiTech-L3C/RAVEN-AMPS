# RAVEN AMPS head: enclosure and part CAD

**Status:** Concept enclosure, revision A. Not yet built or tested.

This folder holds the body and part designs for a compact RAVEN AMPS amplifier head, drawn to the product concept render (color display, two lit encoders, three keys, a lit power key, vented sides, corner bumpers). The product format is still open in [DECISIONS](../docs/DECISIONS.md) (OPEN-001), so this is one candidate format, sized around a 7 inch display and a class D amplifier module on a finned heatsink.

![Overview](images/overview.png)

| | |
|---|---|
| Overall size | 364 x 238 x 136 mm (W x D x H), bumpers and feet included |
| Case size | 356 x 230 x 120 mm |
| Mass, as drawn | about 2.6 kg with the stand-in electronics |
| Units | mm |

## Files

| Path | What it is |
|---|---|
| `RAVEN-AMPS-head-assembly.step` | Whole head, every part in place (STEP AP242) |
| `step/` | One STEP per made part. The tray, cover, both panels and the cover glass are in assembly coordinates (Z up, front toward -Y) and drop straight into place. The bumper, foot, knob, light ring, key cap, power key and power ring sit at their own origin and need placing; `source/main.asm` gives each one's position |
| `print/` | STL of each printed part laid flat, plus ready 3MF plates: all eight bumpers, and three key caps |
| `source/` | Partdown source for every part and the assembly (`main.asm`), the editable master |
| `images/` | Overview, front and rear, and inside views |

## Parts

| Part | Qty | Material | How it's made |
|---|---|---|---|
| Chassis tray (`tray`) | 1 | 5052-H32 aluminum, 1.5 mm | Laser cut, bent, M3 self-clinching nuts pressed in |
| Cover (`cover`) | 1 | 5052-H32 aluminum, 1.2 mm | Laser cut with hex vents, bent into a U, powder coated |
| Front panel (`front_panel`) | 1 | 6061-T6 aluminum, 4 mm | Machined, engraved, black anodized |
| Rear panel (`rear_panel`) | 1 | 6061-T6 aluminum, 4 mm | Machined, engraved, black anodized |
| Corner bumper (`bumper`) | 8 | TPU | Filament print, 3 walls, 40% infill |
| Encoder knob (`knob`) | 2 | 6061-T6 | Turned and milled, anodized (SLA resin as an option) |
| Knob light ring (`light_ring`) | 2 | Frosted polycarbonate | Machined (SLA clear resin as an option) |
| Key cap (`key_cap`) | 3 | Tough resin | SLA print (injection molded ABS later) |
| Power key (`power_key`) | 1 | Frosted polycarbonate | Machined, power symbol engraved |
| Power light ring (`power_ring`) | 1 | Frosted polycarbonate | Machined |
| Display cover glass (`cover_glass`) | 1 | 2 mm tempered glass, black border print | Bought |
| Rubber foot (`foot`) | 4 | Neoprene, 28 mm x 12 mm | Bought |

Stand-ins, drawn only to reserve space until components are chosen (see HARDWARE.md): 7 inch 800 x 480 display module, control board with encoders, main audio board (200 x 140 mm on 10 mm standoffs), and a class D amplifier on an 84 x 132 x 50 mm finned heatsink.

## Hardware

| Item | Qty | Where |
|---|---|---|
| M3 self-clinching nut (4.22 mm hole) | 22 | Tray: 8 for the panels, 6 for the cover; cover: 8 for the bumpers |
| M4 self-clinching nut (5.4 mm hole) | 4 | Tray floor, for the feet |
| M3 x 8 countersunk screw | 8 | Front and rear panels to tray |
| M3 x 6 button screw | 6 | Cover to tray side flanges |
| M3 x 5 socket screw | 8 | Corner bumpers into the 3 mm deep tapped holes in the panels |
| M3 x 6 socket screw | 8 | Corner bumpers into the cover nuts |
| M4 x 10 screw | 4 | Feet: the head sits in the recess on the foot's underside and the screw threads into the tray nut |
| M4 ground stud | 1 | Tray floor, rear left, near the power inlet |
| M3 set screw | 2 | Knobs |

## Panel layout

- **Front:** 7 inch display behind a recessed glass window, two 36 mm knobs on 6 mm encoder shafts with glowing rings, MENU, BACK and HOME keys, lit power key, engraved RAVEN AMPS mark.
- **Rear, left to right as seen from behind:** power inlet, speaker outputs 1 and 2, and line out (Neutrik D-size cutouts), four 1/4 inch instrument inputs, USB-C service port, Bluetooth antenna (RP-SMA, so the radio is outside the metal case).

## Assembly order

1. Press the M3 nuts into the tray and the cover, and the M4 foot nuts into the tray floor.
2. Mount the main board, amplifier module and ground lead on the tray floor.
3. Fit the glass, light rings, key caps and power key into the front panel; mount the display and control board behind it.
4. Screw the front and rear panels to the tray flanges.
5. Slide the cover over the tray and screw it to the side flanges.
6. Fit the eight corner bumpers and the four feet.

## Open items before a prototype

- **Power source.** The rear panel assumes a low-voltage DC input from an external, certified supply. If mains goes inside the case, the enclosure needs a fused IEC inlet, a protective earth bond, internal barriers and a qualified safety review (see [SAFETY](../docs/SAFETY.md)).
- **Heat.** The heatsink fins run across the case in line with the side vents. Cooling hasn't been calculated; confirm it once the amplifier and its output power are chosen.
- **Grounding.** Keep anodize and paint off the panel screw holes and the tray ground stud so the panels bond to the chassis.
- **Components.** Display, encoders, connectors and boards are stand-ins. Check every cutout against the chosen parts' datasheets.
- **Sheet metal.** Deburr all laser-cut edges. The shop should confirm bend radii and give flat patterns from the STEP files.

Have someone qualified check the design before it's built or powered.

The live 3D design (to view, measure and try) is in the HermiTech 3D Builds workspace as "RAVEN AMPS amplifier head".
