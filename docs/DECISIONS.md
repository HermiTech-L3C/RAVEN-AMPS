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
