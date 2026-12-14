# Electrical, Audio, and Firmware Safety

**Status:** Mandatory design constraints.

RAVEN AMPS combines power electronics, audio inputs, wireless circuitry, and user-accessible controls. Safety must be designed into hardware and firmware from the beginning.

## Electrical safety

- Decide whether the product uses an external certified supply or contains mains circuitry.
- If mains voltage is present inside the enclosure, obtain qualified safety review and design to applicable standards before energizing prototypes.
- Provide fusing, overcurrent protection, reverse-polarity protection where applicable, and suitable insulation/clearance.
- Keep hazardous voltages inaccessible during normal use and service.
- Label connectors, supply polarity, ratings, and warnings.
- Never rely on a software state machine as the only electrical protection.

## Power amplifier and speaker protection

Design for the specified speaker load and supply. Evaluate overcurrent/short-circuit protection, thermal shutdown, DC output fault detection, undervoltage behavior, startup/shutdown pop suppression, output mute, and safe behavior when a speaker is disconnected or an unsupported load is attached.

Do not connect an unverified prototype output stage to a valuable speaker cabinet.

## Audio safety

- Start in a muted, bounded-gain state.
- Prevent unexpected high output after boot, preset recall, reconnection, or recovery.
- Bound gain, EQ, routing, and output parameters.
- Avoid sudden level jumps during crossfades or channel linking.
- Make mute and emergency output-disable behavior deterministic.
- Test into an appropriately rated dummy load before loudspeakers.

## Firmware safety

Tulpa firmware should define explicit operating states and transitions. Safety-relevant controls must not depend on noncritical display, storage, or Bluetooth tasks. On reset, watchdog event, audio-engine failure, or critical sensor fault, hardware should default to a safe output state wherever the circuit permits.

## Prototype sequence

1. Review schematic and PCB design rules.
2. Inspect assembly, polarity, soldering, and connectors.
3. Power logic rails from a current-limited supply with amplifier output disabled.
4. Verify rails, reset, clocks, and temperature sensing.
5. Test input and codec paths at low signal levels.
6. Test output stage into a rated dummy load.
7. Verify protection and fault handling.
8. Connect speakers only after electrical and thermal checks pass.

## Compliance

Determine applicable product safety, EMC, RF, and environmental requirements for intended markets. A pre-certified radio module does not certify the finished amplifier. Compliance claims require applicable testing and approvals.
