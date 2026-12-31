<p align="center">
  <img src="image.png" alt="RAVEN AMPS" width="600">
</p>

<p align="center">
  <a href="#project-status"><img alt="Status" src="https://img.shields.io/badge/status-rev%20A%20ready%20to%20build-orange"></a>
  <a href="https://github.com/LoQiSeaking69/Tulpa"><img alt="Built with Tulpa" src="https://img.shields.io/badge/built%20with-Tulpa-6f42c1"></a>
  <img alt="Hardware" src="https://img.shields.io/badge/hardware-rev%20A%20PCBs%20routed-blue">
  <img alt="Firmware" src="https://img.shields.io/badge/firmware-Tulpa%201.0.0-6f42c1">
  <img alt="Prototype" src="https://img.shields.io/badge/prototype-not%20built-lightgrey">
  <a href="./docs"><img alt="Docs" src="https://img.shields.io/badge/docs-available-blue"></a>
  <!-- <a href="https://github.com/HermiTech-L3C/RAVEN-AMPS/actions"><img alt="Build" src="https://github.com/HermiTech-L3C/RAVEN-AMPS/actions/workflows/ci.yml/badge.svg"></a> -->
  <!-- <img alt="License" src="https://img.shields.io/badge/license-LICENSE_NAME-green"> -->
</p>

<h1 align="center">RAVEN AMPS</h1>

<p align="center">
  <strong>A Tulpa-native instrument amplification platform</strong><br>
  For JRA GUITARS | HermiTech Holdings LLC
</p>

---

RAVEN AMPS is a planned family of programmable, multi-channel instrument amplifiers. The platform targets wired and Bluetooth audio inputs, independent per-channel processing, cross-channel routing, noise management, channel balancing, synchronized control, a color display, and physical rotary controls.

The defining engineering objective is to design the PCB and develop all product software and firmware in [Tulpa](https://github.com/LoQiSeaking69/Tulpa).

> [!IMPORTANT]
> **Project status: rev A ready to build and test.** The repo holds the first complete head: two routed PCBs with Gerbers, drill, placement and BOM files, the case CAD, a full bill of materials and the Tulpa firmware that runs everything, screen included. No head has been built yet, so nothing here is measured. Have the design reviewed before you order, then build and test it with [docs/BUILD.md](docs/BUILD.md).

## Rev A at a glance

| | |
|---|---|
| Format | Compact head, 364 x 238 x 136 mm, about 2.1 kg, external 24 V 160 W supply |
| Processor | RP2040 on a plug-in Raspberry Pi Pico H, running the Tulpa firmware in `firmware/raven` |
| Screen | 7 inch 800 x 480 TFT on an RA8875 driver, drawn by Tulpa |
| Inputs | Four 1/4 inch high-impedance inputs, Bluetooth audio (BM83) |
| Routing | Each input to a stereo bus with its own level and pan (two PGA4311), summed in analog |
| Processing | SGTL5000: five-band EQ and limiter; per-channel noise gates in Tulpa |
| Output | TAS5825M, two bridged channels at 24 V on speakON, plus balanced XLR line out |
| Controls | Two lit encoders, MENU, BACK, HOME, lit POWER key |
| Protection | Fuse and reverse clamp at the inlet; supply, temperature and amplifier fault checks that hold the speakers muted |

![RAVEN AMPS rev A](cad/images/overview.png)

## Table of Contents

- [Product Objectives](#product-objectives)
- [System Concept](#system-concept)
- [Engineering Principles](#engineering-principles)
- [Documentation](#documentation)
- [Project Status](#project-status)
- [Roadmap Checklist](#roadmap-checklist)
- [Source of Truth](#source-of-truth)

## Product Objectives

| Area | Objective |
|---|---|
| Sources | Guitars, basses, keyboards, synthesizers, electronic drums, and other compatible instrument or audio sources |
| Inputs | Wired instrument and line-level inputs; compatible Bluetooth audio; wireless device control |
| Channels | Multiple independently configurable channels with routing, linking, splitting, and mixing |
| Signal quality | Gain staging, balancing, metering, clipping indication, noise gate/expander, filtering, hum mitigation, diagnostics |
| Interface | Color display, rotary encoders, buttons, recallable presets |
| Coordination | Settings synchronized across channels and compatible RAVEN units |
| Software | Tulpa for application logic, firmware, device control, state machines, configuration, and diagnostics |

## System Concept

| Path | Flow |
|---|---|
| Audio | Wired/Bluetooth sources → input conditioning → ADC/audio codec → channel processing and routing → DAC → power amplifier → speaker/output |
| Control | Display, physical controls, and Bluetooth control → Tulpa firmware → channel configuration, DSP parameters, routing, diagnostics |

**Synchronization note:** coordinated control is distinct from synchronized audio. Sample-accurate multi-amplifier playback requires a deterministic audio transport and clocking strategy. Bluetooth control alone cannot provide it.

This is a logical concept, not a finalized circuit topology.

## Engineering Principles

1. **Tulpa-first:** all product software and firmware are intended to be authored in Tulpa. Compiler, runtime, peripheral, audio, and Bluetooth capabilities must be verified before any implementation claim.
2. **Wired performance baseline:** wired inputs are the reference for low-latency live playing. Bluetooth audio latency must be measured.
3. **Separated signal domains:** sensitive analog audio, digital processing, RF, and high-current power stages are kept partitioned.
4. **Deterministic behavior:** routing, mute, preset transitions, synchronization, and fault handling require defined state transitions.
5. **Hardware-backed protection:** critical power-stage and speaker protection cannot rely on firmware alone.
6. **Evidence-based claims:** latency, noise, power, thermal, and synchronization figures are published only after testing.

## Documentation

| Document | Contents |
|---|---|
| [ARCHITECTURE](docs/ARCHITECTURE.md) | Subsystem boundaries and signal/control flow |
| [HARDWARE](docs/HARDWARE.md) | PCB, component, power, and interface requirements |
| [AUDIO](docs/AUDIO.md) | Channel model, DSP, routing, noise, and balancing |
| [BLUETOOTH](docs/BLUETOOTH.md) | Bluetooth audio, control, and synchronization |
| [SAFETY](docs/SAFETY.md) | Electrical, thermal, speaker, and firmware safety |
| [ROADMAP](docs/ROADMAP.md) | Development stages and acceptance gates |
| [DECISIONS](docs/DECISIONS.md) | Architecture decisions and open questions |
| [CAD](cad/README.md) | Enclosure and part designs: STEP, print files and Partdown source |
| [Hardware](hardware/README.md) | Rev A boards: Tulpa board source, KiCad projects, fab files, BOM |
| [BOM](hardware/bom/RAVEN-AMPS_BOM.md) | Every part for one head, with part numbers and prices |
| [Firmware](firmware/raven/README.md) | Tulpa firmware: drivers, screen UI, protection, build and flash |
| [BUILD](docs/BUILD.md) | Ordering, assembly, wiring, power-up and test procedure |

## Project Status

| Milestone | State |
|---|---|
| Product identity and direction | ✅ Documented |
| Initial system and subsystem requirements | ✅ Documented |
| Product format and target power | ✅ Head, 2 x bridged TAS5825M at 24 V |
| Channel count and supported input classes | ✅ Four instrument inputs plus Bluetooth |
| Tulpa embedded deployment verification | ✅ RP2040 build of the firmware (raven.uf2) |
| Processor, codec, Bluetooth module, display, power stage selection | ✅ RP2040, SGTL5000, BM83, RA8875 7 inch, TAS5825M |
| Schematics and PCB design files | ✅ Rev A drawn and routed; ⬜ independent review |
| Tulpa firmware and control software | ✅ 1.0.0, tested on the Tulpa simulator; ⬜ on hardware |
| Prototype build and validation | ⬜ Open |
| Audio, thermal, reliability, and compliance testing | ⬜ Open |

## Roadmap Checklist

- [x] Product identity and direction documented
- [x] Initial system and subsystem requirements documented
- [x] Decide initial product format and target power
- [x] Set channel count and supported input classes
- [x] Verify Tulpa embedded deployment capabilities
- [x] Select processor, codec, Bluetooth module, display, and power stage
- [x] Produce schematics and PCB design files (rev A)
- [ ] Independent review of the rev A schematics and layout
- [x] Implement Tulpa firmware and control software (1.0.0)
- [ ] Build and validate a prototype
- [ ] Complete audio, thermal, reliability, and compliance testing

## Source of Truth

RAVEN AMPS is the engineering source of truth for the product developed for **JRA GUITARS**. A feature is not complete until it is implemented, tested, and tied to a known hardware and firmware revision.
