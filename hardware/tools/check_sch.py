#!/usr/bin/env python3
"""Electrical rule check for a generated schematic (KiCad 7's kicad-cli has no ERC).

1. The netlist KiCad reads back from the schematic must equal the Tulpa netlist pin for pin.
2. Pin-type rules on every net: a power input needs a power output or a power flag; two
   outputs or two power outputs may not share a net (listed exceptions aside); no pin is left
   unconnected unless the Tulpa file marked it as unused.

    python3 check_sch.py board.json board.kicad_sch kicad_netlist.net [--allow NET ...]
"""
import json, sys, os, collections
sys.path.insert(0, os.path.dirname(__file__))
from sexp import parse, find, find1

def main():
    src, schf, netf = sys.argv[1], sys.argv[2], sys.argv[3]
    allow = set(sys.argv[sys.argv.index('--allow') + 1:]) if '--allow' in sys.argv else set()
    d = json.load(open(src))
    want = {}
    for p in d['parts']:
        for pin in p['pins']:
            if pin['net'] is not None:
                want[(p['ref'], pin['name'])] = pin['net']
    # nets that carry a power flag (KiCad leaves power symbols out of the netlist)
    sch = parse(open(schf).read())
    flag_at = {(round(float(find1(s, 'at')[1]), 3), round(float(find1(s, 'at')[2]), 3))
               for s in find(sch, 'symbol') if find1(s, 'lib_id') and find1(s, 'lib_id')[1] == 'power:PWR_FLAG'}
    flagged_nets = {l[1] for l in find(sch, 'label')
                    if (round(float(find1(l, 'at')[1]), 3), round(float(find1(l, 'at')[2]), 3)) in flag_at}
    nl = parse(open(netf).read())
    got, types, members = {}, {}, collections.defaultdict(list)
    for net in find(find1(nl, 'nets'), 'net'):
        name = find1(net, 'name')[1].lstrip('/')
        for node in find(net, 'node'):
            ref, pin = find1(node, 'ref')[1], find1(node, 'pin')[1]
            pt = find1(node, 'pintype')
            t = pt[1] if pt else 'passive'
            if name.startswith('unconnected-') or name.startswith('Net-('):
                if t.endswith('+no_connect') or t == 'no_connect':
                    continue
            got[(ref, pin)] = name
            types[(ref, pin)] = t
            members[name].append((ref, pin, t))
    errors, warnings = [], []
    for key, net in want.items():
        g = got.get(key)
        if g != net:
            errors.append(f'{key[0]}.{key[1]}: Tulpa net {net}, schematic net {g}')
    for key, net in got.items():
        if key[0].startswith('#'):
            continue
        if key not in want and not net.startswith('unconnected-'):
            errors.append(f'{key[0]}.{key[1]} is on {net} in the schematic but unconnected in Tulpa')
        if net.startswith('unconnected-') and not types[key].endswith('no_connect'):
            errors.append(f'{key[0]}.{key[1]} ({types[key]}) is unconnected')
    for net, ms in members.items():
        if net.startswith('unconnected-'):
            continue
        ts = [t.split('+')[0] for _, _, t in ms]
        flagged = net in flagged_nets
        if 'power_in' in ts and 'power_out' not in ts and not flagged:
            errors.append(f'net {net}: power input with no source or power flag')
        if ts.count('output') + ts.count('power_out') > 1 and net not in allow:
            errors.append(f'net {net}: {ts.count("output")} outputs and {ts.count("power_out")} power outputs drive it')
        real = [m for m in ms if not m[0].startswith('#')]
        if len(real) == 1:
            warnings.append(f'net {net}: one connection ({real[0][0]}.{real[0][1]})')
    for w in warnings: print('  warning:', w)
    for e in errors: print('  ERROR:', e)
    n_pins = len([k for k in got if not k[0].startswith('#')])
    print(f'{d["board"]}: {len(want)} connected pins in Tulpa, {n_pins} in the schematic; {len(errors)} errors, {len(warnings)} warnings')
    sys.exit(1 if errors else 0)

if __name__ == '__main__':
    main()
