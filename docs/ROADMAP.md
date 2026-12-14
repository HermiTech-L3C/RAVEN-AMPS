# Development Roadmap

**Status:** Planning baseline. Stages close only with documented evidence.

## 1 — Product definition
- [x] Establish RAVEN AMPS identity and JRA GUITARS relationship.
- [x] Establish Tulpa as intended software and firmware language.
- [x] Define initial wired/Bluetooth, multi-channel, cross-channel, noise, balancing, display, and dial requirements.
- [ ] Choose product format: combo, head, powered cabinet, or modular platform.
- [ ] Define output power, speaker impedance, channel count, and instrument classes.
- [ ] Define cost, serviceability, and manufacturing constraints.

**Gate:** Approved requirements and measurable performance targets.

## 2 — Feasibility and component selection
- [ ] Inspect current Tulpa compiler/runtime targets and embedded deployment workflow.
- [ ] Verify GPIO, SPI, I²C, I²S/TDM, ADC/DAC, DMA, timers, interrupts, storage, and Bluetooth options.
- [ ] Select processor and audio codec/DSP architecture.
- [ ] Select Bluetooth audio/control solution.
- [ ] Select display, encoders, power supply, and power amplifier.
- [ ] Complete power, thermal, latency, and cost budgets.

**Gate:** Datasheet-backed component shortlist and Tulpa capability matrix.

## 3 — Architecture and circuit design
- [ ] Freeze channel count and signal flow.
- [ ] Define analog/digital boundaries and clocking.
- [ ] Define routing graph and preset schema.
- [ ] Produce block diagram and schematics.
- [ ] Review power, grounding, RF, thermal, and protection.
- [ ] Complete schematic checks and design review.

**Gate:** Reviewed schematic package and PCB placement plan.

## 4 — PCB and prototype
- [ ] Create PCB layout and fabrication package.
- [ ] Complete design-rule checks.
- [ ] Produce BOM and assembly drawings.
- [ ] Fabricate and assemble revision A.
- [ ] Perform staged low-voltage bring-up.
- [ ] Record faults, rework, and revision changes.

**Gate:** Verified prototype with documented electrical checks.

## 5 — Tulpa firmware and software
- [ ] Establish reproducible Tulpa build and flashing workflow.
- [ ] Implement startup, diagnostics, and fault-state management.
- [ ] Implement hardware abstraction and peripheral drivers using supported Tulpa facilities.
- [ ] Implement display, dial, and button handling.
- [ ] Implement codec and channel-control interfaces.
- [ ] Implement routing, mixing, metering, and DSP controls.
- [ ] Implement Bluetooth audio/control integration.
- [ ] Implement presets, persistence, and multi-unit control.

**Gate:** Reproducible firmware build and hardware-in-loop results. Product firmware/application logic remains Tulpa-authored.

## 6 — Audio validation
- [ ] Verify wired instrument and line inputs.
- [ ] Measure noise floor, SNR, frequency response, and THD+N.
- [ ] Validate channel isolation and cross-channel routing.
- [ ] Validate noise processing without unacceptable artifacts.
- [ ] Measure wired and Bluetooth latency separately.
- [ ] Validate multi-unit control and audio synchronization separately.
- [ ] Verify thermal and speaker protection.

**Gate:** Test report against approved product targets.

## 7 — Productization
- [ ] Design enclosure, control panel, display window, and service access.
- [ ] Complete mechanical and thermal validation.
- [ ] Complete EMC/RF and applicable safety compliance testing.
- [ ] Create assembly, repair, calibration, and QA procedures.
- [ ] Prepare user and service documentation.
- [ ] Conduct pilot evaluation with JRA GUITARS.

**Gate:** Release candidate approved for controlled shop evaluation.

## 8 — Release and iteration
- [ ] Tag hardware and firmware revisions.
- [ ] Publish compatibility and measured performance.
- [ ] Establish warranty, repair, and update process.
- [ ] Track field feedback and defects.
- [ ] Plan future models and expansion modules.

**Rule:** A feature is not complete because it is described or represented by a placeholder. Completion requires implementation, test evidence, and a known hardware/firmware revision.
