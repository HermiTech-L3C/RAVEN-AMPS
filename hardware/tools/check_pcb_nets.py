"""Check that every pad on the KiCad board carries the net the Tulpa board gives that pin.

    python3 tools/check_pcb_nets.py eda/<board>.board.json kicad/<board>/<board>.kicad_pcb
"""
import sys, json
import pcbnew
d = json.load(open(sys.argv[1]))
want = {}
for n in d['nets']:
    for p in n['pins']:
        want[p] = n['name']
b = pcbnew.LoadBoard(sys.argv[2])
bad = 0; seen = set()
for f in b.Footprints():
    for p in f.Pads():
        key = f.GetReference() + '.' + p.GetNumber()
        if not p.GetNumber():
            continue
        seen.add(key)
        w = want.get(key, '')
        if w != p.GetNetname() and not (w == '' and p.GetNetname().startswith('unconnected')):
            bad += 1
            if bad <= 20: print('  mismatch', key, 'board', p.GetNetname() or '-', 'tulpa', w or '-')
missing = [k for k in want if k not in seen]
for k in missing[:20]: print('  missing pad', k)
print(f'{sys.argv[2]}: {len(seen)} pads, {bad} net mismatches, {len(missing)} Tulpa pins without a pad')
sys.exit(1 if bad or missing else 0)
