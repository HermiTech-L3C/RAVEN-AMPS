#!/usr/bin/env python3
"""Finish the connections an autorouter left open.

Reads the board's DRC report for 'Missing connection' pairs, then for each pair runs an A*
search on a 0.05 mm grid over the routing layers (with vias between them), keeping every
track at its net class width and clearance from all other copper, and adds the path as
tracks and vias. Ground is handled first by stitching vias through the outer ground pours to
the inner ground plane, so pads that sit in a pour join the plane.

    python3 finish_route.py board.kicad_pcb layout.json [--rounds N]
"""
import heapq, json, math, os, re, sys
import numpy as np
from PIL import Image, ImageDraw
import pcbnew

MM = pcbnew.FromMM
G = 0.05                      # grid step, mm
VIA_D, VIA_H = 0.6, 0.3       # via pad and drill, mm
VIA_COST, TURN_COST = 40, 2

def to_mm(v):
    return pcbnew.ToMM(v)

class Rules:
    def __init__(self, L):
        self.classes = L['netclasses']
    def for_net(self, name):
        for cname, c in self.classes.items():
            if name in c.get('nets', []):
                return c['track_width'], c['clearance']
        d = self.classes['Default']
        return d['track_width'], d['clearance']

def layer_ids(board):
    ids = {board.GetLayerName(l): l for l in range(pcbnew.PCB_LAYER_ID_COUNT)}
    return ids

def poly_points(item, layer, inflate):
    """Outline(s) of an item's copper on a layer, grown by 'inflate' (nm), in mm."""
    t = item.Type()
    if t == pcbnew.PCB_VIA_T:
        c = item.GetPosition(); r = to_mm(item.GetWidth() / 2 + inflate)
        cx, cy = to_mm(c.x), to_mm(c.y)
        return [[(cx + r * math.cos(a * math.pi / 8), cy + r * math.sin(a * math.pi / 8)) for a in range(16)]]
    if t in (pcbnew.PCB_TRACE_T, pcbnew.PCB_ARC_T):
        a, b = item.GetStart(), item.GetEnd()
        ax, ay, bx, by = to_mm(a.x), to_mm(a.y), to_mm(b.x), to_mm(b.y)
        r = to_mm(item.GetWidth() / 2 + inflate)
        ang = math.atan2(by - ay, bx - ax)
        pts = []
        for k in range(9):          # half circle round b, then round a
            th = ang - math.pi / 2 + k * math.pi / 8
            pts.append((bx + r * math.cos(th), by + r * math.sin(th)))
        for k in range(9):
            th = ang + math.pi / 2 + k * math.pi / 8
            pts.append((ax + r * math.cos(th), ay + r * math.sin(th)))
        return [pts]
    ps = pcbnew.SHAPE_POLY_SET()
    item.TransformShapeToPolygon(ps, layer, int(inflate), MM(0.005))
    out = []
    for i in range(ps.OutlineCount()):
        ol = ps.Outline(i)
        out.append([(to_mm(ol.CPoint(j).x), to_mm(ol.CPoint(j).y)) for j in range(ol.PointCount())])
    return out

class Window:
    """Obstacle grids for one search: a box on the board, three routing layers."""
    def __init__(self, board, x0, y0, x1, y1, layers, net, width, clear, keepouts, rules=None, via_layers=()):
        self.x0, self.y0 = x0, y0
        self.nx = int(math.ceil((x1 - x0) / G)) + 1
        self.ny = int(math.ceil((y1 - y0) / G)) + 1
        self.layers = layers
        self.net = net
        MARGIN = 0.03   # grid and polygon rounding
        def grows(it):
            c = clear
            if rules is not None and it.GetNetCode() > 0:
                c = max(c, rules.for_net(it.GetNetname())[1])
            return MM(c + width / 2 + MARGIN), MM(c + VIA_D / 2 + MARGIN)
        self.block = []      # per layer: cell can't hold this net's track centre
        self.vblock = []     # per layer: cell can't hold a via centre
        box = pcbnew.BOX2I(pcbnew.VECTOR2I(MM(x0 - 2), MM(y0 - 2)),
                           pcbnew.VECTOR2I(MM(x1 - x0 + 4), MM(y1 - y0 + 4)))
        items = []
        for fp in board.GetFootprints():
            if fp.GetBoundingBox().Intersects(box):
                for pad in fp.Pads():
                    items.append(pad)
        for t in board.GetTracks():
            if t.GetBoundingBox().Intersects(box):
                items.append(t)
        for li, (lname, lid) in enumerate(layers):
            imt = Image.new('1', (self.nx, self.ny), 0); dt = ImageDraw.Draw(imt)
            imv = Image.new('1', (self.nx, self.ny), 0); dv = ImageDraw.Draw(imv)
            for it in items:
                if it.GetNetCode() == net:
                    continue
                if not it.IsOnLayer(lid):
                    # a hole goes through every layer
                    if it.Type() == pcbnew.PCB_PAD_T and it.GetDrillSize().x > 0:
                        pass
                    else:
                        continue
                lay = lid if it.IsOnLayer(lid) else pcbnew.F_Cu
                gt, gv = grows(it)
                for pts in poly_points(it, lay, gt):
                    dt.polygon([self.cell(x, y) for x, y in pts], fill=1)
                for pts in poly_points(it, lay, gv):
                    dv.polygon([self.cell(x, y) for x, y in pts], fill=1)
            # a new via's hole keeps 0.25 mm from every other hole, same net or not
            for it in items:
                if it.Type() == pcbnew.PCB_VIA_T:
                    hr = to_mm(it.GetDrillValue()) / 2
                elif it.Type() == pcbnew.PCB_PAD_T and it.GetDrillSize().x > 0:
                    hr = to_mm(max(it.GetDrillSize().x, it.GetDrillSize().y)) / 2
                else:
                    continue
                c = it.GetPosition(); cx, cy = to_mm(c.x), to_mm(c.y)
                r = hr + 0.25 + VIA_H / 2 + MARGIN
                if it.GetNetCode() == net:
                    r = max(r, to_mm(it.GetWidth()) / 2 + VIA_D / 2 if it.Type() == pcbnew.PCB_VIA_T else r)
                dv.ellipse([self.cell(cx - r, cy - r), self.cell(cx + r, cy + r)], fill=1)
            # same net copper of other nets' zones is ignored: zones refill round the new copper,
            # except planes that the layout marks as keepouts for this layer
            for (kl, pts) in keepouts:
                if kl == lname:
                    dt.polygon([self.cell(x, y) for x, y in pts], fill=1)
            self.block.append(np.array(imt, dtype=bool))
            self.vblock.append(np.array(imv, dtype=bool))
        # layers that carry no new tracks but that a new via passes through (other nets' tracks there)
        for lname, lid in via_layers:
            imv = Image.new('1', (self.nx, self.ny), 0); dv = ImageDraw.Draw(imv)
            for it in items:
                if it.GetNetCode() == net or it.Type() not in (pcbnew.PCB_TRACE_T, pcbnew.PCB_ARC_T, pcbnew.PCB_VIA_T) \
                        or not it.IsOnLayer(lid):
                    continue
                for pts in poly_points(it, lid, grows(it)[1]):
                    dv.polygon([self.cell(x, y) for x, y in pts], fill=1)
            self.vblock.append(np.array(imv, dtype=bool))
        # board edge
        edge = board.GetBoardEdgesBoundingBox()
        ex0, ey0 = to_mm(edge.GetX()) + 0.4, to_mm(edge.GetY()) + 0.4
        ex1, ey1 = to_mm(edge.GetRight()) - 0.4, to_mm(edge.GetBottom()) - 0.4
        ii, jj = np.meshgrid(np.arange(self.nx), np.arange(self.ny))
        xs, ys = x0 + ii * G, y0 + jj * G
        out = (xs < ex0) | (xs > ex1) | (ys < ey0) | (ys > ey1)
        for b in self.block + self.vblock:
            b |= out
        self.via_ok = ~np.logical_or.reduce(self.vblock)

    def cell(self, x, y):
        return ((x - self.x0) / G, (y - self.y0) / G)

    def idx(self, x, y):
        return (int(round((x - self.x0) / G)), int(round((y - self.y0) / G)))

    def pos(self, i, j):
        return (self.x0 + i * G, self.y0 + j * G)

NODE_LIMIT = int(os.environ.get("FINISH_NODES", "600000"))

def astar(win, starts, goals, goal_any_via=False):
    """starts, goals: sets of (layer, i, j). Returns list of (layer, i, j) or None."""
    nl = len(win.layers)
    if not goals and not goal_any_via:
        return None
    gl = list(goals)
    if gl:
        gx = sum(g[1] for g in gl) / len(gl); gy = sum(g[2] for g in gl) / len(gl)
        rad = max(max(abs(g[1] - gx), abs(g[2] - gy)) for g in gl)
    def h(l, i, j):
        if not gl:
            return 0
        dx, dy = max(0, abs(i - gx) - rad), max(0, abs(j - gy) - rad)
        return int(10 * max(dx, dy) + 4 * min(dx, dy))
    openh = []
    best = {}
    for s in starts:
        best[s] = 0
        heapq.heappush(openh, (h(*s), 0, s, None, None))
    came = {}
    dirs = [(1, 0, 10), (-1, 0, 10), (0, 1, 10), (0, -1, 10),
            (1, 1, 14), (1, -1, 14), (-1, 1, 14), (-1, -1, 14)]
    n = 0
    while openh:
        f, g, cur, prev, pdir = heapq.heappop(openh)
        if cur in came:
            continue
        came[cur] = (prev, pdir)
        n += 1
        if n > NODE_LIMIT:
            return None
        if cur in goals or (goal_any_via and win.via_ok[cur[2], cur[1]]):
            path = [cur]
            while came[path[-1]][0] is not None:
                path.append(came[path[-1]][0])
            return path[::-1]
        l, i, j = cur
        for di, dj, c in dirs:
            ni, nj = i + di, j + dj
            if not (0 <= ni < win.nx and 0 <= nj < win.ny):
                continue
            if win.block[l][nj, ni] and (l, ni, nj) not in goals:
                continue
            if di and dj and (win.block[l][j, ni] or win.block[l][nj, i]):
                continue
            nxt = (l, ni, nj)
            cost = g + c + (TURN_COST if pdir is not None and pdir != (di, dj) else 0)
            if cost < best.get(nxt, 1e18):
                best[nxt] = cost
                heapq.heappush(openh, (cost + h(*nxt), cost, nxt, cur, (di, dj)))
        if win.via_ok[j, i]:
            for nlay in range(nl):
                if nlay == l:
                    continue
                nxt = (nlay, i, j)
                cost = g + VIA_COST
                if cost < best.get(nxt, 1e18):
                    best[nxt] = cost
                    heapq.heappush(openh, (cost + h(*nxt), cost, nxt, cur, None))
    return None

def item_cells(win, board, item, lids):
    """Grid cells inside an item's copper, per layer it is on."""
    cells = set()
    for li, (lname, lid) in enumerate(win.layers):
        if not item.IsOnLayer(lid):
            continue
        img = Image.new('1', (win.nx, win.ny), 0); d = ImageDraw.Draw(img)
        for pts in poly_points(item, lid, 0):
            d.polygon([win.cell(x, y) for x, y in pts], fill=1)
        a = np.array(img, dtype=bool)
        for j, i in zip(*np.nonzero(a)):
            cells.add((li, int(i), int(j)))
    return cells

def find_item(board, x, y, lname, desc, lids):
    p = pcbnew.VECTOR2I(MM(x), MM(y))
    m = re.match(r'(PTH pad|Pad) (\S+) \[([^\]]*)\] of (\S+)', desc)
    if m:
        fp = board.FindFootprintByReference(m.group(4))
        for pad in fp.Pads():
            if pad.GetNumber() == m.group(2):
                return pad
    m = re.match(r'(Track|Via) \[([^\]]*)\]', desc)
    if m:
        best = None
        for t in board.GetTracks():
            if t.GetNetname() != m.group(2):
                continue
            if t.HitTest(p, MM(0.01)):
                return t
    return None

def parse_pairs(rpt):
    txt = open(rpt).read()
    pairs = []
    for blk in re.findall(r'\[unconnected_items\]: Missing connection between items\n.*\n(.*)\n(.*)\n', txt):
        ends = []
        for line in blk:
            m = re.match(r'\s+@\(([-\d.]+) mm, ([-\d.]+) mm\): (.*?)(?: on (\S+))?(?:, length.*)?$', line)
            if m:
                ends.append((float(m.group(1)), float(m.group(2)), m.group(3), m.group(4)))
        if len(ends) == 2:
            pairs.append(ends)
    return pairs

def add_path(board, win, path, net, width):
    ni = board.FindNet(net) if isinstance(net, str) else net
    n_t = n_v = 0
    lid = lambda l: win.layers[l][1]
    k = 0
    while k < len(path) - 1:
        l, i, j = path[k]
        nl, ni_, nj = path[k + 1]
        if nl != l:
            x, y = win.pos(i, j)
            v = pcbnew.PCB_VIA(board)
            v.SetPosition(pcbnew.VECTOR2I(MM(x), MM(y)))
            v.SetWidth(MM(VIA_D)); v.SetDrill(MM(VIA_H)); v.SetViaType(pcbnew.VIATYPE_THROUGH)
            v.SetLayerPair(pcbnew.F_Cu, pcbnew.B_Cu); v.SetNet(ni)
            board.Add(v); n_v += 1
            k += 1
            continue
        # extend a straight run
        di, dj = ni_ - i, nj - j
        m = k + 1
        while m + 1 < len(path) and path[m + 1][0] == l and (path[m + 1][1] - path[m][1], path[m + 1][2] - path[m][2]) == (di, dj):
            m += 1
        a, b = win.pos(i, j), win.pos(path[m][1], path[m][2])
        t = pcbnew.PCB_TRACK(board)
        t.SetStart(pcbnew.VECTOR2I(MM(a[0]), MM(a[1]))); t.SetEnd(pcbnew.VECTOR2I(MM(b[0]), MM(b[1])))
        t.SetWidth(MM(width)); t.SetLayer(lid(l)); t.SetNet(ni)
        board.Add(t); n_t += 1
        k = m
    return n_t, n_v

def stitch_ground(board, L, rules, pitch=7.0):
    """GND vias on a grid wherever one fits, so outer pour fragments join the inner plane."""
    gnd = board.FindNet('GND')
    pcbnew.ZONE_FILLER(board).Fill(board.Zones())
    pours = [z for z in board.Zones() if z.GetNetname() == 'GND' and z.GetLayer() in (pcbnew.F_Cu, pcbnew.B_Cu)]
    edge = board.GetBoardEdgesBoundingBox()
    x0, y0 = to_mm(edge.GetX()) + 2, to_mm(edge.GetY()) + 2
    x1, y1 = to_mm(edge.GetRight()) - 2, to_mm(edge.GetBottom()) - 2
    lids = layer_ids(board)
    copper = [board.GetLayerName(l) for l in board.GetEnabledLayers().CuStack()]
    win = Window(board, x0, y0, x1, y1, [(n, lids[n]) for n in copper], gnd.GetNetCode(), 0.0, 0.2, [], rules)
    added = 0
    y = y0
    while y <= y1:
        x = x0
        while x <= x1:
            i, j = win.idx(x, y)
            here = pcbnew.VECTOR2I(MM(x), MM(y))
            in_pour = any(z.HitTestFilledArea(z.GetLayer(), here) for z in pours)
            if 0 <= i < win.nx and 0 <= j < win.ny and win.via_ok[j, i] and in_pour:
                v = pcbnew.PCB_VIA(board)
                v.SetPosition(pcbnew.VECTOR2I(MM(x), MM(y)))
                v.SetWidth(MM(VIA_D)); v.SetDrill(MM(VIA_H)); v.SetViaType(pcbnew.VIATYPE_THROUGH)
                v.SetLayerPair(pcbnew.F_Cu, pcbnew.B_Cu); v.SetNet(gnd)
                board.Add(v); added += 1
            x += pitch
        y += pitch
    return added

def drc(board, pcb):
    pcbnew.ZONE_FILLER(board).Fill(board.Zones())
    rpt = os.path.splitext(pcb)[0] + '.drc.rpt'
    pcbnew.WriteDRCReport(board, rpt, pcbnew.EDA_UNITS_MILLIMETRES, True)
    return rpt

def region(win, seeds, limit=250_000):
    """Cells reachable from seeds (4-neighbour moves, vias where one fits). Returns (cells, complete)."""
    from collections import deque
    seen = set(seeds)
    q = deque(seeds)
    while q:
        if len(seen) > limit:
            return seen, False
        l, i, j = q.popleft()
        for di, dj in ((1, 0), (-1, 0), (0, 1), (0, -1)):
            ni, nj = i + di, j + dj
            if 0 <= ni < win.nx and 0 <= nj < win.ny and not win.block[l][nj, ni] and (l, ni, nj) not in seen:
                seen.add((l, ni, nj)); q.append((l, ni, nj))
        if win.via_ok[j, i]:
            for nl in range(len(win.layers)):
                if (nl, i, j) not in seen:
                    seen.add((nl, i, j)); q.append((nl, i, j))
    return seen, True

def blockers(board, win, seen, net, width, clear, rules):
    """Other nets' unlocked tracks and vias along the edge of a walled-in region."""
    frontier = set()
    for (l, i, j) in seen:
        for di, dj in ((1, 0), (-1, 0), (0, 1), (0, -1)):
            ni, nj = i + di, j + dj
            if 0 <= ni < win.nx and 0 <= nj < win.ny and win.block[l][nj, ni]:
                frontier.add((l, ni, nj))
    out = []
    x0, y0 = win.pos(0, 0); x1, y1 = win.pos(win.nx, win.ny)
    for t in board.GetTracks():
        if t.GetNetCode() in (0, net) or t.IsLocked():
            continue
        bb = t.GetBoundingBox()
        if to_mm(bb.GetRight()) < x0 or to_mm(bb.GetX()) > x1 or to_mm(bb.GetBottom()) < y0 or to_mm(bb.GetY()) > y1:
            continue
        c = max(clear, rules.for_net(t.GetNetname())[1]) + width / 2 + 0.05
        for (l, i, j) in frontier:
            if not t.IsOnLayer(win.layers[l][1]):
                continue
            x, y = win.pos(i, j)
            if t.HitTest(pcbnew.VECTOR2I(MM(x), MM(y)), MM(c)):
                out.append(t); break
    return out

def main():
    pcb, layout = sys.argv[1], sys.argv[2]
    rounds = int(sys.argv[sys.argv.index('--rounds') + 1]) if '--rounds' in sys.argv else 3
    L = json.load(open(layout))
    rules = Rules(L)
    board = pcbnew.LoadBoard(pcb)
    lids = layer_ids(board)
    # inner plane areas are not for tracks: PVDD on In2, GND on In1 (In1 not routed at all)
    keepouts = []
    sheet = L.get('sheet_offset', [30, 20])
    for z in L.get('zones', []):
        if z['layer'] not in ('F.Cu', 'B.Cu') and z.get('poly'):
            keepouts.append((z['layer'], [(x + sheet[0], y + sheet[1]) for x, y in z['poly']]))
    planes = {lay for (_, lay) in L.get('dsn_planes', [])} or {'In1.Cu'}
    copper = [board.GetLayerName(l) for l in board.GetEnabledLayers().CuStack()]
    names = [n for n in copper if n not in planes or '--use-planes' in sys.argv]
    layers = [(n, lids[n]) for n in names]
    via_extra = [(n, lids[n]) for n in copper if n not in names]
    if '--clear' in sys.argv:
        # rip up every unlocked track and via (except ground) inside a box, to route it again cleanly
        x0, y0, x1, y1 = [float(v) for v in sys.argv[sys.argv.index('--clear') + 1].split(',')]
        gone = 0
        for t in list(board.GetTracks()):
            if t.IsLocked() or t.GetNetname() == 'GND':
                continue
            bb = t.GetBoundingBox()
            if to_mm(bb.GetX()) >= x0 and to_mm(bb.GetRight()) <= x1 and to_mm(bb.GetY()) >= y0 and to_mm(bb.GetBottom()) <= y1:
                board.Delete(t); gone += 1
        print(f'  cleared {gone} tracks and vias in the box')
    if '--no-stitch' not in sys.argv:
        print(f'  stitched {stitch_ground(board, L, rules)} ground vias')
    rpt = drc(board, pcb)
    best_open = 10 ** 9
    for rnd in range(rounds):
        pairs = parse_pairs(rpt)
        if not pairs:
            break
        pairs.sort(key=lambda ab: (ab[0][0] - ab[1][0]) ** 2 + (ab[0][1] - ab[1][1]) ** 2)
        if '--first' in sys.argv:
            # nets that were walled in before: route them ahead of everything the --clear box freed
            first = sys.argv[sys.argv.index('--first') + 1].split(',')
            def rank(ab):
                txt = ab[0][2] + ab[1][2]
                return next((k for k, n in enumerate(first) if '[' + n + ']' in txt), len(first))
            pairs.sort(key=rank)
        ripup = '--no-ripup' not in sys.argv and rnd >= int(sys.argv[sys.argv.index('--ripup-from') + 1] if '--ripup-from' in sys.argv else 0)
        done = failed = 0
        ripped_nets = set()
        for a, b in pairs:
            if a[2].startswith('Zone') and b[2].startswith('Zone'):
                continue
            net = re.search(r'\[([^\]]*)\]', a[2] if not a[2].startswith('Zone') else b[2]).group(1)
            ni = board.FindNet(net)
            if ni is None:
                continue
            width, clear = rules.for_net(net)
            ends = [e for e in (a, b) if not e[2].startswith('Zone')]
            to_plane = len(ends) == 1 or net == 'GND'
            if to_plane:
                ex, ey = ends[0][0], ends[0][1]
                box = (ex - 6, ey - 6, ex + 6, ey + 6)
            else:
                pad_ = float(sys.argv[sys.argv.index('--pad') + 1]) if '--pad' in sys.argv else 8
                box = (min(a[0], b[0]) - pad_, min(a[1], b[1]) - pad_, max(a[0], b[0]) + pad_, max(a[1], b[1]) + pad_)
            win = Window(board, *box, layers, ni.GetNetCode(), width, clear, keepouts, rules, via_extra)
            ia = find_item(board, ends[0][0], ends[0][1], ends[0][3], ends[0][2], lids)
            if ia is None:
                failed += 1; continue
            ib = None
            if not to_plane:
                ib = find_item(board, ends[1][0], ends[1][1], ends[1][3], ends[1][2], lids)
                if ib is None:
                    failed += 1; continue

            def island(item):
                """The item and the same-net tracks and vias joined to it (an escape via reaches every layer)."""
                got = [item]; seen = {item.m_Uuid.AsString()}
                cand = [t for t in board.GetTracks() if t.GetNetCode() == item.GetNetCode()]
                grow = True
                while grow:
                    grow = False
                    for t in cand:
                        k = t.m_Uuid.AsString()
                        if k in seen:
                            continue
                        if any(t.GetEffectiveShape().Collide(g.GetEffectiveShape(), 0) for g in got
                               if (t.GetClass() == 'PCB_VIA' or g.GetClass() == 'PCB_VIA' or g.Type() == pcbnew.PCB_PAD_T
                                   or t.GetLayer() == g.GetLayer())):
                            got.append(t); seen.add(k); grow = True
                return got

            def cells_of(item):
                out = set()
                for it in island(item):
                    if it.GetClass() == 'PCB_VIA':
                        c = it.GetPosition(); i, j = win.idx(to_mm(c.x), to_mm(c.y))
                        if 0 <= i < win.nx and 0 <= j < win.ny:
                            for li in range(len(win.layers)):
                                out.add((li, i, j))
                    else:
                        out |= item_cells(win, board, it, lids)
                return out

            def search():
                st = cells_of(ia)
                gs = set() if to_plane else cells_of(ib)
                return st, gs

            starts, goals = search()
            path = None
            for attempt in range(3):
                rs, cs = region(win, starts)
                walled = []
                if to_plane:
                    if cs and not any(win.via_ok[j, i] for (l, i, j) in rs):
                        walled.append(rs)
                else:
                    if cs and not (rs & goals):
                        walled.append(rs)
                    rg, cg = region(win, goals)
                    if cg and not (rg & starts) and not (cs and not (rs & goals) and rg == rs):
                        if not (rg & rs):
                            walled.append(rg)
                if not walled:
                    if to_plane:
                        path = astar(win, starts, set(), goal_any_via=True)
                        if path:
                            path = path + [((path[-1][0] + 1) % len(layers), path[-1][1], path[-1][2])]
                    else:
                        path = astar(win, starts, goals)
                    break
                if not ripup:
                    break
                bl = []
                for reg in walled:
                    bl += blockers(board, win, reg, ni.GetNetCode(), width, clear, rules)
                uniq = {t.m_Uuid.AsString(): t for t in bl}
                if not uniq or len(uniq) > 30:
                    break
                names = sorted({t.GetNetname() for t in uniq.values()})
                ripped_nets.update(names)
                for t in uniq.values():
                    board.Delete(t)
                print(f'    {net}: moved {len(uniq)} segments of {names[:5]} out of the way')
                win = Window(board, *box, layers, ni.GetNetCode(), width, clear, keepouts, rules, via_extra)
                starts, goals = search()
            if not path:
                failed += 1
                print(f'    no path for {net} near ({ends[0][0]:.1f}, {ends[0][1]:.1f})')
                continue
            add_path(board, win, path, ni, width)
            done += 1
        rpt = drc(board, pcb)
        open_pads = int(re.search(r'Found (\d+) unconnected', open(rpt).read()).group(1))
        print(f'  round {rnd + 1}: routed {done}, failed {failed}, {open_pads} pads still open')
        if open_pads < best_open:
            best_open = open_pads
            board.Save(pcb + '.best')
    board.Save(pcb)
    for line in open(rpt):
        if line.startswith('** Found'):
            print('  ' + line.strip())

if __name__ == '__main__':
    main()
