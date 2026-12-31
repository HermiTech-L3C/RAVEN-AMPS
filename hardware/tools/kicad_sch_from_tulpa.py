#!/usr/bin/env python3
"""Write a KiCad 7 schematic from a Tulpa std/eda board (<name>.board.json, made by hardware/eda/*.rav).

Every part is placed from the stock KiCad library, one cluster per placement group, and every
pin gets a net label at its end (or a no-connect flag), so the schematic carries exactly the
Tulpa netlist. Power flags mark each net that feeds power pins.

    python3 kicad_sch_from_tulpa.py main_board.board.json out/main_board.kicad_sch
"""
import json, sys, uuid, math, copy
sys.path.insert(0, __import__('os').path.dirname(__file__))
from sexp import parse, dump, find, find1, Sym
import kicadlib

U = lambda: str(uuid.uuid5(uuid.NAMESPACE_URL, 'raven:' + str(next(_ctr))))
_ctr = iter(range(10**9))

def flat_symbol(lib_id):
    lib, name = lib_id.split(':')
    top, body = kicadlib.symbol(lib, name)
    s = copy.deepcopy(body)
    base = s[1]
    s[1] = lib_id
    # child properties override the base's
    if top is not body:
        props = {p[1]: p for p in find(top, 'property')}
        s = [e if not (isinstance(e, list) and e and e[0] == 'property' and e[1] in props) else copy.deepcopy(props[e[1]]) for e in s]
        have = {p[1] for p in find(s, 'property')}
        for k, p in props.items():
            if k not in have:
                s.insert(2, copy.deepcopy(p))
        s = [e for e in s if not (isinstance(e, list) and e and e[0] == 'extends')]
    for sub in find(s, 'symbol'):
        if sub[1].startswith(base + '_'):
            sub[1] = name + sub[1][len(base):]
    return s

def units_of(lib_id):
    lib, name = lib_id.split(':')
    ps = kicadlib.pins(lib, name)
    units = sorted({p['unit'] for p in ps if p['unit'] > 0}) or [1]
    return ps, units

def pin_types(lib_id):
    lib, name = lib_id.split(':')
    return {p['number']: p['type'] for p in kicadlib.pins(lib, name)}

def bbox(ps):
    xs = [p['x'] for p in ps] or [0]; ys = [p['y'] for p in ps] or [0]
    return min(xs), max(xs), min(ys), max(ys)

def main(src, dst):
    d = json.load(open(src))
    name = d['board']
    parts = d['parts']
    net_of = {}
    for p in parts:
        for pin in p['pins']:
            net_of[(p['ref'], pin['name'])] = pin['net']
    root = str(uuid.uuid5(uuid.NAMESPACE_URL, 'raven-root:' + name))
    libs = {}
    items = []
    # group order as written in the Tulpa file
    groups = []
    for p in parts:
        g = d['groups'][p['ref']]
        if g not in groups: groups.append(g)
    x0, y0 = 30.0, 40.0
    col_x, col_y, row_h = x0, y0, 0.0
    W = 1100.0
    power_nets = {n['name'] for n in d['nets'] if n['kind'] in ('power', 'ground')}
    powered = set()
    for g in groups:
        # group title
        items.append(['text', g.replace('_', ' ').upper(), ['at', col_x, col_y - 8, 0],
                      ['effects', ['font', ['size', 3, 3], Sym('bold')], ['justify', Sym('left')]], ['uuid', U()]])
        for p in [q for q in parts if d['groups'][q['ref']] == g]:
            lib_id = d['symbols'][p['ref']]
            if lib_id not in libs:
                libs[lib_id] = flat_symbol(lib_id)
            ps, units = units_of(lib_id)
            types = {q['number']: q['type'] for q in ps}
            for u in units:
                ups = [q for q in ps if q['unit'] in (0, u)]
                xmin, xmax, ymin, ymax = bbox(ups)
                longest = max([len(net_of.get((p['ref'], q['number'])) or '') for q in ups] + [4])
                pad = 3 + longest * 1.3
                w = (xmax - xmin) + 2 * pad + 6
                h = (ymax - ymin) + 16
                if col_x + w > W:
                    col_x = x0; col_y += row_h + 14; row_h = 0
                # snap to the 1.27 mm grid
                sx = round((col_x + pad - xmin) / 1.27) * 1.27
                sy = round((col_y + 6 + ymax) / 1.27) * 1.27
                col_x += w; row_h = max(row_h, h)
                fields = [
                    ['property', 'Reference', p['ref'], ['at', sx, sy - ymax - 3, 0], ['effects', ['font', ['size', 1.27, 1.27]]]],
                    ['property', 'Value', p['value'], ['at', sx, sy - ymin + 3, 0], ['effects', ['font', ['size', 1.27, 1.27]]]],
                    ['property', 'Footprint', d['footprints'][p['ref']], ['at', sx, sy, 0], ['effects', ['font', ['size', 1.27, 1.27]], Sym('hide')]],
                    ['property', 'Datasheet', '', ['at', sx, sy, 0], ['effects', ['font', ['size', 1.27, 1.27]], Sym('hide')]],
                    ['property', 'MPN', d['mpns'][p['ref']], ['at', sx, sy, 0], ['effects', ['font', ['size', 1.27, 1.27]], Sym('hide')]],
                    ['property', 'Manufacturer', d['manufacturers'][p['ref']], ['at', sx, sy, 0], ['effects', ['font', ['size', 1.27, 1.27]], Sym('hide')]],
                    ['property', 'Description', d['descriptions'][p['ref']], ['at', sx, sy, 0], ['effects', ['font', ['size', 1.27, 1.27]], Sym('hide')]],
                ]
                inst = ['symbol', ['lib_id', lib_id], ['at', sx, sy, 0], ['unit', u],
                        ['in_bom', Sym('yes' if not d['footprints'][p['ref']].startswith(('TestPoint:', 'MountingHole:')) else 'no')],
                        ['on_board', Sym('yes')], ['dnp', Sym('no')], ['uuid', U()]] + fields
                for q in ups:
                    inst.append(['pin', q['number'], ['uuid', U()]])
                inst.append(['instances', ['project', name, ['path', '/' + root, ['reference', p['ref']], ['unit', u]]]])
                items.append(inst)
                for q in ups:
                    px, py = sx + q['x'], sy - q['y']
                    net = net_of.get((p['ref'], q['number']))
                    if net is None or q['type'] == 'no_connect':
                        items.append(['no_connect', ['at', px, py], ['uuid', U()]])
                        continue
                    ang = {0: 180, 180: 0, 90: 270, 270: 90}[int(q['rot']) % 360]
                    just = 'right' if ang in (180, 270) else 'left'
                    items.append(['label', net, ['at', px, py, ang], ['fields_autoplaced'],
                                  ['effects', ['font', ['size', 1.27, 1.27]], ['justify', Sym(just), Sym('bottom')]], ['uuid', U()]])
                    if q['type'] == 'power_in':
                        powered.add(net)
        col_x = x0; col_y += row_h + 24; row_h = 0
    # power flags
    flag = flat_symbol('power:PWR_FLAG')
    libs['power:PWR_FLAG'] = flag
    fx, fy = x0, col_y + 10
    for i, net in enumerate(sorted(powered | power_nets)):
        sx, sy = fx + (i % 16) * 60, fy + (i // 16) * 20
        sx = round(sx / 1.27) * 1.27; sy = round(sy / 1.27) * 1.27
        ref = '#FLG%02d' % (i + 1)
        items.append(['symbol', ['lib_id', 'power:PWR_FLAG'], ['at', sx, sy, 0], ['unit', 1], ['in_bom', Sym('yes')],
                      ['on_board', Sym('yes')], ['dnp', Sym('no')], ['uuid', U()],
                      ['property', 'Reference', ref, ['at', sx, sy - 5, 0], ['effects', ['font', ['size', 1.27, 1.27]], Sym('hide')]],
                      ['property', 'Value', 'PWR_FLAG', ['at', sx, sy - 3, 0], ['effects', ['font', ['size', 1.27, 1.27]]]],
                      ['property', 'Footprint', '', ['at', sx, sy, 0], ['effects', ['font', ['size', 1.27, 1.27]], Sym('hide')]],
                      ['property', 'Datasheet', '', ['at', sx, sy, 0], ['effects', ['font', ['size', 1.27, 1.27]], Sym('hide')]],
                      ['pin', '1', ['uuid', U()]],
                      ['instances', ['project', name, ['path', '/' + root, ['reference', ref], ['unit', 1]]]]])
        items.append(['label', net, ['at', sx, sy, 270], ['fields_autoplaced'],
                      ['effects', ['font', ['size', 1.27, 1.27]], ['justify', Sym('right'), Sym('bottom')]], ['uuid', U()]])
    sch = [Sym('kicad_sch'), ['version', 20230121], ['generator', Sym('eeschema')], ['uuid', root], ['paper', 'A0'],
           ['title_block', ['title', d['board'].replace('_', ' ').title() + ' - RAVEN AMPS'], ['rev', 'A'],
            ['company', 'HermiTech Holdings LLC'], ['comment', 1, 'Generated from hardware/eda/' + name + '.rav (Tulpa std/eda)']],
           ['lib_symbols'] + list(libs.values())] + items + [['sheet_instances', ['path', '/', ['page', '1']]]]
    open(dst, 'w').write(dump(sch) + '\n')
    print(f'{dst}: {len(parts)} parts, {len(libs)} library symbols, {len(powered | power_nets)} power flags')

if __name__ == '__main__':
    main(sys.argv[1], sys.argv[2])
