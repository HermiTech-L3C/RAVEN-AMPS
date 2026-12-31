# RAVEN AMPS bill of materials

One complete head. Board parts come from the Tulpa board files (`hardware/eda/*.rav`); the rest is listed in `hardware/eda/bom.rav`. Regenerate with `cd hardware/eda && tulpa run bom.rav`.


## Main board (assembled PCB)

| Qty | Value | Manufacturer | Part number | Description | References | Total (USD) |
|---:|---|---|---|---|---|---:|
| 1 | 24V IN | Phoenix Contact | 1715721 | Terminal block 2-pos 5.08 mm, 24 A | J1 | 1.10 |
| 1 | 8A F | Littelfuse / Keystone | 0217008.HXP + 2x Keystone 3517 | Fuse 5x20 mm 8 A fast, in two PCB clips | F1 | 1.40 |
| 1 | SMBJ24A | Littelfuse | SMBJ24A | TVS 24 V standoff, 600 W, SMB; also the reverse-polarity crowbar | D1 | 0.30 |
| 1 | 220uF 35V | Panasonic | EEE-FK1V221P | Aluminium electrolytic 220 uF 35 V, 10 x 10.2 mm (damps hot-plug ringing) | C1 | 0.55 |
| 1 | TPS54308 | Texas Instruments | TPS54308DDCR | 4.5-28 V, 3 A synchronous buck, 350 kHz | U1 | 1.20 |
| 6 | 10uF | Murata | GRM32ER71H106KA12L | 10 uF 50 V X7R 1210 | C2 C3 C92 C93 C94 C95 | 2.70 |
| 42 | 100nF | Samsung | CL10B104KB8NNNC | 100 nF 50 V X7R 0603 | C4 C5 C12 C20 C21 C22 C23 C24 C25 C26 C29 C30 C33 C34 C36 C38 C39 C52 C53 C54 C55 C57 C59 C60 C62 C64 C65 C66 C67 C68 C79 C80 C82 C83 C85 C87 C89 C96 C97 C98 C99 C101 | 0.42 |
| 5 | 1M | Yageo | RC0603FR-071ML | Resistor 1M 1% 0603 | R1 R29 R33 R37 R41 | 0.05 |
| 1 | 75k | Yageo | RC0603FR-0775KL | Resistor 75k 1% 0603 | R2 | 0.01 |
| 5 | 10uH | Bourns | SRP1245A-100M | Power inductor 10 uH, 12.5 x 13.5 mm, Isat 14 A | L1 L2 L3 L4 L5 | 5.50 |
| 2 | 100k | Yageo | RC0603FR-07100KL | Resistor 100k 1% 0603 | R3 R25 | 0.02 |
| 1 | 13.7k | Yageo | RC0603FR-0713K7L | Resistor 13.7k 1% 0603 | R4 | 0.01 |
| 2 | 22uF | Samsung | CL31A226KAHNNNE | 22 uF 25 V X5R 1206 | C6 C7 | 0.16 |
| 1 | 500mA | Bourns | MF-MSMF050-2 | PTC fuse 0.5 A hold, 1812 | F2 | 0.25 |
| 1 | B5819W | Diodes Inc. | B5819W | Schottky 40 V 1 A, SOD-123 | D2 | 0.05 |
| 1 | TLV75733P | Texas Instruments | TLV75733PDBVR | LDO 3.3 V 1 A, SOT-23-5 | U2 | 0.25 |
| 26 | 1uF | Samsung | CL10B105KA8NNNC | 1 uF 25 V X7R 0603 | C8 C10 C13 C14 C15 C16 C17 C18 C27 C28 C37 C41 C44 C47 C50 C70 C72 C75 C77 C84 C86 C88 C100 C102 C103 C104 | 0.52 |
| 10 | 10uF | Samsung | CL21A106KAYNNNE | 10 uF 25 V X5R 0805 | C9 C11 C19 C35 C56 C58 C61 C63 C81 C113 | 0.40 |
| 3 | 220R@100MHz | Murata | BLM18PG221SN1D | Ferrite bead 220 ohm at 100 MHz, 1.4 A, 0603 | FB1 FB2 FB3 | 0.15 |
| 2 | TPS60403 | Texas Instruments | TPS60403DBVR | Charge-pump inverter 60 mA, SOT-23-5 | U3 U4 | 1.10 |
| 1 | RP2040 | Raspberry Pi | RP2040 | Dual Cortex-M0+ 133 MHz, 264 KB RAM, QFN-56 | U5 | 0.80 |
| 1 | 12MHz | Abracon | ABM8-272-T3 | Crystal 12 MHz 10 pF, 3.2 x 2.5 mm | Y1 | 0.35 |
| 7 | 1k | Yageo | RC0603FR-071KL | Resistor 1k 1% 0603 | R5 R7 R9 R28 R32 R36 R40 | 0.07 |
| 2 | 15pF | Samsung | CL10C150JB8NNNC | 15 pF 50 V C0G 0603 | C31 C32 | 0.02 |
| 1 | W25Q128JV | Winbond | W25Q128JVSIQ | 16 MB QSPI flash, SOIC-8 208 mil | U6 | 1.10 |
| 35 | 10k | Yageo | RC0603FR-0710KL | Resistor 10k 1% 0603 | R6 R8 R19 R20 R21 R23 R24 R26 R27 R31 R35 R39 R43 R44 R45 R46 R47 R48 R49 R50 R51 R52 R53 R54 R55 R58 R60 R61 R62 R65 R67 R73 R74 R75 R76 | 0.35 |
| 1 | BOOTSEL | C&K | PTS810 SJM 250 SMTR LFS | Tactile switch 4.2 x 3.2 mm | SW1 | 0.20 |
| 1 | RESET | C&K | PTS810 SJM 250 SMTR LFS | Tactile switch 4.2 x 3.2 mm | SW2 | 0.20 |
| 1 | SWD | Wurth | 61300311121 | Pin header 1x3 2.54 mm (Pico debug order) | J11 | 0.10 |
| 1 | green | Wurth | 150060GS75000 | LED green 0603 | D3 | 0.05 |
| 1 | USB-C | GCT | USB4105-GF-A | USB-C receptacle, USB 2.0, top mount | J2 | 0.70 |
| 2 | 5.1k | Yageo | RC0603FR-075K1L | Resistor 5.1k 1% 0603 | R10 R11 | 0.02 |
| 1 | USBLC6-2P6 | STMicroelectronics | USBLC6-2P6 | USB ESD protection, SOT-666 | U7 | 0.25 |
| 2 | 27 | Yageo | RC0603FR-0727RL | Resistor 27 1% 0603 | R12 R13 | 0.02 |
| 2 | 2.2k | Yageo | RC0603FR-072K2L | Resistor 2.2k 1% 0603 | R14 R15 | 0.02 |
| 1 | DISPLAY | Wurth | 61300811121 | Pin header 1x8 2.54 mm | J3 | 0.20 |
| 4 | 33 | Yageo | RC0603FR-0733RL | Resistor 33 1% 0603 | R16 R17 R18 R68 | 0.04 |
| 1 | FRONT | Wurth | 61201621621 | Shrouded box header 2x8 2.54 mm | J4 | 0.45 |
| 1 | MCP3008 | Microchip | MCP3008-I/SL | 8-channel 10-bit SPI ADC, SOIC-16 | U8 | 2.10 |
| 1 | 10 | Yageo | RC0603FR-0710RL | Resistor 10 1% 0603 | R22 | 0.01 |
| 1 | 10k NTC | Murata | NCP18XH103F03RB | NTC 10k B3380, 0603 (place at the amplifier) | TH1 | 0.10 |
| 1 | INPUTS | JST | B8B-XH-A | JST XH 8-pin header (rear 1/4 inch jacks) | J6 | 0.20 |
| 6 | 100pF | Samsung | CL10C101JB8NNNC | 100 pF 50 V C0G 0603 | C40 C43 C46 C49 C69 C74 | 0.06 |
| 8 | 22k | Yageo | RC0603FR-0722KL | Resistor 22k 1% 0603 | R30 R34 R38 R42 R57 R59 R64 R66 | 0.08 |
| 6 | 1nF | Samsung | CL10C102JB8NNNC | 1 nF 50 V C0G 0603 | C42 C45 C48 C51 C73 C78 | 0.06 |
| 3 | OPA1678 | Texas Instruments | OPA1678IDR | Dual low-noise audio op-amp, SOIC-8 | U11 U12 U18 | 2.70 |
| 2 | PGA4311 | Texas Instruments | PGA4311U | 4-channel audio volume control, SPI, SOIC-28W | U13 U14 | 19.00 |
| 3 | 74AHCT1G125 | Nexperia | 74AHCT1G125GV,125 | Single buffer, TTL inputs, SOT-753 | U15 U16 U17 | 0.30 |
| 3 | 47k | Yageo | RC0603FR-0747KL | Resistor 47k 1% 0603 | R56 R63 R70 | 0.03 |
| 4 | 2.2uF | Samsung | CL21B225KAFNNNE | 2.2 uF 25 V X7R 0805 | C71 C76 C90 C91 | 0.12 |
| 1 | SGTL5000 | NXP | SGTL5000XNAA3R2 | Stereo codec with audio DSP (EQ, tone, AVC), QFN-32 | U9 | 3.20 |
| 1 | 12.288MHz | Abracon | ASE-12.288MHZ-LC-T | Oscillator 12.288 MHz 3.3 V CMOS, 3.2 x 2.5 mm | X1 | 0.90 |
| 2 | 100 | Yageo | RC0603FR-07100RL | Resistor 100 1% 0603 | R69 R71 | 0.02 |
| 1 | LINE OUT | JST | B3B-XH-A | JST XH 3-pin header (rear XLR: 2 hot, 3 cold, 1 ground) | J10 | 0.10 |
| 1 | TAS5825M | Texas Instruments | TAS5825MRHBR | Stereo 30 W class D amplifier with DSP, 4.5-26.4 V, VQFN-32 | U10 | 3.60 |
| 1 | 0 | Yageo | RC0603JR-070RL | Resistor 0 1% 0603 | R72 | 0.01 |
| 4 | 220nF | Murata | GRM188R71H224KAC4D | 220 nF 50 V X7R 0603 | C105 C106 C107 C108 | 0.12 |
| 4 | 680nF | TDK | C3216X7R1H684K160AA | 680 nF 50 V X7R 1206 | C109 C110 C111 C112 | 0.80 |
| 1 | SPEAKERS | Phoenix Contact | 1715747 | Terminal block 4-pos 5.08 mm: 1 SPK2 +, 2 SPK2 -, 3 SPK1 -, 4 SPK1 + | J5 | 2.00 |
| 1 | mikroBUS L | Sullins | PPTC081LFBN-RC | Socket 1x8 2.54 mm (mikroBUS left) | J8 | 0.45 |
| 1 | mikroBUS R | Sullins | PPTC081LFBN-RC | Socket 1x8 2.54 mm (mikroBUS right) | J9 | 0.45 |
| 1 | BT AUDIO | CUI Devices | SJ1-3523N | 3.5 mm stereo jack (Bluetooth return) | J7 | 0.80 |

## Front board (assembled PCB)

| Qty | Value | Manufacturer | Part number | Description | References | Total (USD) |
|---:|---|---|---|---|---|---:|
| 1 | MAIN | Wurth | 61201621621 | Shrouded box header 2x8 2.54 mm, fitted on the back | J1 | 0.45 |
| 2 | 10uF | Samsung | CL21A106KAYNNNE | 10 uF 25 V X5R 0805 | C1 C2 | 0.08 |
| 20 | 10k | Yageo | RC0603FR-0710KL | Resistor 10k 1% 0603 | R1 R2 R3 R4 R5 R6 R7 R8 R9 R10 R11 R12 R13 R14 R15 R16 R17 R18 R19 R20 | 0.20 |
| 10 | 10nF | Samsung | CL10B103KB8NNNC | 10 nF 50 V X7R 0603 | C3 C4 C5 C6 C7 C8 C9 C10 C11 C12 | 0.10 |
| 1 | Encoder 1 | Bourns | PEC11R-4220F-S0024 | Encoder 24 detents with push switch, 20 mm flatted shaft (EC11 footprint) | SW1 | 1.80 |
| 1 | Encoder 2 | Bourns | PEC11R-4220F-S0024 | Encoder 24 detents with push switch, 20 mm flatted shaft (EC11 footprint) | SW2 | 1.80 |
| 1 | KEY_MENU | C&K | PTS645SM50SMTR92 LFS | Tactile switch 6 x 6 mm, 5.0 mm tall, SMD | SW3 | 0.25 |
| 1 | KEY_BACK | C&K | PTS645SM50SMTR92 LFS | Tactile switch 6 x 6 mm, 5.0 mm tall, SMD | SW4 | 0.25 |
| 1 | KEY_HOME | C&K | PTS645SM50SMTR92 LFS | Tactile switch 6 x 6 mm, 5.0 mm tall, SMD | SW5 | 0.25 |
| 1 | KEY_POWER | C&K | PTS645SM50SMTR92 LFS | Tactile switch 6 x 6 mm, 5.0 mm tall, SMD | SW6 | 0.25 |
| 1 | PCA9685 | NXP | PCA9685BS,118 | 16-channel 12-bit PWM LED driver, I2C 0x40, HVQFN-28 | U1 | 2.30 |
| 1 | 100nF | Samsung | CL10B104KB8NNNC | 100 nF 50 V X7R 0603 | C13 | 0.01 |
| 1 | 1uF | Samsung | CL10B105KA8NNNC | 1 uF 25 V X7R 0603 | C14 | 0.02 |
| 12 | RGB | Broadcom | ASMB-MTB1-0A3A2 | RGB LED common anode, PLCC-4 3.2 x 2.8 mm | D1 D2 D3 D4 D5 D6 D7 D8 D9 D10 D11 D12 | 3.60 |
| 12 | 680 | Yageo | RC0603FR-07680RL | Resistor 680 1% 0603 | R21 R24 R27 R30 R33 R36 R39 R42 R45 R48 R51 R54 | 0.12 |
| 24 | 390 | Yageo | RC0603FR-07390RL | Resistor 390 1% 0603 | R22 R23 R25 R26 R28 R29 R31 R32 R34 R35 R37 R38 R40 R41 R43 R44 R46 R47 R49 R50 R52 R53 R55 R56 | 0.24 |

## Bare PCBs

| Qty | Value | Manufacturer | Part number | Description | References | Total (USD) |
|---:|---|---|---|---|---|---:|
| 1 | Main board PCB | any PCB maker | RAVEN-AMPS-MAIN rev A | 220 x 170 mm, 4 layers, 1.6 mm, 1 oz, ENIG; files in hardware/fab/main_board |  | 0.00 |
| 1 | Front board PCB | any PCB maker | RAVEN-AMPS-FRONT rev A | 104 x 96 mm, 2 layers, 1.6 mm, 1 oz, ENIG; files in hardware/fab/front_board |  | 0.00 |

## Screen and radio

| Qty | Value | Manufacturer | Part number | Description | References | Total (USD) |
|---:|---|---|---|---|---|---:|
| 1 | 7 inch 800x480 TFT | Adafruit | 2353 | 7.0 inch 40-pin TFT display, 800 x 480, plugs into the RA8875 board |  | 37.50 |
| 1 | RA8875 driver | Adafruit | 1590 | RA8875 display driver board for 40-pin TFTs; Tulpa drives it over SPI |  | 34.95 |
| 1 | BT Audio 3 Click | MikroElektronika | MIKROE-4947 | BM83 Bluetooth audio click; plugs into the main board's mikroBUS sockets (check part number) |  | 39.00 |

## Panel connectors

| Qty | Value | Manufacturer | Part number | Description | References | Total (USD) |
|---:|---|---|---|---|---|---:|
| 1 | Power inlet | Neutrik | NC4MD-LX | 4-pole male XLR chassis connector, D-size, for 24 V in |  | 6.90 |
| 2 | Speaker out | Neutrik | NL4MP | speakON 4-pole chassis connector, D-size |  | 10.40 |
| 1 | Line out | Neutrik | NC3MD-LX | 3-pole male XLR chassis connector, D-size, balanced line out |  | 4.60 |
| 4 | Instrument in | Switchcraft | 112BX | 1/4 inch mono jack, 3/8 inch bushing, 9.7 mm panel hole |  | 12.40 |
| 1 | USB-C service port | any | USB-C panel extension, 30 cm | Panel-mount USB-C female to USB-C male extension; reaches the RP2040's USB-C port for flashing (drill its ears to the cable) |  | 9.00 |

## Power

| Qty | Value | Manufacturer | Part number | Description | References | Total (USD) |
|---:|---|---|---|---|---|---:|
| 1 | 24 V 160 W supply | Mean Well | GST160A24-R7B | 24 V 6.67 A desktop adapter; refit its DC lead with the NC4FXX plug |  | 41.00 |
| 1 | Power plug | Neutrik | NC4FXX | 4-pole female XLR cable connector for the supply lead (pins 1+2 = +24 V, 3+4 = 0 V) |  | 6.20 |
| 1 | Spare fuse | Littelfuse | 0217008.HXP | 8 A fast 5 x 20 mm fuse, spare |  | 0.60 |

## Cables and wiring

| Qty | Value | Manufacturer | Part number | Description | References | Total (USD) |
|---:|---|---|---|---|---|---:|
| 1 | Front board ribbon | any | 16-way IDC ribbon, 200 mm | 2 x 8 2.54 mm female IDC sockets both ends, keyed, pin 1 to pin 1 |  | 3.00 |
| 8 | Display leads | any | Dupont F-F 150 mm | female-female jumper leads, main board J3 to the RA8875 board |  | 1.20 |
| 1 | Input harness housing | JST | XHP-8 | 8-way XH housing for J6 (four inputs, signal and ground) |  | 0.12 |
| 1 | Line out housing | JST | XHP-3 | 3-way XH housing for J10 |  | 0.08 |
| 11 | XH crimps | JST | SXH-001T-P0.6 | crimp contacts for the XH housings |  | 0.55 |
| 1 | Bluetooth audio lead | any | 3.5 mm TRS patch, 15 cm | stereo patch lead from the BT click's jack to main board J7 |  | 2.50 |
| 2 | Speaker wire | any | 16 AWG pair, 25 cm | J5 to each speakON (1+ and 1-) |  | 1.20 |
| 1 | Power wire | any | 16 AWG pair, 20 cm | NC4MD pins 1+2 and 3+4 to J1 |  | 0.60 |
| 1 | Line out wire | any | shielded 2-core, 20 cm | J10 to the XLR (pin 2 hot, 3 cold, 1 shield) |  | 0.80 |
| 1 | Input wire | any | shielded 1-core, 4 x 20 cm | each jack's tip and sleeve to J6 |  | 1.20 |

## Hardware

| Qty | Value | Manufacturer | Part number | Description | References | Total (USD) |
|---:|---|---|---|---|---|---:|
| 5 | Main board standoffs | PEM | SO-M3-10 | self-clinching M3 standoff, 10 mm, pressed into the tray floor (4.2 mm holes) |  | 2.25 |
| 4 | Front board standoffs | any | M3 x 10 hex standoff F-F | front board to the front panel's blind M3 taps |  | 0.80 |
| 4 | Standoff studs | any | M3 x 5 set screw | studs between each front board standoff and the panel's 3 mm deep tap |  | 0.20 |
| 22 | M3 clinch nuts | PEM | CLS-M3-1 | self-clinching M3 nuts: tray 8 for the panels and 6 for the cover, cover 8 for the bumpers |  | 2.64 |
| 4 | M4 clinch nuts | PEM | CLS-M4-1 | self-clinching M4 nuts in the tray floor for the feet |  | 0.60 |
| 8 | Panel screws | any | M3 x 8 countersunk | front and rear panels to the tray flanges |  | 0.40 |
| 6 | Cover screws | any | M3 x 6 button head | cover to the tray's side flanges |  | 0.30 |
| 8 | Bumper face screws | any | M3 x 5 socket head | corner bumpers into the panels' 3 mm deep taps |  | 0.40 |
| 8 | Bumper side screws | any | M3 x 6 socket head | corner bumpers into the cover nuts |  | 0.40 |
| 4 | Foot screws | any | M4 x 10 | head sits in the foot's recess, threads into the tray nut |  | 0.24 |
| 1 | Ground stud | any | M4 stud + 2 nuts + star washer | tray floor, rear left; bonds the chassis to the supply's 0 V |  | 0.30 |
| 2 | Knob set screws | any | M3 x 4 set screw | one per knob |  | 0.10 |
| 9 | Board screws | any | M3 x 6 pan head | main board to its 5 standoffs, front board to its 4 |  | 0.36 |
| 10 | Connector screws | any | M3 x 8 countersunk + M3 nut | two for each D-size connector (8) and two for the USB-C extension (2) |  | 0.80 |
| 1 | Display tape | 3M | 4910 VHB, 12 mm x 0.3 m | holds the display's top and bottom edges to the tray's front flange |  | 2.50 |

## Case (cad/ folder)

| Qty | Value | Manufacturer | Part number | Description | References | Total (USD) |
|---:|---|---|---|---|---|---:|
| 1 | Chassis tray | cad/ | tray | 1.5 mm 5052 aluminium, laser cut, bent, PEM hardware pressed |  | 0.00 |
| 1 | Cover | cad/ | cover | 1.2 mm 5052 aluminium U cover with hex vents, coated |  | 0.00 |
| 1 | Front panel | cad/ | front_panel | 4 mm 6061 aluminium, machined, engraved, anodised |  | 0.00 |
| 1 | Rear panel | cad/ | rear_panel | 4 mm 6061 aluminium, machined, engraved, anodised |  | 0.00 |
| 1 | Cover glass | cad/ | cover_glass | 2 mm glass or acrylic over the display |  | 0.00 |
| 1 | Bluetooth window | cad/ | bt_window | frosted polycarbonate insert in the rear panel |  | 0.00 |
| 2 | Knobs | cad/ | knob | printed or machined encoder knobs |  | 0.00 |
| 2 | Light rings | cad/ | light_ring | clear light guides round the knobs |  | 0.00 |
| 3 | Key caps | cad/ | key_cap | MENU, BACK and HOME caps |  | 0.00 |
| 1 | Power key | cad/ | power_key | frosted power key |  | 0.00 |
| 1 | Power ring | cad/ | power_ring | light guide round the power key |  | 0.00 |
| 8 | Corner bumpers | cad/ | bumper | TPU, printed |  | 0.00 |
| 4 | Feet | cad/ | foot | TPU or rubber feet |  | 0.00 |

## Totals

| Section | USD |
|---|---:|
| Main board (assembled PCB) | 58.29 |
| Front board (assembled PCB) | 11.72 |
| Bare PCBs | 0.00 |
| Screen and radio | 111.45 |
| Panel connectors | 43.30 |
| Power | 47.80 |
| Cables and wiring | 11.25 |
| Hardware | 12.29 |
| Case (cad/ folder) | 0.00 |
| **Parts total** (PCB fabrication, assembly and the case parts not included) | **296.10** |
