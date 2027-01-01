# Rev A checks

Results of every check on the rev A design, as of January 1, 2027. Rerun them with the commands in `README.md`.

## Schematics and netlists

| Check | Main board | Front board |
|---|---|---|
| Tulpa electrical rules (`tulpa run eda/<board>.rav`) | 0 errors, 0 warnings, 223 parts | 0 errors, 0 warnings |
| Rail budgets (Tulpa) | +5V 15 W, +3V3 3.3 W, -5V_CP 0.3 W: all within | within |
| KiCad schematic = Tulpa board (`check_sch.py`) | 662 of 662 pins, 0 errors | 248 of 248 pins, 0 errors |
| KiCad PCB = Tulpa board (`check_pcb_nets.py`) | 685 pads, 0 net mismatches | 257 pads, 0 net mismatches |

## PCB design rules (KiCad 7 DRC)

| | Main board | Front board |
|---|---|---|
| Size and layers | 220 x 170 mm, 6 layers | 104 x 96 mm, 2 layers |
| Unconnected pads | **0** | **0** |
| Errors | **0** | **0** |
| Warnings | 51: 7 silkscreen overlaps, 34 vias and 10 short track stubs joined on one layer only (harmless; removing them breaks routing, so they stay) | 37: silkscreen and stub warnings |
| Plane layers | In1 ground and In4 24 V (PVDD) carry no signal tracks | - |

Design rules used (JLCPCB 6-layer capable): 0.15 mm tracks and gaps, vias 0.6/0.3 mm, fan-out vias 0.5/0.25 mm at the two fine-pitch QFN chips, 0.25 mm hole clearance. High-current copper is hand-drawn and locked (`power_tracks.py`): amplifier outputs and speaker lines 2 to 2.5 mm, 24 V entry 2.5 mm on both outer layers.

## Firmware (Tulpa 3.8)

| Check | Result |
|---|---|
| `tulpa check app.rav` | ok |
| `tulpa test tests/test_drivers.rav` | 8 passed, 0 failed |
| RP2040 build (`cmake`, Pico SDK 2.x, `PICO_BOARD=pico`) | `raven.uf2` built; SHA-256 in `firmware/raven/prebuilt/raven.uf2.sha256` |

## Case (3D Builds)

No overlaps between the boards, the Pico H, the screen, the connectors and the printed parts.

## Not checked here (check before ordering)

- Signal integrity and EMC of the class D output stage: follow TI's TAS5825M layout notes (SLOU542) and have the layout reviewed.
- Thermal behaviour of the TAS5825M at full power in the closed case.
- The BT Audio 3 Click part number and the screen's current stock: confirm with the seller.
- Have someone qualified check the whole design, the mains-side supply choice and the wiring before the first power-up.
