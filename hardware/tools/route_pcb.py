#!/usr/bin/env python3
"""Write the KiCad project rules, autoroute the board with Freerouting, fill zones and run DRC.

    python3 route_pcb.py board.kicad_pcb layout.json [--passes N] [--no-route]

Net classes and fabrication rules come from the layout file's "netclasses" and "rules".
Nets whose class is listed in "zone_classes" are left to the copper zones and not routed.
"""
import json, sys, os, subprocess, re, shutil
import pcbnew

FR = '/opt/freerouting/freerouting-executable.jar'

def write_project(pcb_path, L):
    pro = os.path.splitext(pcb_path)[0] + '.kicad_pro'
    t = json.load(open('/usr/share/kicad/template/kicad.kicad_pro'))
    classes, patterns = [], []
    base = dict(bus_width=12, clearance=0.2, diff_pair_gap=0.25, diff_pair_via_gap=0.25, diff_pair_width=0.2,
                line_style=0, microvia_diameter=0.3, microvia_drill=0.1, pcb_color='rgba(0, 0, 0, 0.000)',
                schematic_color='rgba(0, 0, 0, 0.000)', track_width=0.25, via_diameter=0.6, via_drill=0.3, wire_width=6)
    for name, nc in L['netclasses'].items():
        c = dict(base); c['name'] = name
        for k in ('clearance', 'track_width', 'via_diameter', 'via_drill'):
            if k in nc: c[k] = nc[k]
        classes.append(c)
        for pat in nc.get('nets', []):
            patterns.append({'netclass': name, 'pattern': pat})
    t['net_settings'] = {'classes': classes, 'meta': {'version': 3}, 'net_colors': None,
                         'netclass_assignments': None, 'netclass_patterns': patterns}
    r = L.get('rules', {})
    t['board']['design_settings']['rules'] = {
        'min_clearance': r.get('min_clearance', 0.15), 'min_track_width': r.get('min_track_width', 0.15),
        'min_via_diameter': 0.5, 'min_through_hole_diameter': 0.25, 'min_hole_clearance': 0.25,
        'min_hole_to_hole': 0.25, 'min_copper_edge_clearance': 0.3, 'min_silk_clearance': 0.0,
        'min_via_annular_width': 0.1, 'solder_mask_clearance': 0.0, 'solder_mask_min_width': 0.0,
        'use_height_for_length_calcs': True, 'allow_blind_buried_vias': False, 'allow_microvias': False}
    t['board']['design_settings']['rule_severities'] = {
        'lib_footprint_issues': 'ignore', 'lib_footprint_mismatch': 'ignore',
        'silk_over_copper': 'warning', 'silk_overlap': 'warning', 'silk_edge_clearance': 'warning',
        'text_height': 'warning', 'text_thickness': 'warning'}
    t['meta']['filename'] = os.path.basename(pro)
    json.dump(t, open(pro, 'w'), indent=2)
    return pro

def import_ses(board, ses):
    """Add Freerouting's wires and vias to the board (pcbnew's own SES import needs the editor)."""
    sys.path.insert(0, os.path.dirname(__file__))
    from sexp import parse, find, find1
    S = parse(open(ses).read())
    routes = find1(S, 'routes')
    res = find1(routes, 'resolution')
    scale = {'um': 1e-3, 'mm': 1.0, 'mil': 0.0254}[str(res[1])] / float(res[2])   # file unit -> mm
    to = lambda v: pcbnew.FromMM(float(v) * scale)
    layer_ids = {board.GetLayerName(l): l for l in range(pcbnew.PCB_LAYER_ID_COUNT)}
    # Freerouting writes back every wire, including the ones already on the board (locked tracks,
    # or an earlier pass when re-run to finish the last connections), so skip exact duplicates.
    def tkey(a, b, layer, net):
        return (min(a, b), max(a, b), layer, net)
    have = set()
    for t in board.GetTracks():
        if t.Type() == pcbnew.PCB_VIA_T:
            p = t.GetPosition(); have.add(('via', p.x // 1000, p.y // 1000, t.GetNetname()))
        else:
            a, b = t.GetStart(), t.GetEnd()
            have.add(tkey((a.x // 1000, a.y // 1000), (b.x // 1000, b.y // 1000), t.GetLayer(), t.GetNetname()))
    n_tr = n_via = 0
    for net in find(find1(routes, 'network_out'), 'net'):
        ni = board.FindNet(str(net[1]))
        if ni is None:
            raise SystemExit(f'SES net {net[1]} not on the board')
        for w in find(net, 'wire'):
            path = find1(w, 'path')
            layer = layer_ids[str(path[1])]
            width = to(path[2])
            pts = [(to(path[i]), -to(path[i + 1])) for i in range(3, len(path) - 1, 2)]
            for a, b in zip(pts, pts[1:]):
                k = tkey((a[0] // 1000, a[1] // 1000), (b[0] // 1000, b[1] // 1000), layer, str(net[1]))
                if k in have:
                    continue
                have.add(k)
                t = pcbnew.PCB_TRACK(board)
                t.SetStart(pcbnew.VECTOR2I(*a)); t.SetEnd(pcbnew.VECTOR2I(*b))
                t.SetWidth(width); t.SetLayer(layer); t.SetNet(ni)
                board.Add(t); n_tr += 1
        for v in find(net, 'via'):
            m = re.search(r'_(\d+):(\d+)_um', str(v[1]))
            dia, drill = (int(m.group(1)) / 1000.0, int(m.group(2)) / 1000.0) if m else (0.6, 0.3)
            vx, vy = to(v[2]), -to(v[3])
            if ('via', vx // 1000, vy // 1000, str(net[1])) in have:
                continue
            have.add(('via', vx // 1000, vy // 1000, str(net[1])))
            via = pcbnew.PCB_VIA(board)
            via.SetPosition(pcbnew.VECTOR2I(vx, vy))
            via.SetWidth(pcbnew.FromMM(dia)); via.SetDrill(pcbnew.FromMM(drill))
            via.SetViaType(pcbnew.VIATYPE_THROUGH)
            via.SetLayerPair(pcbnew.F_Cu, pcbnew.B_Cu)
            via.SetNet(ni)
            board.Add(via); n_via += 1
    print(f'  imported {n_tr} track segments and {n_via} vias')

def main():
    pcb, layout = sys.argv[1], sys.argv[2]
    passes = int(sys.argv[sys.argv.index('--passes') + 1]) if '--passes' in sys.argv else 40
    # Freerouting 2.1 keeps going past -mp while it can still improve; its job timeout is what ends it
    minutes = int(sys.argv[sys.argv.index('--minutes') + 1]) if '--minutes' in sys.argv else 30
    threads = sys.argv[sys.argv.index('--threads') + 1] if '--threads' in sys.argv else '1'
    L = json.load(open(layout))
    write_project(pcb, L)
    board = pcbnew.LoadBoard(pcb)
    for _net, lname in L.get('dsn_planes', []):
        board.SetLayerType(board.GetLayerID(lname), pcbnew.LT_POWER)

    stem = os.path.splitext(pcb)[0]
    if '--no-route' not in sys.argv:
        dsn, ses = stem + '.dsn', stem + '.ses'
        # zones go in after routing so Freerouting sees only the planes we want it to use
        keep = []
        for z in list(board.Zones()):
            # only inner-layer planes stay: a pour on an outer layer would look to Freerouting
            # like copper that blocks the whole layer
            inner = z.GetLayer() not in (pcbnew.F_Cu, pcbnew.B_Cu)
            if 'dsn_planes' in L:
                plane = [z.GetNetname(), board.GetLayerName(z.GetLayer())] in L['dsn_planes']
            else:
                plane = inner and z.GetNetname() in L.get('plane_nets', [])
            if not z.GetIsRuleArea() and not plane:
                keep.append(z); board.Remove(z)
        if not pcbnew.ExportSpecctraDSN(board, dsn):
            raise SystemExit('DSN export failed')
        ignore = ','.join(L.get('zone_classes', []))
        cmd = ['java', '-jar', FR, '--gui.enabled=false', '--usage_and_diagnostic_data.disable_analytics=true',
               f'--router.job_timeout={minutes // 60:02d}:{minutes % 60:02d}:00',
               '-de', dsn, '-do', ses, '-mp', str(passes), '-mt', threads]
        if ignore:
            cmd += ['-inc', ignore]
        print('freerouting:', ' '.join(cmd[3:]))
        p = subprocess.run(cmd, capture_output=True, text=True, timeout=7000)
        log = p.stdout + p.stderr
        open(stem + '.freerouting.log', 'w').write(log)
        for line in log.splitlines():
            if re.search(r'(pass|unrouted|completed|ERROR|Saving)', line, re.I):
                print('  ' + line[-160:])
        if not os.path.exists(ses):
            raise SystemExit('Freerouting wrote no session file')
        if '--replace' in sys.argv:
            # incremental run: the board's tracks went to Freerouting as wiring and come back in the session
            for t in list(board.GetTracks()):
                if not t.IsLocked():      # locked high-current copper stays (tools/power_tracks.py)
                    board.Delete(t)
        import_ses(board, ses)
        for z in keep:
            board.Add(z)
    filler = pcbnew.ZONE_FILLER(board)
    filler.Fill(board.Zones())
    board.Save(pcb)
    rpt = stem + '.drc.rpt'
    pcbnew.WriteDRCReport(board, rpt, pcbnew.EDA_UNITS_MILLIMETRES, True)
    txt = open(rpt).read()
    for line in txt.splitlines():
        if line.startswith('**') or 'Found' in line:
            print('  ' + line)

if __name__ == '__main__':
    main()
