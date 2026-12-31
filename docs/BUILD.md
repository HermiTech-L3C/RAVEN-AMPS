# Building and testing a RAVEN AMPS head

This is the build for one head: two PCBs, the case from `cad/`, the parts in `hardware/bom/RAVEN-AMPS_BOM.md`, and the Tulpa firmware in `firmware/raven`. Work through it in order. Each test says what you should see before you go on.

> [!WARNING]
> Rev A has not been built yet. Have the schematics reviewed by someone qualified before you order boards, and do the first power-up on a current-limited bench supply with dummy loads, not speakers. See "Check before ordering" at the end.

## 1. Order

| What | Files | Notes |
|---|---|---|
| Main board PCB, assembled | `hardware/fab/main_board/` | 220 x 170 mm, 6 layers, 1.6 mm, 1 oz, ENIG. Gerbers and drill in `main_board_gerbers.zip`, placement in `main_board_cpl.csv`, parts in `hardware/bom/main_board_jlcpcb_bom.csv` |
| Front board PCB, assembled | `hardware/fab/front_board/` | 104 x 96 mm, 2 layers, 1.6 mm, 1 oz, ENIG. Same set of files |
| Case parts | `cad/step/`, `cad/print/` | Tray and cover: laser cut and bent 5052 aluminium. Panels: machined 6061, engraved, anodised. Knobs, caps, rings, bumpers, feet: printed |
| Everything else | `hardware/bom/RAVEN-AMPS_BOM.csv` | Screen, RA8875 board, BT Audio 3 Click, Neutrik and Switchcraft connectors, 24 V supply, cables, PEM hardware, screws |

Most assembly services place the SMD parts and leave the through-hole ones. Solder these by hand if they are left off: J1, J5 (terminal blocks), F1 clips, J3, J4, J6, J7, J10, J11, J8 and J9 sockets, C1 on the main board; J1, both encoders and the four keys on the front board.

## 2. Case

1. Press the PEM hardware into the tray: 5 SO-M3-10 standoffs (floor, under the main board), 14 CLS-M3-1 nuts (panels and cover), 4 CLS-M4-1 nuts (feet). Press the 8 bumper nuts into the cover.
2. Fit the ground stud in the tray floor, rear right as seen from the front, beside the power inlet. Keep coating off it and off the panel screw holes, so the panels and tray bond together.
3. Fit the connectors to the rear panel from behind: NC4MD-LX (POWER), two NL4MP (SPK 1, SPK 2), NC3MD-LX (LINE OUT), four 112BX jacks (IN 1 to IN 4), the USB-C extension. Bond the Bluetooth window into its opening from behind.
4. Fit the cover glass into the front panel's pocket, then the light rings, key caps, power key and power ring from behind.

## 3. Boards in the case

1. Screw the main board to the five standoffs (M3 x 6). The speaker and power terminals face the rear panel.
2. Plug the BT Audio 3 Click into the mikroBUS sockets (J8, J9), its notched corner matching the silkscreen.
3. Screw four M3 x 5 set screws into the front panel's blind taps, thread the M3 x 10 standoffs onto them, and screw the front board on (M3 x 6). The encoders' shafts pass through the panel.
4. Plug the screen's ribbon into the RA8875 board. Tape the screen's top and bottom edges to the tray's front flange with the VHB strip, centred on the window. Tape the RA8875 board to the screen's back.
5. Fit the front panel to the tray (M3 x 8 countersunk), then the knobs (set screws on the encoder flats).

## 4. Wiring

| From | To | Wire | Pins |
|---|---|---|---|
| POWER (NC4MD-LX) | J1 | 16 AWG pair | XLR 1 + 2 to J1-1 (+24 V), XLR 3 + 4 to J1-2 (0 V) |
| Tray ground stud | J1-2 side, 0 V | 16 AWG, short | Ring terminal on the stud |
| J5 | SPK 1 (NL4MP) | 16 AWG pair | J5-4 to 1+, J5-3 to 1- |
| J5 | SPK 2 (NL4MP) | 16 AWG pair | J5-1 to 1+, J5-2 to 1- |
| J10 | LINE OUT (NC3MD-LX) | shielded 2-core | J10-1 to XLR 2 (hot), J10-2 to XLR 3 (cold), J10-3 and shield to XLR 1 |
| J6 | IN 1 to IN 4 (112BX) | shielded 1-core each | J6-1/2 IN 1 tip/sleeve, J6-3/4 IN 2, J6-5/6 IN 3, J6-7/8 IN 4 |
| J4 | Front board J1 | 16-way IDC ribbon | pin 1 to pin 1 (red stripe) |
| J3 | RA8875 board | 8 Dupont leads | J3-1 VIN, 2 GND, 3 SCK, 4 MISO, 5 MOSI, 6 CS, 7 RST, 8 INT |
| BT Click audio jack | J7 | 3.5 mm patch lead | stereo |
| USB-C extension | Pico H micro-USB | | plug into the Pico's own USB port |

Refit the Mean Well supply's DC lead with the NC4FXX plug: centre (+24 V) to pins 1 and 2, outer (0 V) to pins 3 and 4. Check it with a meter before the first plug-in.

## 5. Power-up and tests

Use a bench supply set to 24 V with the current limit at 0.3 A, plugged in through the NC4FXX lead. Leave the speaker outputs open for tests 1 to 4.

| # | Test | Expect |
|---|---|---|
| 1 | Supply current with no firmware | Under 150 mA, nothing warm |
| 2 | Rails at the test points (to TP GND) | TP PVDD 24 V, TP +5V 5.0 V, TP +3V3 3.3 V, TP -5VA about -4.8 V |
| 3 | Flash the firmware (see `firmware/raven/README.md`) | RPI-RP2 drive appears, then the screen shows RAVEN AMPS, "Tulpa firmware 1.0.0" and HermiTech Holdings LLC |
| 4 | SYSTEM page (MENU key moves between pages) | Supply near 24.0 V, amp temp near room temperature, state Muted or Playing, no red fault line |
| 5 | Dummy loads | 8 ohm 50 W resistors on SPK 1 and SPK 2. Raise the current limit to 3 A |
| 6 | Signal | 1 kHz sine at 100 mV into IN 1, IN 1 level up on the MIXER page: clean sine on both dummy loads, meters moving, no fault |
| 7 | Protection | Pull the supply to 19 V: the head mutes and shows the supply fault; back to 24 V and it recovers. Short a dummy load briefly at low volume: the amplifier reports a fault and mutes |
| 8 | Line out | Same signal on the XLR, pins 2 and 3 opposite in phase |
| 9 | Bluetooth | SYSTEM page, select Pair Bluetooth and turn the knob; pair a phone with the BM83 (it uses the module's own name), play audio: "BT ON" in the top bar, audio on the dummy loads |
| 10 | Controls | Each knob turns its value, its ring follows, each key works, POWER puts the head in standby and wakes it |
| 11 | Heat | 30 minutes at half volume into the dummy loads with the cover on: TAS5825M temperature on the SYSTEM page stays under 75 C |

Only connect real speakers after all eleven pass.

## Check before ordering

These are the places where rev A rests on details that could not be checked against the makers' datasheets while it was drawn. Check each one against the current datasheet:

- **TAS5825M registers**: GPIO2 set as FAULTZ (0x0B in GPIO2_SEL), fault registers 0x70 to 0x73 and the clear bit in 0x78, used in `firmware/raven/drivers/tas5825m.rav`; output filter of 10 uH and 680 nF.
- **BM83 commands**: opcodes and status codes in `firmware/raven/drivers/bm83.rav`, against Microchip's BM83 UART command set.
- **SGTL5000 supplies**: VDDD from the internal regulator and the VAG setting chosen in `drivers/sgtl5000.rav`.
- **-5 V rail**: two TPS60403 charge pumps in parallel for the op-amps' negative supply.
- **BT Audio 3 Click**: its part number, which end its antenna is at, and its pinout on the mikroBUS sockets.
- **LINE OUT**: whether you want the XLR or a 1/4 inch TRS jack there.
