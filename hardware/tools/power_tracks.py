"""Lay the layout's hand-drawn high-current tracks (amplifier outputs, speaker lines, 24 V entry) as locked copper.

    python3 tools/power_tracks.py kicad/<board>/<board>.kicad_pcb layout/<board>.json

Points are board millimetres or "REF.PAD". Each track takes the net of the pad it starts or ends on.
Other nets' unlocked tracks and vias that the new copper would touch are removed, so the router redoes them.
Run before route_pcb.py; the router keeps locked tracks as fixed wiring.
"""
import sys, json, math
import pcbnew

SHEET = (30.0, 20.0)   # board origin on the KiCad sheet, as kicad_pcb_from_tulpa.py places it
M = pcbnew.FromMM

def point(b, p):
    if isinstance(p, str):
        ref, num = p.split('.')
        pad = b.FindFootprintByReference(ref).FindPadByNumber(num)
        return pad.GetPosition(), pad.GetNet()
    return pcbnew.VECTOR2I(M(p[0] + SHEET[0]), M(p[1] + SHEET[1])), None

def seg_dist(p, a, b):
    ax, ay, bx, by, px, py = a.x, a.y, b.x, b.y, p.x, p.y
    dx, dy = bx - ax, by - ay
    L = dx * dx + dy * dy
    u = 0 if L == 0 else max(0.0, min(1.0, ((px - ax) * dx + (py - ay) * dy) / L))
    return math.hypot(ax + u * dx - px, ay + u * dy - py)

def seg_seg(a, b, c, d):
    # closest distance between two segments (no intersection test needed for our purposes beyond endpoints + samples)
    best = min(seg_dist(a, c, d), seg_dist(b, c, d), seg_dist(c, a, b), seg_dist(d, a, b))
    # crossing check
    def ccw(p, q, r): return (r.y - p.y) * (q.x - p.x) > (q.y - p.y) * (r.x - p.x)
    if ccw(a, c, d) != ccw(b, c, d) and ccw(a, b, c) != ccw(a, b, d):
        return 0
    return best

def main():
    pcb, layout = sys.argv[1], sys.argv[2]
    L = json.load(open(layout))
    b = pcbnew.LoadBoard(pcb)
    clear = M(0.3)
    new = []
    vias = []
    for t in L.get('tracks', []):
        pts = [point(b, p) for p in t['pts']]
        if t.get('via'):
            # escape: the track ends in a via to the inner layers
            net = next((n for _, n in pts if n is not None), None)
            vias.append((pts[-1][0], net, M(t.get('via_d', 0.6)), M(t.get('via_drill', 0.3))))
        net = next((n for _, n in pts if n is not None), None)
        if t.get('net'):
            net = b.FindNet(t['net'])
        layer = b.GetLayerID(t['layer'])
        w = M(t['width'])
        for (p0, _), (p1, _) in zip(pts, pts[1:]):
            new.append((p0, p1, layer, w, net))
    # only copper that isn't laid yet clears anything, so a second run changes nothing
    have = {(t.GetStart().x, t.GetStart().y, t.GetEnd().x, t.GetEnd().y, t.GetLayer()) for t in b.GetTracks()
            if t.IsLocked() and t.GetClass() != 'PCB_VIA'}
    vhave = {(v.GetPosition().x, v.GetPosition().y) for v in b.GetTracks() if v.GetClass() == 'PCB_VIA' and v.IsLocked()}
    new = [s_ for s_ in new if (s_[0].x, s_[0].y, s_[1].x, s_[1].y, s_[2]) not in have]
    vias = [v for v in vias if (v[0].x, v[0].y) not in vhave]
    gone = 0
    for tr in list(b.GetTracks()):
        if tr.IsLocked():
            continue
        if tr.GetClass() == 'PCB_VIA':
            p = tr.GetPosition(); r = tr.GetWidth() // 2
            hit = any(seg_dist(p, a, c) < w // 2 + r + clear for a, c, ly, w, n in new
                      if n is None or tr.GetNetCode() != n.GetNetCode())
        else:
            hit = any(ly == tr.GetLayer() and (n is None or tr.GetNetCode() != n.GetNetCode())
                      and seg_seg(tr.GetStart(), tr.GetEnd(), a, c) < (w + tr.GetWidth()) // 2 + clear
                      for a, c, ly, w, n in new)
        if not hit:
            # a new escape via goes through every layer
            for pos, n, d, dr in vias:
                if n is not None and tr.GetNetCode() == n.GetNetCode():
                    continue
                if tr.GetClass() == 'PCB_VIA':
                    far = math.hypot(tr.GetPosition().x - pos.x, tr.GetPosition().y - pos.y) - tr.GetWidth() / 2
                else:
                    far = seg_dist(pos, tr.GetStart(), tr.GetEnd()) - tr.GetWidth() / 2
                if far < d / 2 + clear:
                    hit = True; break
        # same-net copper is redone only where it meets the new copper (a long net keeps the rest)
        if not hit and tr.GetClass() != 'PCB_VIA':
            hit = any(n is not None and tr.GetNetCode() == n.GetNetCode() and
                      seg_seg(tr.GetStart(), tr.GetEnd(), a, c) < M(1.0) for a, c, ly, w, n in new)
        if hit:
            b.Delete(tr); gone += 1
    added = 0
    for a, c, ly, w, n in new:
        if (a.x, a.y, c.x, c.y, ly) in have:
            continue
        tr = pcbnew.PCB_TRACK(b)
        tr.SetStart(a); tr.SetEnd(c); tr.SetLayer(ly); tr.SetWidth(w)
        if n is not None:
            tr.SetNet(n)
        tr.SetLocked(True)
        b.Add(tr); added += 1
    for pos, n, d, dr in vias:
        if (pos.x, pos.y) in vhave:
            continue
        v = pcbnew.PCB_VIA(b)
        v.SetPosition(pos); v.SetWidth(d); v.SetDrill(dr); v.SetViaType(pcbnew.VIATYPE_THROUGH)
        v.SetLayerPair(pcbnew.F_Cu, pcbnew.B_Cu)
        if n is not None:
            v.SetNet(n)
        v.SetLocked(True)
        b.Add(v); added += 1
    b.Save(pcb)
    print(f'{pcb}: {added} locked high-current segments, {gone} other tracks and vias cleared')

if __name__ == '__main__':
    main()
