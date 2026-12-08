#!/usr/bin/env python3
"""Draw a whole netlist: every live node, every wire, and how they connect.

Works for one translation unit or a linked program (Doom: 82 TUs, ~168k
nodes).  The compiler writes the dump; this only parses, lays out and draws.

  * data edges -- in0/in1/in2, the combinational fabric
  * ff edges   -- FFLOP_WR(slot) -> the next FFLOP_RD(slot), the only cycles
  * call edges -- CORE_CALL/CORE_TAIL/CALL_IND -> the callee's entry

Wire ids restart at 0 for every translation unit, so nodes are keyed by
(TU, wire).  For linked programs the dump comes from the linker's per-TU hook
(`CF_LINK_NETLIST`), which appends `=== TU: <path> ===` before each unit.

Outputs, one layout so they agree:

  --poster     static SVG: cores packed by a squarified treemap, longest-path
               layered inside each core.  Nodes are drawn as one path per
               (category, size) so 168k of them stay a few MB.
  --viewer     self-contained HTML (JSON embedded, works from file://) with
               pan/zoom, search, and click-to-highlight fan-in/fan-out.
  --core-svg   one core drawn large and labelled.

Usage
-----
    ./tools/netlist_graph.py examples/c/gameboy/gb_core.c \
        --poster docs/img/gb_netlist_graph.svg \
        --viewer docs/netlist/gb_netlist.html \
        --core gb_render_line --core-svg docs/img/gb_netlist_core.svg

    ./tools/netlist_graph.py -I src a.c b.c --label doom        # linked
    ./tools/netlist_graph.py --dump netlist.txt --label doom    # replay

Layout is deterministic: sorted areas, stable ordering, no random seed.
"""
import argparse
import json
import math
import os
import re
import shutil
import subprocess
import sys
import tempfile
from collections import defaultdict

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from netlist_svg import (  # noqa: E402  (same-directory tool module)
    CATEGORIES, INK_DARK, INK_MUTED, PAPER, category_of, esc, heat_colour, role_of,
)

HEAT_LEGEND = (
    ("1 (cold)", "#3B82F6"),
    ("10", "#10B981"),
    ("100", "#F59E0B"),
    ("1k", "#F97316"),
    ("10k+ (hot)", "#EF4444"),
)


def heat_tint(h):
    if h >= 10000:
        return "#FEE2E2"
    if h >= 1000:
        return "#FFEDD5"
    if h >= 100:
        return "#FEF3C7"
    if h >= 10:
        return "#D1FAE5"
    return "#EFF6FF"

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

CORE_RE = re.compile(r"^=== IP Core: (\S+)")
TU_RE = re.compile(r"^=== TU: (.+) ===$")
NODE_RE = re.compile(r"^\s+w(\d+)\s+(\S+)\s+in=\(([^)]*)\)(.*)$")


class Node:
    __slots__ = ("w", "op", "core", "tu", "ins_w", "ins", "slot", "callee", "heat")

    def __init__(self, w, op, core, tu, ins_w, slot, callee, heat=0):
        self.w = w
        self.op = op
        self.core = core
        self.tu = tu
        self.ins_w = ins_w
        self.ins = ()
        self.slot = slot
        self.callee = callee
        self.heat = heat


# --------------------------------------------------------------------------
# Parse
# --------------------------------------------------------------------------
def parse(text, fallback_tu="<source>"):
    """-> (nodes, cores, order).  cores: [{name, tu, first}]; order: [node]."""
    nodes = []
    cores = []
    order = []
    wire_maps = defaultdict(dict)   # tu index -> {wire: node id}
    tu_index = {}
    tu = fallback_tu
    core = -1
    for line in text.splitlines():
        m = TU_RE.match(line)
        if m:
            tu = m.group(1).strip()
            continue
        m = CORE_RE.match(line)
        if m:
            cores.append({"name": m.group(1), "tu": tu, "first": -1, "nodes": 0})
            core = len(cores) - 1
            continue
        m = NODE_RE.match(line)
        if not m:
            continue
        w = int(m.group(1))
        ins = [int(t.strip()) for t in m.group(3).split(",")
               if t.strip() and t.strip() != "-"]
        tail = m.group(4)
        slot = re.search(r"slot=(-?\d+)", tail)
        callee = re.search(r"core=(\S+)", tail)
        heat = re.search(r"heat=(\d+)", tail)
        tidx = tu_index.setdefault(tu, len(tu_index))
        n = Node(w, m.group(2), core, tidx, ins,
                 int(slot.group(1)) if slot else -1,
                 callee.group(1) if callee else None,
                 int(heat.group(1)) if heat else 0)
        wire_maps[tidx][w] = len(nodes)
        if core >= 0:
            if cores[core]["first"] < 0:
                cores[core]["first"] = len(nodes)
            cores[core]["nodes"] += 1
        nodes.append(n)
        order.append(len(nodes) - 1)

    for n in nodes:
        wm = wire_maps[n.tu]
        n.ins = tuple(wm[w] for w in n.ins_w if w in wm)
    for core_idx, c in enumerate(cores):
        if c["first"] < 0:
            c["first"] = None
    return nodes, cores, order


def build_model(nodes, cores, order):
    # data edges
    data = []
    for nid in order:
        n = nodes[nid]
        for i in n.ins:
            data.append((i, nid))

    # flip-flop slot edges: program order is the dump order
    last = {}
    by_core = defaultdict(list)
    for nid in order:
        by_core[nodes[nid].core].append(nid)
    ff = []
    for _core, wires in by_core.items():
        last = {}
        for nid in wires:
            n = nodes[nid]
            if n.op == "FFLOP_WR" and n.slot >= 0:
                last[n.slot] = nid
            elif n.op == "FFLOP_RD" and n.slot >= 0:
                if n.slot in last:
                    ff.append((last[n.slot], nid))

    # call edges: resolve the callee name against this TU first (statics and
    # recursion), then any other TU (the linker's cross-TU symbols).
    by_name = defaultdict(list)
    for ci, c in enumerate(cores):
        by_name[c["name"]].append(ci)
    calls = []
    for nid in order:
        n = nodes[nid]
        if n.op not in ("CORE_CALL", "CORE_TAIL", "CALL_IND") or not n.callee:
            continue
        own = [ci for ci in by_name.get(n.callee, ())
               if cores[ci]["tu"] == n.tu]
        cands = own or by_name.get(n.callee)
        if not cands:
            continue
        dst_core = max(cands, key=lambda ci: cores[ci]["nodes"])
        dst = cores[dst_core]["first"]
        if dst is not None:
            calls.append((nid, dst))

    return {
        "nodes": nodes, "cores": cores, "order": order,
        "data": data, "ff": ff, "calls": calls,
        "core_wires": by_core,
    }


# --------------------------------------------------------------------------
# Layout
# --------------------------------------------------------------------------
def _worst(row, short):
    s = sum(a for _, a in row)
    if s <= 0:
        return float("inf")
    mx = max(a for _, a in row)
    mn = max(1e-9, min(a for _, a in row))
    return max(short * short * mx / (s * s), (s * s) / (short * short * mn))


def _squarify(vals, x, y, w, h, out):
    i, n = 0, len(vals)
    while i < n:
        short = min(w, h)
        row = [vals[i]]
        i += 1
        while i < n and _worst(row + [vals[i]], short) <= _worst(row, short):
            row.append(vals[i])
            i += 1
        s = sum(a for _, a in row)
        if w >= h:
            cw = s / h if h else 0
            yy = y
            for k, a in row:
                ch = a / cw if cw else 0
                out[k] = (x, yy, cw, ch)
                yy += ch
            x += cw
            w -= cw
        else:
            ch = s / w if w else 0
            xx = x
            for k, a in row:
                cw = a / ch if ch else 0
                out[k] = (xx, y, cw, ch)
                xx += cw
            y += ch
            h -= ch


def treemap(nodes, cores, x, y, w, h, min_px2=900.0):
    total = len(nodes)
    scale = (w * h) / float(total) if total else 1.0
    min_val = min_px2 / scale
    # Floor tiny cores to a legible size, then rescale the floored values so
    # the treemap still fills the rectangle exactly.  Without the second
    # normalisation 1,000 small Doom cores overflow the canvas by 40%.
    vals = [(ci, max(c["nodes"], min_val)) for ci, c in enumerate(cores)
            if c["nodes"]]
    tot = sum(v for _, v in vals) or 1.0
    k = (w * h) / tot
    items = [(ci, v * k) for ci, v in vals]
    items.sort(key=lambda kv: (-kv[1], kv[0]))
    out = {}
    _squarify(items, x, y, w, h, out)
    return out


def _packed_cols(layer_sizes, rows):
    cols, cur = 0, 0
    for size in layer_sizes:
        left = size
        while left > 0:
            take = min(rows, left)
            if cur and cur + take <= rows:
                cur += take
            else:
                if cur:
                    cols += 1
                cur = take
            left -= take
    return cols + (1 if cur else 0)


def _choose_rows(layer_sizes, target_ratio, rmin=4):
    if not layer_sizes:
        return 1
    best, score = layer_sizes[0], float("inf")
    for R in range(rmin, max(layer_sizes) + 1):
        ratio = _packed_cols(layer_sizes, R) / float(R)
        s = abs(math.log(max(1e-9, ratio) / target_ratio))
        if s < score:
            best, score = R, s
    return best


def packed_columns(layers, maxd, rows, key):
    columns = []
    cur = []
    for d in range(maxd + 1):
        layer = sorted(layers[d], key=lambda nid: (key[nid], nid))
        for start in range(0, len(layer), rows):
            chunk = layer[start:start + rows]
            if cur and len(cur) + len(chunk) <= rows:
                cur.extend(chunk)
            else:
                if cur:
                    columns.append(cur)
                cur = list(chunk)
    if cur:
        columns.append(cur)
    return columns


def core_layout(nodes, wires, box):
    """Wrapped layered DAG inside a cell.  Returns ({node: (x,y)}, meta)."""
    inset = set(wires)
    ins = {nid: tuple(i for i in nodes[nid].ins if i in inset) for nid in wires}
    succ = defaultdict(list)
    for nid in wires:
        for i in ins[nid]:
            succ[i].append(nid)

    depth = {}

    def dep(nid, seen=()):
        if nid in depth:
            return depth[nid]
        if nid in seen:
            return 0
        d = 0
        for i in ins[nid]:
            d = max(d, dep(i, seen + (nid,)) + 1)
        depth[nid] = d
        return d

    for nid in wires:
        dep(nid)
    maxd = max(depth.values()) if depth else 0
    layers = defaultdict(list)
    for nid in wires:
        layers[depth[nid]].append(nid)

    fy = {nid: i for d in layers for i, nid in enumerate(layers[d])}
    for d in range(1, maxd + 1):
        layer = layers[d]
        rank = {}
        for nid in layer:
            vals = [fy[u] for u in ins[nid] if u in fy and depth[u] < d]
            rank[nid] = sum(vals) / len(vals) if vals else fy[nid]
        for i, nid in enumerate(sorted(layer, key=lambda x: (rank[x], x))):
            fy[nid] = i
    by = dict(fy)
    for d in range(maxd - 1, -1, -1):
        layer = layers[d]
        rank = {}
        for nid in layer:
            vals = [by[s] for s in succ[nid] if s in by and depth[s] > d]
            rank[nid] = sum(vals) / len(vals) if vals else by[nid]
        for i, nid in enumerate(sorted(layer, key=lambda x: (rank[x], x))):
            by[nid] = i
    key = {nid: fy[nid] + by[nid] for nid in wires}

    x0, y0, cw, ch = box
    sizes = [len(layers[d]) for d in range(maxd + 1)]
    rows = _choose_rows(sizes, max(0.2, cw / max(1.0, ch)))
    columns = packed_columns(layers, maxd, rows, key)
    cols = len(columns)
    pos = {}
    for c, col in enumerate(columns):
        for r, nid in enumerate(col):
            pos[nid] = (x0 + cw * (c + 0.5) / max(1, cols),
                        y0 + ch * (r + 0.5) / rows)
    return pos, {"cols": cols, "rows": rows, "depth": maxd}


def canvas_size(n):
    area = max(1.70e6, n * 46.0)
    w = int(round(math.sqrt(area * 1.36) / 10.0) * 10)
    h = int(round(w / 1.36 / 10.0) * 10)
    return w, h


def geom(model, width, height, header=118, footer=74, margin=44):
    boxes = treemap(model["nodes"], model["cores"], margin, header,
                    width - 2 * margin, height - header - footer)
    pos, meta = {}, {}
    for ci, box in boxes.items():
        px, py, pw, ph = box
        label = ph > 64 and pw > 92
        inner = (px + 4, py + (15 if label else 4),
                 max(1, pw - 8), max(1, ph - (19 if label else 8)))
        wires = model["core_wires"].get(ci, ())
        p, md = core_layout(model["nodes"], wires, inner)
        pos.update(p)
        md["w"], md["h"] = inner[2], inner[3]
        meta[ci] = md
    return boxes, pos, meta


# --------------------------------------------------------------------------
# Poster
# --------------------------------------------------------------------------
def fmt(v):
    return f"{v:.1f}".rstrip("0").rstrip(".")


def render_poster(model, boxes, pos, meta, width, height, source, cmd, ntus):
    nodes, order, cores = model["nodes"], model["order"], model["cores"]
    data, ff, calls = model["data"], model["ff"], model["calls"]
    total = len(order)
    out = []
    A = out.append

    A(f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {width} {height}" '
      f'width="{width}" height="{height}" role="img" aria-labelledby="t d">')
    A(f'<title id="t">{esc(os.path.basename(source))}: all {total:,} live nodes '
      f'and {len(data):,} data edges</title>')
    A(f'<desc id="d">Every live netlist node of {esc(source)}'
      f'{"" if ntus < 2 else f" ({ntus} translation units)"}, grouped into '
      f'{len(cores):,} IP core clusters packed by area, laid out by dataflow '
      f'depth inside each cluster. Edges are operand wires; orange edges cross '
      f'flip-flop slots; dashed purple curves are IP-core calls.</desc>')
    A(f'<rect width="{width}" height="{height}" fill="{PAPER}"/>')
    A('<defs><style>')
    A('  text{font-family:ui-monospace,SFMono-Regular,Menlo,monospace}')
    A(f'  .t{{font-size:20px;font-weight:700;fill:{INK_DARK}}}')
    A(f'  .s{{font-size:12px;fill:{INK_DARK}}}')
    A(f'  .m{{font-size:10px;fill:{INK_MUTED}}}')
    A('  .cn{font-size:7px;fill:#41564a}')
    A('</style></defs>')

    A(f'<text class="t" x="44" y="40">'
      f'{esc(os.path.basename(source))} — the whole netlist</text>')
    A(f'<text class="s" x="44" y="62">{esc(source)}'
      f'{"" if ntus < 2 else f" · {ntus} TUs"} · {total:,} live nodes · '
      f'{len(data):,} data edges · {len(ff):,} flip-flop edges · '
      f'{len(calls):,} IP-core calls · {len(cores):,} cores</text>')
    A(f'<text class="m" x="44" y="80">{esc(cmd)}</text>')

    lx = 44
    has_heat = any(nodes[n].heat > 0 for n in order)
    if has_heat:
        A(f'<text class="m" x="{lx}" y="98">heat:</text>')
        lx += 36
        for label, colour in HEAT_LEGEND:
            A(f'<rect x="{fmt(lx)}" y="90" width="8" height="8" fill="{colour}"/>')
            A(f'<text class="m" x="{fmt(lx + 12)}" y="98">{esc(label)}</text>')
            lx += 12 + 5.9 * len(label) + 18
    else:
        present = {category_of(nodes[n].op)[0] for n in order}
        for tag, label, colour, _m in CATEGORIES:
            if tag not in present:
                continue
            A(f'<rect x="{lx}" y="90" width="8" height="8" fill="{colour}"/>')
            A(f'<text class="m" x="{lx + 12}" y="98">{esc(tag)} {esc(label)}</text>')
            lx += 12 + 5.9 * len(f"{tag} {label}") + 20
    lx += 8
    for label, colour, dash in (("wire", "#2F4A3C", ""),
                                ("ff slot", "#D55E00", ""),
                                ("core call", "#6A3D9A", 'stroke-dasharray="3 2"')):
        A(f'<line x1="{fmt(lx)}" y1="94" x2="{fmt(lx + 16)}" y2="94" '
          f'stroke="{colour}" stroke-width="1.3" {dash}/>')
        A(f'<text class="m" x="{fmt(lx + 21)}" y="98">{label}</text>')
        lx += 21 + 6.2 * len(label) + 20

    # cluster backgrounds + names
    dup = defaultdict(int)
    for c in cores:
        dup[c["name"]] += 1
    for ci, (bx, by, bw, bh) in boxes.items():
        A(f'<rect x="{fmt(bx + 1)}" y="{fmt(by + 1)}" width="{fmt(bw - 2)}" '
          f'height="{fmt(bh - 2)}" fill="#EDF4E6" stroke="#B9CCBB" '
          f'stroke-width="1"/>')
        c = cores[ci]
        if bh > 64 and bw > 92 and c["nodes"] >= 12:
            name = c["name"]
            if dup[name] > 1 and len(name) < 24:
                name += " ·" + os.path.basename(c["tu"])[:14]
            if 6.2 * len(name) < bw - 8:
                A(f'<text class="cn" x="{fmt(bx + 5)}" y="{fmt(by + 11)}">'
                  f'{esc(name)}</text>')

    # core-call curves between cluster centres, deduped by pair
    def centre(ci):
        b = boxes.get(ci)
        return (b[0] + b[2] / 2, b[1] + b[3] / 2) if b else None

    seen = set()
    call_path = []
    for src, dst in calls:
        a, b = centre(nodes[src].core), centre(nodes[dst].core)
        if not a or not b or a == b:
            continue
        pair = (nodes[src].core, nodes[dst].core)
        if pair in seen:
            continue
        seen.add(pair)
        mx, my = (a[0] + b[0]) / 2, (a[1] + b[1]) / 2 - 30
        call_path.append(f"M{fmt(a[0])} {fmt(a[1])}Q{fmt(mx)} {fmt(my)} "
                         f"{fmt(b[0])} {fmt(b[1])}")
    if call_path:
        A(f'<path d="{"".join(call_path)}" fill="none" stroke="#6A3D9A" '
          f'stroke-width="1" opacity="0.3" stroke-dasharray="4 3"/>')

    # edges, grouped by (TU, kind, colour) so each <path> has one stroke
    edge_paths = defaultdict(list)
    for kind, edges, colour, w_, alpha in (
            ("data", data, "#2F4A3C", 0.55, 0.30),
            ("ff", ff, "#D55E00", 1.1, 0.55)):
        for src, dst in edges:
            p, q = pos.get(src), pos.get(dst)
            if p and q:
                if has_heat and kind == "data":
                    eh = min(nodes[src].heat, nodes[dst].heat)
                    ec = heat_colour(eh)
                    ew = 1.4 if eh >= 1000 else (1.0 if eh >= 100 else 0.55)
                    ea = 0.80 if eh >= 1000 else (0.55 if eh >= 100 else 0.25)
                else:
                    ec, ew, ea = colour, w_, alpha
                edge_paths[(nodes[src].tu, kind, ec, ew, ea)].append(
                    f"M{fmt(p[0])} {fmt(p[1])}L{fmt(q[0])} {fmt(q[1])}")
    for (tu, kind, colour, w_, alpha), d in sorted(edge_paths.items()):
        A(f'<path d="{"".join(d)}" fill="none" stroke="{colour}" '
          f'stroke-width="{w_}" opacity="{alpha}"/>')

    # nodes: one path per (colour, rounded size); ~15 bytes/node at 168k nodes
    buckets = defaultdict(list)
    for nid in order:
        p = pos.get(nid)
        if not p:
            continue
        n = nodes[nid]
        colour = heat_colour(n.heat) if has_heat else category_of(n.op)[2]
        m = meta.get(n.core) or {"cols": 1, "rows": 1, "w": 10, "h": 10}
        pix = max(1.2, min(4.4, min(m["w"] / max(1, m["cols"]),
                                    m["h"] / max(1, m["rows"])) * 0.62))
        pix = round(pix * 2) / 2
        buckets[(colour, pix)].append(
            f"M{fmt(p[0] - pix / 2)} {fmt(p[1] - pix / 2)}"
            f"h{fmt(pix)}v{fmt(pix)}h-{fmt(pix)}z")
    for (colour, pix), d in sorted(buckets.items()):
        A(f'<path d="{"".join(d)}" fill="{colour}" stroke="none" '
          f'opacity="0.92"/>')

    A(f'<text class="m" x="44" y="{height - 46}">Each square is one live '
      f'node; each line is one operand wire. Cluster area is proportional to '
      f'nodes.</text>')
    A(f'<text class="m" x="44" y="{height - 31}">Inside a cluster, left to '
      f'right is dataflow order (layers packed to fit), top to bottom is the '
      f'barycentre lane. Memory aliasing is not drawn: MEM_ST and MEM_LD share '
      f'one port, they have no dataflow edge.</text>')
    A(f'<text class="m" x="44" y="{height - 16}">Colours are node categories; '
      f'counts are post-DCE live nodes for the host target. Generated by '
      f'tools/netlist_graph.py.</text>')
    A('</svg>')
    return "\n".join(out) + "\n"


# --------------------------------------------------------------------------
# Single-core detail SVG
# --------------------------------------------------------------------------
def pick_core(model, wanted):
    cores = model["cores"]
    counts = defaultdict(int)
    for nid in model["order"]:
        counts[model["nodes"][nid].core] += 1
    if wanted:
        cands = [ci for ci, c in enumerate(cores) if c["name"] == wanted]
        if not cands:
            top = sorted(counts.items(), key=lambda kv: -kv[1])[:12]
            names = ", ".join(cores[ci]["name"] for ci, _ in top)
            sys.exit(f"netlist_graph: no core '{wanted}'. Largest: {names}")
        return max(cands, key=lambda ci: counts[ci])
    if not counts:
        sys.exit("netlist_graph: no nodes to draw")
    return max(counts, key=lambda ci: counts[ci])


def render_core_svg(model, core, path, source):
    nodes, order, cores = model["nodes"], model["order"], model["cores"]
    wires = model["core_wires"].get(core, ())
    if not wires:
        sys.exit("netlist_graph: empty core")
    name = cores[core]["name"]
    inset = set(wires)
    depth = {}

    def dep(nid, seen=()):
        if nid in depth:
            return depth[nid]
        if nid in seen:
            return 0
        d = 0
        for i in nodes[nid].ins:
            if i in inset:
                d = max(d, dep(i, seen + (nid,)) + 1)
        depth[nid] = d
        return d

    for nid in wires:
        dep(nid)
    layers = defaultdict(list)
    for nid in wires:
        layers[depth[nid]].append(nid)
    nlayers = max(depth.values()) + 1
    sizes = [len(layers[d]) for d in range(nlayers)]
    BW, BH, GX, GY = 62, 20, 7, 5
    left, top = 70, 128
    rows = _choose_rows(sizes, 1.9 * (BH + GY) / (BW + GX))
    columns = packed_columns(layers, nlayers - 1, rows, {nid: nid for nid in wires})
    cols = len(columns)
    W = left * 2 + cols * BW + max(0, cols - 1) * GX
    H = top + rows * (BH + GY) + 66
    pos = {}
    for c, col in enumerate(columns):
        for r, nid in enumerate(col):
            pos[nid] = (left + c * (BW + GX), top + r * (BH + GY))

    edges = [(s, t) for s, t in model["data"] if s in inset and t in inset]
    out = []
    A = out.append
    A(f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {W} {H}" '
      f'width="{W}" height="{H}" role="img" aria-labelledby="t d">')
    A(f'<title id="t">{esc(name)}: {len(wires)} netlist nodes, '
      f'{nlayers} layers</title>')
    A(f'<desc id="d">Every live node of {esc(name)} in {esc(source)}, laid out '
      f'left to right by dataflow depth, labelled with its netlist opcode.</desc>')
    A(f'<rect width="{W}" height="{H}" fill="{PAPER}"/>')
    A('<defs><style>')
    A('  text{font-family:ui-monospace,SFMono-Regular,Menlo,monospace}')
    A(f'  .t{{font-size:19px;font-weight:700;fill:{INK_DARK}}}')
    A(f'  .s{{font-size:11px;fill:{INK_DARK}}}')
    A(f'  .m{{font-size:9.5px;fill:{INK_MUTED}}}')
    A('  .op{font-size:7px;fill:#12261c}')
    A('</style></defs>')
    A(f'<text class="t" x="{left}" y="40">{esc(name)} — one IP core, '
      f'every node</text>')
    A(f'<text class="s" x="{left}" y="62">{esc(source)} · {len(wires)} live '
      f'nodes · {len(edges)} operand wires · {nlayers} dataflow layers</text>')
    A(f'<text class="m" x="{left}" y="80">Left to right is dataflow order '
      f'(layers packed to fit). Box colour = node category. Read it as: the '
      f'first columns compute addresses, the last write memory and return.</text>')
    has_heat = any(nodes[nid].heat > 0 for nid in wires)
    lx = left
    if has_heat:
        A(f'<text class="m" x="{fmt(lx)}" y="100">heat:</text>')
        lx += 34
        for label, colour in HEAT_LEGEND:
            A(f'<rect x="{fmt(lx)}" y="92" width="8" height="8" fill="{colour}"/>')
            A(f'<text class="m" x="{fmt(lx + 12)}" y="100">{esc(label)}</text>')
            lx += 12 + 5.9 * len(label) + 18
    else:
        present = {category_of(nodes[nid].op)[0] for nid in wires}
        for tag, label, colour, _m in CATEGORIES:
            if tag not in present:
                continue
            A(f'<rect x="{fmt(lx)}" y="92" width="8" height="8" fill="{colour}"/>')
            A(f'<text class="m" x="{fmt(lx + 12)}" y="100">{esc(tag)} '
              f'{esc(label)}</text>')
            lx += 12 + 5.9 * len(f"{tag} {label}") + 18

    for src, dst in edges:
        x1, y1 = pos[src]
        x2, y2 = pos[dst]
        if has_heat:
            eh = min(nodes[src].heat, nodes[dst].heat)
            ec = heat_colour(eh)
            ew = 1.6 if eh >= 10000 else (1.3 if eh >= 1000 else (1.0 if eh >= 100 else 0.7))
            ea = 0.85 if eh >= 1000 else (0.65 if eh >= 100 else 0.40)
        else:
            ec, ew, ea = "#7C9484", 0.7, 0.55
        A(f'<path d="M{fmt(x1 + BW)} {fmt(y1 + BH / 2)}C{fmt(x1 + BW + 4)} '
          f'{fmt(y1 + BH / 2)} {fmt(x2 - 4)} {fmt(y2 + BH / 2)} '
          f'{fmt(x2)} {fmt(y2 + BH / 2)}" fill="none" stroke="{ec}" '
          f'stroke-width="{ew}" opacity="{ea}"/>')

    for nid in wires:
        x, y = pos[nid]
        n = nodes[nid]
        colour = heat_colour(n.heat) if has_heat else category_of(n.op)[2]
        fill_col = heat_tint(n.heat) if has_heat else "#FFFFFF"
        stroke_col = colour if (has_heat and n.heat >= 100) else "#B9CCBB"
        stroke_w = "1.1" if (has_heat and n.heat >= 1000) else "0.7"
        heat_tip = f" · heat={n.heat}" if has_heat else ""
        ins = " ".join("w" + str(nodes[i].w) for i in n.ins) or "none"
        A(f'<g><title>w{n.w} {esc(n.op)} — in: {esc(ins)} · '
          f'{esc(role_of(n.op))}{heat_tip}</title>')
        A(f'<rect x="{fmt(x)}" y="{fmt(y)}" width="{BW}" height="{BH}" rx="2" '
          f'fill="{fill_col}" stroke="{stroke_col}" stroke-width="{stroke_w}"/>')
        A(f'<rect x="{fmt(x)}" y="{fmt(y)}" width="3.5" height="{BH}" rx="1" '
          f'fill="{colour}"/>')
        A(f'<text class="op" x="{fmt(x + BW / 2 + 1)}" y="{fmt(y + 13)}" '
          f'text-anchor="middle">{esc(n.op)}</text>')
        A('</g>')

    A(f'<text class="m" x="{left}" y="{H - 40}">Wire ids are the compiler\'s '
      f'netlist indices inside this translation unit. Hover a box for its '
      f'inputs and RTL role.</text>')
    A(f'<text class="m" x="{left}" y="{H - 24}">Generated by '
      f'tools/netlist_graph.py — do not edit.</text>')
    A('</svg>')
    with open(path, "w") as f:
        f.write("\n".join(out) + "\n")
    return len(wires), len(edges), nlayers, W, H


# --------------------------------------------------------------------------
# Interactive viewer
# --------------------------------------------------------------------------
VIEWER_JS = r"""
const DATA = JSON.parse(document.getElementById('data').textContent);
const OPS = DATA.ops, NODES = DATA.nodes, EDGES = DATA.edges, CORES = DATA.cores;
const CAT = DATA.cat, OPCAT = DATA.opcat, CATCOL = DATA.catcol, W = DATA.w, H = DATA.h;
const BOX = DATA.box;
// world-space dot size from the node density (Doom packs 168k into one poster)
const RW = Math.min(2.2, Math.max(0.8, Math.sqrt((BOX[2] * BOX[3]) / NODES.length) * 0.32));
const cv = document.getElementById('c'), ctx = cv.getContext('2d');
const tip = document.getElementById('tip'), stat = document.getElementById('stat');
const $ = id => document.getElementById(id);

const outE = Array.from({length: NODES.length}, () => []);
const inE  = Array.from({length: NODES.length}, () => []);
EDGES.forEach((e, i) => { outE[e[0]].push(i); inE[e[1]].push(i); });

const GRID = 24, grid = new Map();
const gk = (x, y) => ((x / GRID) | 0) + ',' + ((y / GRID) | 0);
NODES.forEach((n, i) => {
  const k = gk(n[1], n[2]);
  if (!grid.has(k)) grid.set(k, []);
  grid.get(k).push(i);
});

// Edge geometry is static: build three Path2D objects once.
function edgePath(type) {
  const p = new Path2D();
  for (const e of EDGES) {
    if (e[2] !== type) continue;
    const a = NODES[e[0]], b = NODES[e[1]];
    p.moveTo(a[1], a[2]); p.lineTo(b[1], b[2]);
  }
  return p;
}
const EPATH = [edgePath(0), edgePath(1), edgePath(2)];

let k = 1, tx = 0, ty = 0, dpr = 1, sel = -1, hover = -1, drag = null;
let roleFilter = '', coreFilter = -1;

function resize() {
  dpr = window.devicePixelRatio || 1;
  cv.width = cv.clientWidth * dpr;
  cv.height = cv.clientHeight * dpr;
  draw();
}
window.addEventListener('resize', resize);

function fit(x, y, w, h, pad = 40) {
  const sx = (cv.clientWidth - pad * 2) / Math.max(1, w);
  const sy = (cv.clientHeight - pad * 2) / Math.max(1, h);
  k = Math.min(sx, sy);
  tx = cv.clientWidth / 2 - (x + w / 2) * k;
  ty = cv.clientHeight / 2 - (y + h / 2) * k;
  draw();
}

function toWorld(px, py) { return [(px - tx) / k, (py - ty) / k]; }

function draw() {
  ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
  ctx.fillStyle = '#F6FAF0';
  ctx.fillRect(0, 0, cv.clientWidth, cv.clientHeight);
  ctx.save();
  ctx.translate(tx, ty);
  ctx.scale(k, k);

  CORES.forEach((c, i) => {
    ctx.fillStyle = i === coreFilter ? '#E2EED6' : '#EDF4E6';
    ctx.strokeStyle = '#D3E1C6';
    ctx.lineWidth = 1 / k;
    ctx.fillRect(c[1], c[2], c[3], c[4]);
    ctx.strokeRect(c[1], c[2], c[3], c[4]);
  });

  const base = sel >= 0 || roleFilter || coreFilter >= 0;
  const fade = base ? 0.08 : 1;
  const style = [['#2F4A3C', 0.7, [], 0.26], ['#D55E00', 1.1, [], 0.5],
                 ['#6A3D9A', 1.0, [4, 3], 0.25]];
  for (let t = 0; t < 3; t++) {
    const [colour, width, dash, alpha] = style[t];
    ctx.strokeStyle = colour; ctx.lineWidth = width / k;
    ctx.setLineDash(dash.map(v => v / k));
    ctx.globalAlpha = alpha * fade;
    ctx.stroke(EPATH[t]);
    ctx.globalAlpha = 1; ctx.setLineDash([]);
  }

  // nodes: cull to the viewport; at 168k this is what keeps panning usable
  const x0 = -tx / k, y0 = -ty / k;
  const x1 = x0 + cv.clientWidth / k, y1 = y0 + cv.clientHeight / k;
  const r = Math.max(0.5, Math.min(RW, 2.2 / k));
  for (let i = 0; i < NODES.length; i++) {
    const n = NODES[i];
    if (n[1] < x0 - r || n[1] > x1 + r || n[2] < y0 - r || n[2] > y1 + r) continue;
    let alpha = 1;
    if (sel >= 0) alpha = (i === sel) ? 1 : 0.3;
    else if (roleFilter && CAT[OPCAT[n[3]]] !== roleFilter) alpha = 0.2;
    else if (coreFilter >= 0 && n[4] !== coreFilter) alpha = 0.2;
    ctx.globalAlpha = alpha;
    ctx.fillStyle = CATCOL[CAT[OPCAT[n[3]]]];
    ctx.fillRect(n[1] - r, n[2] - r, 2 * r, 2 * r);
  }
  ctx.globalAlpha = 1;

  ctx.fillStyle = 'rgba(65,86,74,.9)';
  ctx.font = (9 / k) + 'px ui-monospace,Menlo,monospace';
  CORES.forEach(c => {
    if (c[3] * k > Math.max(70, c[0].length * 5.6 + 12) && c[4] * k > 26)
      ctx.fillText(c[0], c[1] + 4 / k, c[2] + 11 / k);
  });

  if (sel >= 0) {
    ctx.strokeStyle = '#D55E00'; ctx.lineWidth = 1.6 / k; ctx.beginPath();
    inE[sel].forEach(e => {
      const a = NODES[EDGES[e][0]], b = NODES[EDGES[e][1]];
      ctx.moveTo(a[1], a[2]); ctx.lineTo(b[1], b[2]);
    });
    ctx.stroke();
    ctx.strokeStyle = '#009E73'; ctx.beginPath();
    outE[sel].forEach(e => {
      const a = NODES[EDGES[e][0]], b = NODES[EDGES[e][1]];
      ctx.moveTo(a[1], a[2]); ctx.lineTo(b[1], b[2]);
    });
    ctx.stroke();
    const n = NODES[sel];
    ctx.strokeStyle = '#081820'; ctx.lineWidth = 1.4 / k;
    ctx.strokeRect(n[1] - 4 / k, n[2] - 4 / k, 8 / k, 8 / k);
  }
  if (hover >= 0 && hover !== sel) {
    const n = NODES[hover];
    ctx.strokeStyle = '#081820'; ctx.lineWidth = 1 / k;
    ctx.strokeRect(n[1] - 3 / k, n[2] - 3 / k, 6 / k, 6 / k);
  }
  ctx.restore();

  if (coreFilter >= 0) {
    const c = CORES[coreFilter];
    ctx.fillStyle = '#12261c';
    ctx.font = '600 12px ui-monospace,Menlo,monospace';
    ctx.fillText(c[0] + ' · ' + c[5] + ' nodes', 14, 20);
  }
}

function nodeName(i) { return 'w' + NODES[i][0]; }

function nearest(px, py) {
  const [wx, wy] = toWorld(px, py);
  const cx = (wx / GRID) | 0, cy = (wy / GRID) | 0;
  let best = -1, bd = 1e9;
  const rad = Math.max(1, Math.ceil(10 / k / GRID));
  for (let gx = cx - rad; gx <= cx + rad; gx++)
    for (let gy = cy - rad; gy <= cy + rad; gy++) {
      const cell = grid.get(gx + ',' + gy);
      if (!cell) continue;
      for (const i of cell) {
        const n = NODES[i];
        const d = (n[1] - wx) ** 2 + (n[2] - wy) ** 2;
        if (d < bd) { bd = d; best = i; }
      }
    }
  return bd <= (12 / k) ** 2 ? best : -1;
}

cv.addEventListener('mousemove', ev => {
  if (drag) {
    tx += ev.clientX - drag[0]; ty += ev.clientY - drag[1];
    drag = [ev.clientX, ev.clientY];
    draw(); return;
  }
  const rect = cv.getBoundingClientRect();
  const i = nearest(ev.clientX - rect.left, ev.clientY - rect.top);
  if (i !== hover) { hover = i; draw(); }
  if (i >= 0) {
    const n = NODES[i];
    tip.innerHTML = '<b>' + nodeName(i) + ' · ' + OPS[n[3]] + '</b><br>' +
      'core: ' + CORES[n[4]][0] + '<br>' +
      'lane x=' + n[1].toFixed(0) + ' y=' + n[2].toFixed(0) + '<br>' +
      'fan-in ' + inE[i].length + ' · fan-out ' + outE[i].length;
    tip.style.display = 'block';
    tip.style.left = (ev.clientX + 14) + 'px';
    tip.style.top = (ev.clientY + 14) + 'px';
  } else tip.style.display = 'none';
});
cv.addEventListener('mouseleave', () => { hover = -1; tip.style.display = 'none'; draw(); });
cv.addEventListener('mousedown', ev => { drag = [ev.clientX, ev.clientY]; });
window.addEventListener('mouseup', () => { drag = null; });
cv.addEventListener('click', ev => {
  const rect = cv.getBoundingClientRect();
  const i = nearest(ev.clientX - rect.left, ev.clientY - rect.top);
  sel = (i === sel) ? -1 : i;
  if (sel >= 0) stat.textContent = nodeName(sel) + ' · ' +
    OPS[NODES[sel][3]] + ' · ' + CORES[NODES[sel][4]][0] +
    ' · ' + inE[sel].length + ' in / ' + outE[sel].length + ' out';
  else stat.textContent = '';
  try { history.replaceState(null, '', sel >= 0 ? '#w=' + NODES[sel][0] : '#'); }
  catch (e) { /* file:// may refuse history writes */ }
  draw();
});
cv.addEventListener('wheel', ev => {
  ev.preventDefault();
  const rect = cv.getBoundingClientRect();
  const mx = ev.clientX - rect.left, my = ev.clientY - rect.top;
  const [wx, wy] = toWorld(mx, my);
  k *= ev.deltaY < 0 ? 1.18 : 1 / 1.18;
  k = Math.max(0.2, Math.min(80, k));
  tx = mx - wx * k; ty = my - wy * k;
  draw();
}, {passive: false});
cv.addEventListener('dblclick', () => fit(BOX[0], BOX[1], BOX[2], BOX[3]));

$('search').addEventListener('keydown', ev => {
  if (ev.key !== 'Enter') return;
  const q = ev.target.value.trim().toLowerCase();
  if (!q) return;
  let i = NODES.findIndex(n => OPS[n[3]].toLowerCase().includes(q) &&
                               (!roleFilter || CAT[OPCAT[n[3]]] === roleFilter));
  if (i < 0 && /^w?\d+$/.test(q))
    i = NODES.findIndex(n => n[0] === +q.replace('w', ''));
  if (i < 0) i = NODES.findIndex(n => CORES[n[4]][0].toLowerCase().includes(q));
  if (i >= 0) {
    sel = i;
    fit(NODES[i][1] - 60, NODES[i][2] - 60, 120, 120, 80);
    stat.textContent = nodeName(i) + ' · ' + OPS[NODES[i][3]] + ' · ' +
      CORES[NODES[i][4]][0];
    draw();
  } else stat.textContent = 'no match: ' + q;
});

$('roles').addEventListener('change', ev => { roleFilter = ev.target.value; draw(); });
$('core').addEventListener('change', ev => {
  coreFilter = +ev.target.value;
  if (coreFilter >= 0) {
    const c = CORES[coreFilter];
    fit(c[1], c[2], c[3], c[4], 60);
  } else fit(BOX[0], BOX[1], BOX[2], BOX[3]);
  draw();
});
$('fit').addEventListener('click', () => {
  coreFilter = -1; $('core').value = '-1'; fit(BOX[0], BOX[1], BOX[2], BOX[3]);
});
document.addEventListener('keydown', ev => {
  if (ev.key === '0') { fit(BOX[0], BOX[1], BOX[2], BOX[3]); }
  if (ev.key === '+' || ev.key === '=') { k *= 1.2; draw(); }
  if (ev.key === '-') { k /= 1.2; draw(); }
  if (ev.key === 'Escape') { sel = -1; stat.textContent = ''; draw(); }
});
resize(); fit(BOX[0], BOX[1], BOX[2], BOX[3]);
if (location.hash.startsWith('#w=')) {
  const i = NODES.findIndex(n => n[0] === +location.hash.slice(3));
  if (i >= 0) {
    sel = i;
    fit(NODES[i][1] - 80, NODES[i][2] - 80, 160, 160, 90);
    stat.textContent = nodeName(i) + ' · ' + OPS[NODES[i][3]] + ' · ' +
      CORES[NODES[i][4]][0] + ' · ' + inE[i].length + ' in / ' +
      outE[i].length + ' out';
    draw();
  }
}
"""

VIEWER_CSS = """
:root{color-scheme:light}
*{box-sizing:border-box}
html,body{margin:0;height:100%;background:#F6FAF0;color:#12261c;
  font:13px ui-monospace,SFMono-Regular,Menlo,monospace;overflow:hidden}
#bar{position:fixed;z-index:2;top:0;left:0;right:0;display:flex;gap:8px;
  align-items:center;padding:8px 12px;background:#EDF4E6;
  border-bottom:1px solid #D3E1C6;flex-wrap:wrap}
#bar b{font-size:13px;letter-spacing:.02em}
#bar input,#bar select,#bar button{font:inherit;background:#fff;
  border:1px solid #C3D4C0;border-radius:4px;padding:3px 6px;color:inherit}
#bar input{width:220px}
#stat{color:#4E6357;font-size:12px}
#c{position:absolute;inset:38px 0 0 0;width:100%;height:calc(100% - 38px);
  display:block;cursor:crosshair;touch-action:none}
#tip{position:fixed;display:none;z-index:3;pointer-events:none;background:#081820;
  color:#E0F8D0;padding:6px 8px;border-radius:4px;font-size:11px;line-height:1.5}
#legend{position:fixed;z-index:2;left:12px;bottom:10px;display:flex;gap:12px;
  flex-wrap:wrap;font-size:10px;color:#41564a;background:rgba(246,250,240,.9);
  padding:4px 6px;border-radius:4px}
#legend i{display:inline-block;width:8px;height:8px;margin-right:4px;
  vertical-align:-1px}
#help{position:fixed;z-index:2;right:12px;bottom:10px;font-size:10px;
  color:#4E6357}
"""


def render_viewer(model, boxes, pos, width, height, source, ntus):
    nodes, order, cores = model["nodes"], model["order"], model["cores"]
    data, ff, calls = model["data"], model["ff"], model["calls"]

    ops = sorted({nodes[nid].op for nid in order})
    opi = {op: i for i, op in enumerate(ops)}
    cat_of_op = {op: category_of(op)[0] for op in ops}
    catcol = {tag: colour for tag, _l, colour, _m in CATEGORIES}
    cats = sorted(set(cat_of_op.values()))

    used = sorted(boxes)
    rows = []
    idx = {}
    for nid in order:
        p = pos.get(nid)
        if not p:
            continue
        n = nodes[nid]
        if n.core not in idx:
            idx[n.core] = len(idx)
        i = idx[n.core]
        rows.append([n.w, round(p[0], 1), round(p[1], 1), opi[n.op], i])
    node_index = {}
    for j, row in enumerate(rows):
        node_index[(row[4], row[0])] = j

    def nid_to_row(nid):
        n = nodes[nid]
        return node_index.get((idx[n.core], n.w))

    edges = []
    for s, t in data:
        a, b = nid_to_row(s), nid_to_row(t)
        if a is not None and b is not None:
            edges.append([a, b, 0])
    for s, t in ff:
        a, b = nid_to_row(s), nid_to_row(t)
        if a is not None and b is not None:
            edges.append([a, b, 1])
    for s, t in calls:
        a, b = nid_to_row(s), nid_to_row(t)
        if a is not None and b is not None:
            edges.append([a, b, 2])

    dup = defaultdict(int)
    for c in cores:
        dup[c["name"]] += 1
    core_rows = []
    for nid_core, i in sorted(idx.items(), key=lambda kv: kv[1]):
        c = cores[nid_core]
        b = boxes.get(nid_core)
        if not b:
            continue
        name = c["name"] if dup[c["name"]] == 1 else f'{c["name"]} [{os.path.basename(c["tu"])}]'
        core_rows.append([name, round(b[0], 1), round(b[1], 1),
                          round(b[2], 1), round(b[3], 1), c["nodes"]])

    cat_index = {t: i for i, t in enumerate(cats)}
    opcat = [cat_index[cat_of_op[o]] for o in ops]
    payload = {
        "w": width, "h": height, "source": source, "tus": ntus,
        "box": [44, 118, width - 88, height - 192],
        "ops": ops, "cat": cats, "opcat": opcat, "catcol": catcol,
        "nodes": rows, "edges": edges, "cores": core_rows,
    }
    js = json.dumps(payload, separators=(",", ":"))
    role_opts = "".join(
        f'<option value="{esc(tag)}">{esc(tag)} · {esc(label)}</option>'
        for tag, label, _c, _m in CATEGORIES if tag in cats)
    core_opts = "".join(f'<option value="{i}">{esc(c[0])} ({c[5]})</option>'
                        for i, c in enumerate(core_rows))
    legend = "".join(
        f'<span><i style="background:{col}"></i>{esc(tag)} {esc(label)}</span>'
        for tag, label, col, _m in CATEGORIES if tag in cats)

    return f"""<!doctype html>
<html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>{esc(os.path.basename(source))} — netlist graph</title>
<style>{VIEWER_CSS}</style></head>
<body>
<div id="bar">
  <b>{esc(os.path.basename(source))}</b>
  <input id="search" placeholder="op / core / wire, Enter to find" spellcheck="false">
  <select id="core"><option value="-1">all cores</option>{core_opts}</select>
  <select id="roles"><option value="">all categories</option>{role_opts}</select>
  <button id="fit">fit</button>
  <span id="stat"></span>
</div>
<canvas id="c"></canvas>
<div id="tip"></div>
<div id="legend">{legend}</div>
<div id="help">drag pan · wheel zoom · click = fan-in/out · Esc clear</div>
<script type="application/json" id="data">{js}</script>
<script>{VIEWER_JS}</script>
</body></html>
"""


# --------------------------------------------------------------------------
# Driver
# --------------------------------------------------------------------------
def run(cmd, env=None):
    return subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True, env=env)


def load_dump(args):
    """-> (text, label, cmdline, n_tus)."""
    if args.dump:
        text = open(args.dump, "r", errors="replace").read()
        return text, args.label or os.path.basename(args.dump), \
            f"replayed {os.path.basename(args.dump)}", 0

    cf = args.cfabric or os.path.join(ROOT, "cfabric")
    if not os.path.exists(cf):
        sys.exit(f"netlist_graph: {cf} not built (run make first)")
    sources = args.sources
    if len(sources) == 1:
        src = sources[0]
        if not os.path.isabs(src) and not os.path.exists(src):
            src = os.path.join(ROOT, src)
        cmd = [cf, "--netlist", "--emit-only", src]
        for inc in args.include:
            cmd += ["-I", inc]
        for d in args.define:
            cmd += ["-D", d]
        r = run(cmd)
        if r.returncode != 0:
            sys.stderr.write(r.stderr[-2000:])
            sys.exit(f"netlist_graph: cfabric exited {r.returncode}")
        label = args.label or os.path.basename(src)
        return r.stderr, label, \
            f"cfabric --netlist --emit-only {os.path.relpath(src, ROOT) if src.startswith(ROOT) else src}", 1

    # linked program: ask the linker to dump every TU as it compiles
    fd, dump = tempfile.mkstemp(prefix="cf_netlist_", suffix=".txt")
    os.close(fd)
    os.unlink(dump)
    try:
        cmd = [cf, "--link"]
        for inc in args.include:
            cmd += ["-I", inc]
        for d in args.define:
            cmd += ["-D", d]
        cmd += sources + ["--emit-only", "--stats"]
        env = dict(os.environ, CF_LINK_NETLIST=dump)
        r = run(cmd, env=env)
        if r.returncode != 0:
            sys.stderr.write(r.stderr[-3000:])
            sys.exit(f"netlist_graph: link failed ({r.returncode})")
        text = open(dump, "r", errors="replace").read()
    finally:
        if os.path.exists(dump):
            os.unlink(dump)
    ntus = text.count("=== TU:")
    label = args.label or "linked"
    return text, label, \
        f"cfabric --link {' '.join(os.path.basename(s) for s in sources[:4])}" \
        f"{' …' if len(sources) > 4 else ''} · {ntus} TUs", ntus


def write(path, text):
    if not os.path.isabs(path):
        path = os.path.join(ROOT, path)
    os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
    with open(path, "w") as f:
        f.write(text)
    return path


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("sources", nargs="*", help="one TU, or several with --link")
    ap.add_argument("-I", "--include", action="append", default=[])
    ap.add_argument("-D", "--define", action="append", default=[])
    ap.add_argument("--label", help="name for the figure/title")
    ap.add_argument("--poster")
    ap.add_argument("--viewer")
    ap.add_argument("--core", default="")
    ap.add_argument("--exclude", action="append", default=[],
                    help="drop IP cores by name (repeatable), e.g. __cf_init_globals")
    ap.add_argument("--core-svg")
    ap.add_argument("--width", type=int)
    ap.add_argument("--height", type=int)
    ap.add_argument("--no-poster", action="store_true")
    ap.add_argument("--no-viewer", action="store_true")
    ap.add_argument("--no-core-svg", action="store_true")
    ap.add_argument("--dump", help="replay a saved (possibly multi-TU) dump")
    ap.add_argument("--cfabric")
    args = ap.parse_args()
    if not args.sources and not args.dump:
        args.sources = ["examples/c/gameboy/gb_core.c"]

    text, label, cmd, ntus = load_dump(args)
    nodes, cores, order = parse(text, fallback_tu=label)
    if not nodes:
        sys.exit("netlist_graph: no nodes parsed (wrong dump?)")
    dropped = 0
    if args.exclude:
        ex = set(args.exclude)
        drop = {ci for ci, c in enumerate(cores) if c["name"] in ex and c["nodes"]}
        if drop:
            order = [n for n in order if nodes[n].core not in drop]
            for ci in drop:
                dropped += cores[ci]["nodes"]
                cores[ci]["nodes"] = 0
                cores[ci]["first"] = None
    model = build_model(nodes, cores, order)

    w, h = (args.width, args.height) if args.width and args.height \
        else canvas_size(len(nodes))
    boxes, pos, meta = geom(model, w, h)

    slug = re.sub(r"[^a-z0-9]+", "-", label.lower()).strip("-") or "netlist"
    poster_path = args.poster or f"docs/img/{slug}_graph.svg"
    viewer_path = args.viewer or f"docs/netlist/{slug}.html"
    core_path = args.core_svg or f"docs/img/{slug}_core.svg"

    if args.no_poster:
        print(f"{len(order):,} nodes, {len(model['data']):,} data edges, "
              f"{len(cores):,} cores")
    else:
        poster = render_poster(model, boxes, pos, meta, w, h, label, cmd, ntus)
        p = write(poster_path, poster)
        if dropped:
            print(f"  excluded {dropped:,} nodes by --exclude")
        print(f"wrote {os.path.relpath(p, ROOT)}: {len(order):,} nodes, "
              f"{len(model['data']):,} data edges, {len(model['ff']):,} ff edges, "
              f"{len(model['calls']):,} calls, {len(cores):,} cores "
              f"({os.path.getsize(p) // 1024} KB)")

    if not args.no_viewer:
        v = render_viewer(model, boxes, pos, w, h, label, ntus)
        vp = write(viewer_path, v)
        print(f"wrote {os.path.relpath(vp, ROOT)} "
              f"({os.path.getsize(vp) // 1024} KB, self-contained)")

    if not args.no_core_svg:
        ci = pick_core(model, args.core)
        target = core_path if os.path.isabs(core_path) else os.path.join(ROOT, core_path)
        os.makedirs(os.path.dirname(target) or ".", exist_ok=True)
        n, e, cols, W, H = render_core_svg(model, ci, target, label)
        print(f"wrote {core_path}: {cores[ci]['name']} — {n} nodes, {e} edges, "
              f"{cols} layers, {W}x{H}")


if __name__ == "__main__":
    main()
