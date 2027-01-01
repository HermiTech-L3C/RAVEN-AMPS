# RAVEN AMPS head: enclosure and part CAD

**Status:** Revision A, fitted to the rev A electronics (`hardware/`). Not yet built or tested.

This folder holds the body and part designs for the RAVEN AMPS amplifier head, drawn to the product concept render (color display, two lit encoders, three keys, a lit power key, vented sides, corner bumpers). It holds the real rev A boards: the 220 x 170 mm RP2040 main board on five standoffs, the front control board behind the panel, the 7 inch screen with its RA8875 driver board, and a frosted window in the rear panel for the Bluetooth board. Everything electronic is run by the Tulpa firmware in `firmware/raven`.

![Overview](images/overview.png)

| | |
|---|---|
| Overall size | 364 x 238 x 136 mm (W x D x H), bumpers and feet included |
| Case size | 356 x 230 x 120 mm |
| Mass, as drawn | about 2.1 kg with both boards and the screen (the 24 V supply is external) |
| Units | mm |

## Files

| Path | What it is |
|---|---|
| `RAVEN-AMPS-head-assembly.step` | Whole head, every part in place (STEP AP242) |
| `artwork/` | `hermitech-holdings-llc-logo-mark.svg`: the one-colour HermiTech Holdings LLC logo for the cover's laser marking, traced from the site's logo. Scale it to 120 mm wide |
| `step/` | One STEP per part. The tray, cover, both panels, cover glass, Bluetooth window and both boards are in assembly coordinates (Z up, front toward -Y) and drop straight into place. The bumper, foot, knob, light ring, key cap, power key and power ring sit at their own origin and need placing; `source/main.asm` gives each one's position. The boards' full 3D models are in `hardware/fab/*/`*.step |
| `print/` | STL of each printed part laid flat, plus ready 3MF plates: all eight bumpers, and three key caps |
| `source/` | Partdown source for every part and the assembly (`main.asm`), the editable master |
| `images/` | Overview, front and rear, and inside views |

## Parts

| Part | Qty | Material | How it's made |
|---|---|---|---|
| Chassis tray (`tray`) | 1 | 5052-H32 aluminum, 1.5 mm | Laser cut, bent, M3 self-clinching nuts pressed in |
| Cover (`cover`) | 1 | 5052-H32 aluminum, 1.2 mm | Laser cut with hex vents, bent into a U, powder coated, then the HermiTech Holdings LLC logo laser-marked through the coating on top (120 mm wide, centered, reading from the front; artwork in `artwork/`) |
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
| Bluetooth window (`bt_window`) | 1 | Frosted polycarbonate, 4 mm with a 1.4 mm lip | Laser cut or machined, bonded into the rear panel from behind |

Electronics, drawn as simple solids for fit (their own files are in `hardware/`): main board (`main_board`, 220 x 170 mm on five 10 mm PEM standoffs, with its tallest parts), front board (`control_board`, 104 x 96 mm on four 10 mm standoffs to the front panel's blind taps), Adafruit 2353 screen (`display`) and Adafruit 1590 RA8875 board (`display_controller`). The TAS5825M amplifier needs no heatsink of its own: it sinks into the main board's copper, with intake slots in the tray floor under it.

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
| M4 ground stud | 1 | Tray floor, rear right as seen from the front, beside the power inlet |
| M3 set screw | 2 | Knobs |
| PEM SO-M3-10 standoff (4.2 mm hole) | 5 | Tray floor, under the main board's five holes |
| M3 x 10 hex standoff F-F + M3 x 5 set screw | 4 | Front board to the front panel's blind M3 taps |

The full list, with the electronics, is in `hardware/bom/RAVEN-AMPS_BOM.md`.

## Panel layout

- **Front:** 7 inch display behind a recessed glass window, two 36 mm knobs on 6 mm encoder shafts with glowing rings, MENU, BACK and HOME keys, lit power key, engraved RAVEN AMPS mark.
- **Rear, left to right as seen from behind:** power inlet (24 V, 4-pole XLR), speaker outputs 1 and 2 (speakON), line out (XLR), four 1/4 inch instrument inputs, USB-C service port for flashing the firmware, and a frosted window under the inputs that lets the Bluetooth radio out of the metal case.

## Assembly

Full steps, wiring and the power-up tests are in [docs/BUILD.md](../docs/BUILD.md).

## Open items before a prototype

- **Power source.** The rear panel assumes a low-voltage DC input from an external, certified supply. If mains goes inside the case, the enclosure needs a fused IEC inlet, a protective earth bond, internal barriers and a qualified safety review (see [SAFETY](../docs/SAFETY.md)).
- **Heat.** The TAS5825M sinks into the main board's copper planes, under the cover's vents and over the tray's intake slots. Check it with test 11 in BUILD.md.
- **Grounding.** Keep anodize and paint off the panel screw holes and the tray ground stud so the panels bond to the chassis.
- **Components.** Check each panel cutout against the chosen connectors' datasheets before machining (Neutrik D-size, Switchcraft 112BX, the USB-C extension's screw ears).
- **Sheet metal.** Deburr all laser-cut edges. The shop should confirm bend radii and give flat patterns from the STEP files.

Have someone qualified check the design before it's built or powered.

The live 3D design (to view, measure and try) is in 3D Builds as "RAVEN AMPS amplifier head".
