#!/usr/bin/env bash
# Writes fabrication and assembly outputs for one board with KiCad 7's kicad-cli.
# Usage: tools/fab.sh main_board   (run from hardware/)
set -euo pipefail
name="$1"
pcb="kicad/$name/$name.kicad_pcb"
out="fab/$name"
# Put the drill and placement origin at the board's lower-left corner
python3 - "$pcb" <<'PY'
import sys, pcbnew
b = pcbnew.LoadBoard(sys.argv[1])
bb = b.GetBoardEdgesBoundingBox()
o = pcbnew.VECTOR2I(bb.GetX(), bb.GetBottom())
ds = b.GetDesignSettings()
if ds.GetAuxOrigin() != o:
    ds.SetAuxOrigin(o); b.Save(sys.argv[1])
PY
rm -rf "$out"; mkdir -p "$out/gerbers"
layers=$(python3 - "$pcb" <<'PY'
import sys, re
s = open(sys.argv[1]).read()
cu = re.findall(r'\(\d+ "((?:F|B|In\d+)\.Cu)" (?:signal|power)\)', s)
print(",".join(cu + ["F.Paste","B.Paste","F.Silkscreen","B.Silkscreen","F.Mask","B.Mask","Edge.Cuts"]))
PY
)
kicad-cli pcb export gerbers --use-drill-file-origin --layers "$layers" --subtract-soldermask --no-protel-ext -o "$out/gerbers/" "$pcb" >/dev/null
kicad-cli pcb export drill --drill-origin plot --format excellon --excellon-separate-th --generate-map --map-format pdf -o "$out/gerbers/" "$pcb" >/dev/null
kicad-cli pcb export pos --side both --format csv --units mm --use-drill-file-origin -o "$out/${name}_cpl.csv" "$pcb" >/dev/null
kicad-cli pcb export pdf --layers "F.Cu,F.Silkscreen,Edge.Cuts" -o "$out/${name}_top.pdf" "$pcb" >/dev/null
kicad-cli pcb export pdf --layers "B.Cu,B.Silkscreen,Edge.Cuts" --mirror -o "$out/${name}_bottom.pdf" "$pcb" >/dev/null
kicad-cli sch export pdf -o "$out/${name}_schematic.pdf" "kicad/$name/$name.kicad_sch" >/dev/null
kicad-cli pcb export step --subst-models -f -o "$out/${name}.step" "$pcb" >/dev/null 2>&1 || echo "step export skipped"
(cd "$out" && zip -qr "${name}_gerbers.zip" gerbers)
ls "$out" "$out/gerbers"
