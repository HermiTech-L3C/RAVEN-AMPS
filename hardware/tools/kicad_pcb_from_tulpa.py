#!/usr/bin/env python3
"""Lay out a KiCad 7 PCB from a Tulpa std/eda board (<name>.board.json).

Loads every footprint from the stock KiCad library, assigns the Tulpa nets to its pads, puts
the parts the Tulpa file pins with k.at() where it says, and places the rest group by group
next to the parts they connect to. Board outline, mounting holes, ground planes and the
high-current copper (zones, not tracks) come from the layout file given with --layout.

    python3 kicad_pcb_from_tulpa.py board.json layout.json out.kicad_pcb
"""
import json, sys, math, os
import pcbnew

FPDIR = '/usr/share/kicad/footprints'
MM = pcbnew.FromMM
def V(x, y): return pcbnew.VECTOR2I(MM(x), MM(y))

def load_fp(fpid):
    lib, name = fpid.split(':')
    fp = pcbnew.FootprintLoad(os.path.join(FPDIR, lib + '.pretty'), name)
    if fp is None:
        raise SystemExit(f'footprint not found: {fpid}')
    # Some connectors mark where the board edge should be on Edge.Cuts; that would end up in the
    # outline Gerber as stray cuts, so move those lines to a drawing layer.
    for item in fp.GraphicalItems():
        if item.GetLayer() == pcbnew.Edge_Cuts:
            item.SetLayer(pcbnew.Dwgs_User)
    return fp

class Placer:
    def __init__(self, w, h, edge=1.0):
        self.w, self.h, self.edge = w, h, edge
        self.rects = []      # (x0, y0, x1, y1) in mm, already with margin
        self.keepouts = []

    def box(self, fp, margin):
        fp.BuildCourtyardCaches()
        bb = None
        for layer in (pcbnew.F_CrtYd, pcbnew.B_CrtYd):
            cy = fp.GetCourtyard(layer)
            if cy.OutlineCount() > 0:
                b = cy.BBox()
                bb = b if bb is None else bb.Merge(b) or bb
        if bb is None:
            bb = fp.GetBoundingBox(False, False)
        x0, y0 = pcbnew.ToMM(bb.GetX()), pcbnew.ToMM(bb.GetY())
        return (x0 - margin, y0 - margin, x0 + pcbnew.ToMM(bb.GetWidth()) + margin, y0 + pcbnew.ToMM(bb.GetHeight()) + margin)

    def fits(self, r):
        if r[0] < self.edge or r[1] < self.edge or r[2] > self.w - self.edge or r[3] > self.h - self.edge:
            return False
        for q in self.rects + self.keepouts:
            if r[0] < q[2] and r[2] > q[0] and r[1] < q[3] and r[3] > q[1]:
                return False
        return True

    def take(self, r):
        self.rects.append(r)

    def place_near(self, fp, tx, ty, margin, rots=(0, 90), step=0.5, maxr=80):
        best = None
        for ring in range(0, int(maxr / step)):
            rr = ring * step
            n = max(1, int(2 * math.pi * rr / step))
            cands = []
            for i in range(n):
                a = 2 * math.pi * i / n
                cands.append((tx + rr * math.cos(a), ty + rr * math.sin(a)))
            for (x, y) in cands:
                for rot in rots:
                    fp.SetOrientationDegrees(rot)
                    fp.SetPosition(V(x, y))
                    r = self.box(fp, margin)
                    if self.fits(r):
                        d = (x - tx) ** 2 + (y - ty) ** 2
                        if best is None or d < best[0]:
                            best = (d, x, y, rot, r)
            if best is not None:
                break
        if best is None:
            return False
        _, x, y, rot, r = best
        fp.SetOrientationDegrees(rot)
        fp.SetPosition(V(x, y))
        self.take(r)
        return True

def main(src, layout_path, dst):
    d = json.load(open(src))
    L = json.load(open(layout_path))
    W, H = L['size']
    board = pcbnew.CreateEmptyBoard()
    board.SetCopperLayerCount(L.get('layers', 2))
    ds = board.GetDesignSettings()
    ds.SetBoardThickness(MM(1.6))
    # nets
    nets = {}
    for n in d['nets']:
        ni = pcbnew.NETINFO_ITEM(board, n['name'])
        board.Add(ni)
        nets[n['name']] = ni
    # outline
    pts = [(0, 0), (W, 0), (W, H), (0, H)]
    for i in range(4):
        s = pcbnew.PCB_SHAPE(board)
        s.SetShape(pcbnew.SHAPE_T_SEGMENT)
        s.SetStart(V(*pts[i])); s.SetEnd(V(*pts[(i + 1) % 4]))
        s.SetLayer(pcbnew.Edge_Cuts); s.SetWidth(MM(0.1))
        board.Add(s)
    placer = Placer(W, H, edge=L.get('edge', 1.0))
    for k in L.get('keepouts', []):
        placer.keepouts.append(tuple(k))
    fps = {}
    pinnet = {}
    for p in d['parts']:
        fp = load_fp(d['footprints'][p['ref']])
        fp.SetReference(p['ref'])
        fp.SetValue(p['value'])
        fp.Reference().SetTextSize(pcbnew.VECTOR2I(MM(0.8), MM(0.8)))
        fp.Reference().SetTextThickness(MM(0.12))
        fp.Value().SetVisible(False)
        for pin in p['pins']:
            if pin['net'] is not None:
                pinnet[(p['ref'], pin['name'])] = pin['net']
        for pad in fp.Pads():
            net = pinnet.get((p['ref'], pad.GetNumber()))
            if net is not None:
                pad.SetNet(nets[net])
        fps[p['ref']] = fp
        board.Add(fp)
    margin_ic = L.get('margin_ic', 1.2)
    margin_small = L.get('margin_small', 0.35)
    def is_small(ref):
        return ref[:1] in 'RC' or ref.startswith(('FB', 'TP', 'TH', 'D')) and len(list(fps[ref].Pads())) <= 2
    placed = set()
    escape = L.get('escape', {})
    overrides = L.get('place', {})
    fixed = dict(d['fixed']); fixed.update(overrides)
    offsets = L.get('offsets', {})
    for ref, (x, y, rot, side) in fixed.items():
        fp = fps[ref]
        # some footprints have their origin on a pin: k.at() gives the body centre
        dx, dy = offsets.get(ref, [0, 0])
        a = math.radians(rot)
        x -= dx * math.cos(a) + dy * math.sin(a)
        y -= -dx * math.sin(a) + dy * math.cos(a)
        fp.SetPosition(V(x, y))
        fp.SetOrientationDegrees(rot)
        if side == 'B':
            fp.Flip(V(x, y), False)
        placer.take(placer.box(fp, margin_small if is_small(ref) else 0.6))
        if ref in escape:
            placer.take(placer.box(fp, escape[ref]))
        placed.add(ref)
    big = set(L.get('global_nets', [])) | {n['name'] for n in d['nets'] if n['kind'] in ('power', 'ground')}
    anchors = L['anchors']
    groups = []
    for p in d['parts']:
        g = d['groups'][p['ref']]
        if g not in groups: groups.append(g)
    def pad_xy(ref, num):
        for pad in fps[ref].Pads():
            if pad.GetNumber() == num:
                pp = pad.GetPosition()
                return pcbnew.ToMM(pp.x), pcbnew.ToMM(pp.y)
        return None
    net_pins = {}
    for (ref, pin), net in pinnet.items():
        net_pins.setdefault(net, []).append((ref, pin))
    for g in groups:
        members = [p['ref'] for p in d['parts'] if d['groups'][p['ref']] == g and p['ref'] not in placed]
        if not members:
            continue
        ax, ay = anchors.get(g, [W / 2, H / 2])
        core = [r for r in members if not is_small(r)]
        rest = [r for r in members if is_small(r)]
        for r in core:
            if not placer.place_near(fps[r], ax, ay, margin_ic, rots=(0, 90, 180, 270)):
                raise SystemExit(f'no room for {r} near {g}')
            placed.add(r)
            # a clear ring round fine-pitch chips leaves room for their pins' tracks and vias
            if r in escape:
                placer.take(placer.box(fps[r], escape[r]))
        # small parts: most connected first, next to the pads they share a signal net with
        def target(r):
            xs, ys = [], []
            for pin in [q for q in d['parts'] if q['ref'] == r][0]['pins']:
                net = pin['net']
                if net is None or net in big:
                    continue
                for (r2, p2) in net_pins[net]:
                    if r2 != r and r2 in placed:
                        xy = pad_xy(r2, p2)
                        if xy: xs.append(xy[0]); ys.append(xy[1])
            if not xs:
                # power-only parts (bypass caps): next to the group's chips
                for pin in [q for q in d['parts'] if q['ref'] == r][0]['pins']:
                    net = pin['net']
                    if net is None or net in ('GND',):
                        continue
                    for (r2, p2) in net_pins[net]:
                        if r2 != r and r2 in placed and d['groups'][r2] == g and not is_small(r2):
                            xy = pad_xy(r2, p2)
                            if xy: xs.append(xy[0]); ys.append(xy[1])
            if not xs:
                return ax, ay, 0
            return sum(xs) / len(xs), sum(ys) / len(ys), len(xs)
        while rest:
            scored = [(target(r)[2], r) for r in rest]
            scored.sort(key=lambda t: -t[0])
            r = scored[0][1]
            tx, ty, _ = target(r)
            if not placer.place_near(fps[r], tx, ty, margin_small):
                raise SystemExit(f'no room for {r}')
            placed.add(r)
            rest.remove(r)
    # hand-laid copper: wide, locked tracks for the high-current paths
    n_tracks = 0
    for t in L.get('tracks', []):
        layer = getattr(pcbnew, t['layer'].replace('.', '_'))
        pts, net = [], t.get('net')
        for q in t['pts']:
            if isinstance(q, str):
                ref, num = q.split('.')
                xy = pad_xy(ref, num)
                if xy is None:
                    raise SystemExit(f'track point {q}: no such pad')
                pts.append(xy)
                net = net or pinnet[(ref, num)]
            else:
                pts.append(tuple(q))
        for a, b in zip(pts, pts[1:]):
            tr = pcbnew.PCB_TRACK(board)
            tr.SetStart(V(*a)); tr.SetEnd(V(*b))
            tr.SetWidth(MM(t['width'])); tr.SetLayer(layer); tr.SetNet(nets[net])
            tr.SetLocked(True)
            board.Add(tr); n_tracks += 1
    # zones
    for z in L.get('zones', []):
        add_zone(board, nets, z, W, H)
    # move everything onto the drawing sheet
    ox, oy = L.get('sheet_offset', [30, 20])
    for item in list(board.GetFootprints()) + list(board.GetDrawings()) + list(board.Zones()) + list(board.GetTracks()):
        item.Move(V(ox, oy))
    # plane layers carry no signal tracks: the router sees them as power layers
    for _net, lname in L.get('dsn_planes', []):
        board.SetLayerType(board.GetLayerID(lname), pcbnew.LT_POWER)
    board.Save(dst)
    print(f'{dst}: {len(fps)} footprints placed on {W} x {H} mm, {len(L.get("zones", []))} zones')

def add_zone(board, nets, z, W, H):
    zone = pcbnew.ZONE(board)
    layer = getattr(pcbnew, z['layer'].replace('.', '_'))
    zone.SetLayer(layer)
    zone.SetNet(nets[z['net']])
    pts = z.get('poly') or [(0.3, 0.3), (W - 0.3, 0.3), (W - 0.3, H - 0.3), (0.3, H - 0.3)]
    ol = zone.Outline()
    ol.NewOutline()
    for x, y in pts:
        ol.Append(MM(x), MM(y))
    zone.SetAssignedPriority(z.get('priority', 0))
    zone.SetMinThickness(MM(z.get('min_width', 0.25)))
    zone.SetLocalClearance(MM(z.get('clearance', 0.25)))
    zone.SetThermalReliefGap(MM(0.3))
    zone.SetThermalReliefSpokeWidth(MM(0.4))
    if z.get('solid'):
        zone.SetPadConnection(pcbnew.ZONE_CONNECTION_FULL)
    zone.SetIslandRemovalMode(pcbnew.ISLAND_REMOVAL_MODE_ALWAYS)
    board.Add(zone)

if __name__ == '__main__':
    main(sys.argv[1], sys.argv[2], sys.argv[3])
