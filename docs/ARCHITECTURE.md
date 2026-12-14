# System Architecture

**Status:** Proposed logical architecture  
**Software and firmware target:** Tulpa

## Goals

RAVEN AMPS is a modular instrument-amplification platform supporting multiple instrument types, wired and Bluetooth sources, independent channels, cross-channel routing, noise management, and coordinated operation.

## Subsystems

| Subsystem | Responsibility |
|---|---|
| Input interface | Wired instrument, line-level, and wireless audio sources |
| Analog front end | Input impedance, buffering, gain, filtering, and protection |
| Audio conversion | ADC/DAC interfaces and clock configuration |
| Audio engine | Channel processing, mixing, routing, metering, and output management |
| Bluetooth audio | Reception of compatible wireless audio |
| Bluetooth control | Pairing, configuration, remote commands, and status |
| Synchronization manager | Coordinated channel and multi-unit operation |
| User interface | Color display, dials/encoders, buttons, menus, and meters |
| System supervisor | Startup, fault handling, power/thermal monitoring, and safe mute |
| Preset manager | Configuration storage, validation, and recall |

## Signal flow

Candidate digital path:

Source → input conditioning → ADC → channel processing → routing/mixer → DAC → power stage → speaker or line output.

An analog bypass may be considered where justified by latency, noise, or product requirements. The schematic must identify analog, digital, and hybrid paths explicitly.

## Channel model

Each channel should define:
- Input source and input class
- Input trim and gain
- Mute and solo state
- Noise gate/expander settings
- Filters and equalization
- Dynamics processing where supported
- Channel level and metering
- Routing destinations and bus assignments

The engine must maintain headroom when multiple channels are mixed.

## Cross-channel routing

Required routing patterns include one-to-one, one-to-many, many-to-one mixing, linked controls, independent output buses, and preset-defined routing scenes. Invalid feedback loops must be rejected unless deliberately designed, bounded, and protected. Apply routing changes at safe audio boundaries to avoid clicks and transient level changes.

## Synchronization levels

1. **Control synchronization:** shared presets, mute, gain, or routing commands.
2. **Transport synchronization:** streams share a stable timing relationship.
3. **Sample synchronization:** outputs align to a common clock for phase-coherent audio.

Bluetooth control can coordinate settings but does not provide sample-accurate audio synchronization. Multi-unit synchronized audio requires a deterministic transport and clock strategy.

## Real-time boundary

The audio path has bounded latency and processing deadlines. Display refresh, storage, logging, pairing, and remote control must not starve audio processing. Benchmark the selected processor, codec, sample rate, buffers, DSP workload, and Tulpa runtime together.

## Fault states

Define explicit states for boot/self-test, ready, active audio, pairing, preset transition, thermal warning, output fault, audio-engine fault, storage fault, safe mute, and shutdown. Critical faults should trigger a hardware-supported mute or shutdown path wherever possible.

This document defines logical boundaries only. Processor, codec, DSP, Bluetooth module, power amplifier, PCB topology, and measured performance remain undecided.
