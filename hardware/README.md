# RAVEN AMPS hardware, rev A

Two boards, both written as Tulpa code with `std/eda` and turned into KiCad 7 projects, Gerbers and a full BOM.

| Board | Size | What's on it |
|---|---|---|
| Main board | 220 x 170 mm, 6 layers (signal, ground, signal, signal, ground with a 24 V area, signal) | 24 V entry (fuse, reverse and surge clamp), 5 V buck, 3.3 V and -5 V rails; sockets for a Raspberry Pi Pico H (RP2040 with its own flash, USB, BOOTSEL and SWD) plus a RESET button; four high-impedance input buffers (OPA1678); two PGA4311 level chips as the routing matrix; summing amps; SGTL5000 codec; TAS5825M 2 x BTL power stage at 24 V with its output filters; MCP3008 meter ADC; mikroBUS sockets for the BT Audio 3 Click (BM83); headers for the screen, front board, inputs, line out and speakers |
| Front board | 104 x 96 mm, 2 layers | Two encoders, MENU, BACK, HOME and POWER keys, three RGB light rings driven by a PCA9685 |

The screen is an Adafruit 2353 (7 inch, 800 x 480) on an Adafruit 1590 RA8875 driver board, run by Tulpa over SPI. Every chip on both boards is driven by the Tulpa firmware in `firmware/raven`.

## Folders

| Folder | Contents |
|---|---|
| `eda/` | **Source of truth.** `main_board.rav`, `front_board.rav` (every part, net and part number, in Tulpa), `lib/kit.rav`, `bom.rav`. Running a board file checks it (std/eda ERC and power budget) and writes `<board>.board.json`, `.net` and `_bom.csv` |
| `kicad/` | KiCad 7 projects made from the Tulpa boards: schematic, routed PCB, DRC report |
| `layout/` | Board outlines, fixed connector positions, placement groups, locked power tracks, zones and net classes for each PCB |
| `fab/` | Ready to order: Gerbers and drill (`*_gerbers.zip`), pick-and-place (`*_cpl.csv`), top and bottom PDFs, schematic PDF, board STEP |
| `bom/` | `RAVEN-AMPS_BOM.md` and `.csv` (the whole head) and a PCB-assembly BOM per board |
| `tools/` | The Python steps that turn Tulpa's board JSON into KiCad and run the checks |

## Rebuilding everything

Needs Tulpa, KiCad 7 (with its Python module), Java 17+ and Freerouting 2.1.

```
cd hardware/eda
tulpa run main_board.rav && tulpa run front_board.rav && tulpa run bom.rav
cd ..
for b in main_board front_board; do
  python3 tools/kicad_sch_from_tulpa.py eda/$b.board.json kicad/$b/$b.kicad_sch
  kicad-cli sch export netlist --format kicadsexpr -o /tmp/$b.net kicad/$b/$b.kicad_sch
  python3 tools/check_sch.py eda/$b.board.json kicad/$b/$b.kicad_sch /tmp/$b.net --allow -5V_CP
  python3 tools/kicad_pcb_from_tulpa.py eda/$b.board.json layout/$b.json kicad/$b/$b.kicad_pcb
  python3 tools/check_pcb_nets.py eda/$b.board.json kicad/$b/$b.kicad_pcb
  python3 tools/power_tracks.py kicad/$b/$b.kicad_pcb layout/$b.json
  python3 tools/route_pcb.py kicad/$b/$b.kicad_pcb layout/$b.json --minutes 40 --threads 4
  # connections the router's time left open: A* on the routed board, from each pin's escape via
  FINISH_NODES=25000000 python3 tools/finish_route.py kicad/$b/$b.kicad_pcb layout/$b.json --rounds 3 --no-ripup
  tools/fab.sh $b
done
```

`check_sch.py` proves the KiCad schematic connects exactly the pins the Tulpa board connects, and checks pin types. `check_pcb_nets.py` proves every pad on the PCB carries the net Tulpa gives it. `power_tracks.py` lays the hand-drawn high-current copper from the layout (amplifier outputs and speaker lines 2 to 2.5 mm, 24 V entry) as locked tracks. `route_pcb.py` autoroutes the rest with Freerouting (plane layers are marked as power layers, so no signal crosses them), pours the planes and writes `kicad/<board>/<board>.drc.rpt`. `finish_route.py` closes what the router's time left open.

## Checks on rev A

See `CHECKS.md` for the latest results of every check.

Building and testing a head: `docs/BUILD.md`.
