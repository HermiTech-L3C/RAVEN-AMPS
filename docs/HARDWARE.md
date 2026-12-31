# Hardware and PCB Requirements

**Status:** Requirements baseline. Rev A meets it with the boards in [`hardware/`](../hardware/README.md); parts are chosen and listed in the [BOM](../hardware/bom/RAVEN-AMPS_BOM.md).

## Design objective

Create a custom PCB system for a programmable multi-instrument amplifier with wired and Bluetooth sources, multiple audio channels, cross-channel routing, a color display, rotary controls, noise management, and safe output control.

Tulpa is the intended firmware and software language. Schematic capture, PCB layout, fabrication data, and electrical validation still require appropriate EDA and engineering workflows.

## Functional blocks

| Block | Requirements |
|---|---|
| Instrument input | High-impedance option, low-noise buffer, gain range, input protection |
| Line input | Defined nominal/max level, impedance, and overload behavior |
| Bluetooth | Audio-capable receiver plus control connectivity |
| Audio conversion | ADC/DAC or codec selected for channel count, sample rate, dynamic range, and clocking |
| Processor | Runs Tulpa firmware and meets real-time control/audio requirements |
| User interface | Color display, rotary encoders or potentiometers, buttons, indicators |
| Output stage | Power amplifier matched to supply, speaker impedance, and thermal envelope |
| Power subsystem | Protected power entry, regulated rails, sequencing, filtering, monitoring |
| Protection | Thermal, overcurrent, short-circuit, DC fault, undervoltage, speaker mute |
| Expansion | Service, debug, and future module interfaces |

## PCB partitioning

Evaluate separate audio, control, and power boards or clearly separated PCB zones. Keep high-current switching and amplifier output paths away from sensitive high-impedance input circuitry. Establish grounding and return-current strategy before routing.

## Layout requirements

- Short, controlled analog signal paths.
- Separate switching/high-current loops from low-level audio.
- Keep high-impedance nodes away from RF, display clocks, and switching regulators.
- Follow reference layouts for codec, amplifier, RF, and power components.
- Provide test points for rails, clocks, reset, debug, audio, and fault signals.
- Include connector labels, polarity, pin-one indicators, mounting, thermal, and service constraints.

## RF requirements

Follow the selected module's antenna keep-out, feed, grounding, and enclosure guidance. Position the antenna away from power-amplifier wiring, switching inductors, and noisy display interfaces. A pre-certified radio module does not automatically certify the complete product.

## Power and thermal requirements

The power architecture cannot be selected until output power, speaker load, supply source, enclosure, and duty cycle are defined. Document input voltage/current, all supply rails, inrush, fuse strategy, thermal dissipation, heatsinking, brownout behavior, and speaker protection.

Do not choose a power amplifier from headline wattage alone. Review continuous output, load impedance, distortion, thermal limits, supply requirements, and protection behavior in the datasheet.

## Hardware deliverables

- System block diagram
- Schematic source and PDF exports
- PCB source and fabrication outputs
- BOM with manufacturer part numbers
- Assembly drawings and connector pinout
- Design-rule/electrical-rule check reports
- Power and thermal calculations
- Bring-up and test procedures
- Hardware revision history

No MCU, codec, Bluetooth module, display, regulator, or power amplifier is approved yet. Record selections and supporting evidence in DECISIONS.md.
