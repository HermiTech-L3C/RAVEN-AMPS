# Audio Engine, Routing, and Noise Management

**Status:** Functional requirements; DSP implementation pending.

## Objective

Provide an audio engine for different instrument classes with independent channels, cross-channel routing, level balancing, and practical noise management. The selected processor, codec, and Tulpa runtime must be benchmarked before real-time DSP capability is claimed.

## Channel signal chain

A configurable channel may include:
1. Input selection
2. Input trim and gain
3. High-pass/low-pass filtering
4. Noise gate or expander
5. Equalization
6. Dynamics processing
7. Channel level
8. Routing and bus assignment
9. Metering and clipping detection

Processing order should be configurable only where technically safe. Presets should identify the instrument/input class for which their gain and EQ assumptions were created.

## Cross-channel capabilities

- Independent channels and settings
- Linked controls across selected channels
- Source splitting to multiple channels
- Multiple sources mixed into a destination
- Channel-to-bus assignment
- Per-bus level and mute
- Solo and monitor modes
- Preset-defined routing scenes

Mixing must preserve headroom. Summing correlated signals can increase peak level; implement gain management and clipping detection.

## Balancing

- **Input trim:** normalize source level before processing.
- **Channel gain:** set channel operating level.
- **Mix balance:** set relative contribution to a shared bus.
- **Pan:** stereo positioning where the model supports stereo.
- **Output level:** control final bus or amplifier feed.

Where practical, provide pre- and post-processing meters and identify the stage where clipping occurs.

## Noise management

Electrical measures:
- Appropriate input impedance and low-noise buffering
- Shielding and enclosure grounding
- Controlled analog/digital return paths
- Power filtering and decoupling
- RF isolation and antenna placement
- Suitable connectors and cable strategy

DSP measures:
- Adjustable noise gate/expander
- High-pass and notch filtering
- Hum-frequency analysis and optional notch filters
- Broadband noise reduction only where latency and artifacts are acceptable
- Input activity and noise-floor diagnostics

Noise reduction must preserve sustain, pick attack, note decay, and quiet passages. Provide threshold, attack, hold, release, and bypass controls where supported.

## Latency and synchronization

Measure end-to-end latency from input to output, including conversion, buffering, processing, and conversion back to analog. Measure Bluetooth latency separately.

Distinguish shared control settings, shared audio content, clock synchronization, and sample alignment/phase coherence. Do not claim synchronized audio merely because units share a preset.

## Test metrics

Record frequency response, noise floor, SNR, THD+N, input impedance, maximum input level, channel separation/crosstalk, gain range, channel matching, wired latency, Bluetooth latency, inter-channel timing skew, and noise-gate behavior. Include test setup, sample rate, load, bandwidth, weighting, and equipment.
