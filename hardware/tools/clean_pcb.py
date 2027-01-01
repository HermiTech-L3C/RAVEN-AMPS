#!/usr/bin/env python3
"""Tidy a board after autorouting: merge vias that sit on the same spot, drop duplicate track
segments, and remove track stubs that end on nothing (KiCad's 'dangling track' warning).
Then refill zones and write a new DRC report.

    python3 clean_pcb.py board.kicad_pcb
"""
import sys, os
import pcbnew

TOL = pcbnew.FromMM(0.02)

def q(v):
    return (round(v.x / TOL), round(v.y / TOL))

def tracks(b):
    segs, vias = [], []
    for t in b.GetTracks():
        if t.Type() == pcbnew.PCB_VIA_T:
            vias.append(pcbnew.Cast_to_PCB_VIA(t))
        elif t.Type() == pcbnew.PCB_TRACE_T:
            segs.append(t)
    return segs, vias

def drop(pcb, b, ids):
    """Delete the items with these ids, save, and reload, so no stale objects are kept."""
    for t in list(b.GetTracks()):
        if t.m_Uuid.AsString() in ids:
            b.Delete(t)
    b.Save(pcb)
    return pcbnew.LoadBoard(pcb)

def main():
    pcb = sys.argv[1]
    b = pcbnew.LoadBoard(pcb)
    segs, vias = tracks(b)
    seen, ids, n_via, n_dup = {}, set(), 0, 0
    for v in vias:
        k = (q(v.GetPosition()), v.GetNetCode())
        if k in seen:
            ids.add(v.m_Uuid.AsString()); n_via += 1
        else:
            seen[k] = v
    for t in segs:
        a, c = q(t.GetStart()), q(t.GetEnd())
        k = (min(a, c), max(a, c), t.GetLayer(), t.GetNetCode())
        if k in seen and not t.IsLocked():
            ids.add(t.m_Uuid.AsString()); n_dup += 1
        else:
            seen[k] = t
    b = drop(pcb, b, ids)

    pads = []
    for fp in b.GetFootprints():
        for pad in fp.Pads():
            pads.append(pad)
    n_stub = 0
    while True:
        segs, vias = tracks(b)
        ends = {}
        for t in segs:
            for p in (t.GetStart(), t.GetEnd()):
                ends.setdefault((q(p), t.GetLayer()), 0)
                ends[(q(p), t.GetLayer())] += 1
        via_at = {(q(v.GetPosition()), v.GetNetCode()) for v in vias}
        ids = set()
        for t in segs:
            if t.IsLocked():
                continue
            for p in (t.GetStart(), t.GetEnd()):
                if ends[(q(p), t.GetLayer())] > 1 or (q(p), t.GetNetCode()) in via_at:
                    continue
                if any(o is not t and o.GetLayer() == t.GetLayer() and o.GetNetCode() == t.GetNetCode()
                       and o.HitTest(p, 0) for o in segs):
                    continue
                if any(pad.GetNetCode() == t.GetNetCode() and pad.IsOnLayer(t.GetLayer()) and pad.HitTest(p)
                       for pad in pads):
                    continue
                ids.add(t.m_Uuid.AsString()); break
        if not ids:
            break
        n_stub += len(ids)
        pads = []
        b = drop(pcb, b, ids)
        for fp in b.GetFootprints():
            for pad in fp.Pads():
                pads.append(pad)

    # a via that no track reaches, on a net with no plane, does nothing
    planes = {z.GetNetCode() for z in b.Zones() if not z.GetIsRuleArea()}
    segs, vias = tracks(b)
    ids = set()
    for v in vias:
        if v.GetNetCode() in planes:
            continue
        p = q(v.GetPosition())
        if not any(s.GetNetCode() == v.GetNetCode() and p in (q(s.GetStart()), q(s.GetEnd())) for s in segs):
            ids.add(v.m_Uuid.AsString())
    n_lone = len(ids)
    b = drop(pcb, b, ids)
    pcbnew.ZONE_FILLER(b).Fill(b.Zones())
    b.Save(pcb)
    rpt = os.path.splitext(pcb)[0] + '.drc.rpt'
    pcbnew.WriteDRCReport(b, rpt, pcbnew.EDA_UNITS_MILLIMETRES, True)
    print(f'{pcb}: merged {n_via} vias, {n_dup} duplicate segments, removed {n_stub} stubs and {n_lone} lone vias')
    for line in open(rpt):
        if line.startswith('** Found'):
            print('  ' + line.strip())

if __name__ == '__main__':
    main()
