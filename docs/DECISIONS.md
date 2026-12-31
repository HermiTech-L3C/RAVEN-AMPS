# Architecture Decision Log

Record decisions that materially affect RAVEN AMPS hardware, firmware, audio behavior, and product scope.

## ADR-000 — Product identity and language
**Status:** Accepted

RAVEN AMPS is the product line for JRA GUITARS. Tulpa is the intended language for product software and firmware. Verify embedded compiler/runtime and peripheral support before selecting hardware or claiming implementation.

## ADR-001 — Wired inputs remain the performance reference
**Status:** Accepted

Traditional wired instrument connections are the baseline for low-latency playing. Bluetooth audio is an additional source; measure its latency before promising live monitoring.

## ADR-002 — Separate Bluetooth audio and control
**Status:** Accepted

Treat wireless audio reception and wireless device control as distinct functions. Select radio hardware and protocols for each role and verify coexistence.

## ADR-003 — Distinguish control sync from audio sync
**Status:** Accepted

Multi-unit preset/control synchronization is separate from sample-accurate audio synchronization. Shared commands do not establish a common sample clock or phase alignment.

## ADR-004 — Hardware protection cannot rely on firmware alone
**Status:** Accepted

Critical power-stage and speaker protection require appropriate hardware mechanisms because firmware can reset, crash, or miss deadlines.

## ADR-005 — Rev A head, run entirely by Tulpa on an RP2040
**Status:** Accepted, Dec 31 2026

The first build is a compact head. Everything is controlled by Tulpa firmware on an RP2040, the chip Tulpa supports best: the 7 inch screen (RA8875 over SPI), encoders, keys and light rings (PCA9685), the analog routing matrix (two PGA4311), the SGTL5000 codec's EQ and limiter, the TAS5825M power stage and its protection, the meter ADC (MCP3008) and the Bluetooth module's controls (BM83 over UART). The BM83 keeps its maker's certified radio firmware; Tulpa only sends it commands.

The RP2040 comes on a plug-in Raspberry Pi Pico H rather than as a bare chip. The Pico brings its own flash, crystal, regulator, USB port and BOOTSEL button, so the main board has no 0.4 mm pitch parts to hand-solder, it routes cleanly, and a damaged processor is a $5 swap. The firmware is the same Tulpa program (`tulpa new --board rp2040`, `PICO_BOARD=pico`).

Routing and mixing stay analog (level chips and summing amps) so the RP2040 never sits in the audio path: a firmware fault can't put noise or DC on the speakers, and the TAS5825M starts in Hi-Z until Tulpa has checked the supply, temperature and fault lines.

The boards are written as Tulpa code with `std/eda` (`hardware/eda/*.rav`) and turned into KiCad projects by `hardware/tools`. The BOM is built by a Tulpa script too (`hardware/eda/bom.rav`).

| Open item | Rev A answer |
|---|---|
| OPEN-001 format | Head, external 24 V 160 W supply |
| OPEN-002 power and load | TAS5825M, two bridged channels at 24 V |
| OPEN-003 channels | Four instrument inputs plus Bluetooth, to a stereo bus |
| OPEN-004 audio engine | Analog matrix, SGTL5000 DSP, RP2040 control |
| OPEN-005 Bluetooth | BM83 on a BT Audio 3 Click, behind a plastic window |
| OPEN-007 display and controls | 7 inch 800 x 480 RA8875, two encoders, four keys |
| OPEN-008 Tulpa target | RP2040 (`tulpa build --target rp2040`, Pico SDK) |
| OPEN-009 partitioning | Main board plus front control board |

## Open decisions

| ID | Decision | Required inputs |
|---|---|---|
| OPEN-001 | Initial product format | Combo, head, powered cabinet, or modular |
| OPEN-002 | Output power and load | Wattage, speaker impedance, supply |
| OPEN-003 | Channel count | Simultaneous independent inputs and buses |
| OPEN-004 | Audio engine | Processor, codec, DSP architecture, sample rate |
| OPEN-005 | Bluetooth architecture | Profiles, codecs, module, antenna |
| OPEN-006 | Inter-unit synchronization | Control-only, shared audio, or phase-coherent output |
| OPEN-007 | Display and controls | Display type/size, encoder and potentiometer count |
| OPEN-008 | Tulpa deployment target | Verified MCU/SoC and runtime/peripheral support |
| OPEN-009 | PCB partitioning | Single board or separate audio/control/power boards |
| OPEN-010 | Commercial requirements | Cost target, enclosure, service model, markets |

For each new decision, record alternatives, evidence, date, and consequences.
