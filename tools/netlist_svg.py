#!/usr/bin/env python3
"""Render the FPGA netlist of a C translation unit as a self-contained SVG.

The picture answers three questions about the *generated* code, in order:

  A. Which netlist node kinds exist, and how much of the netlist is each one?
     One equal-area square per kind, shade = log10(live nodes), category tag
     in the corner and in the left stripe.
  B. What do those kinds become in the emitted Verilog-2001 RTL?
     LUT/carry fabric, literals, the per-module FSM, the single memory port,
     the flip-flops, the IP-core call handshake, and the DSP slices.
  C. Which IP cores (C functions) carry the most nodes?
     The top N, so the "parts" are attributable to functions, not just ops.

Data comes from `cfabric --netlist --emit-only`, which prints one line per
live node to stderr. Nothing here is hand-maintained: re-run the compiler and
the figure follows.

Usage
-----
    ./tools/netlist_svg.py examples/c/gameboy/gb_core.c -o docs/img/gb_netlist.svg
    ./tools/netlist_svg.py --dump /tmp/net.txt -o out.svg   # reuse a saved dump

The output is deterministic (sorted categories, stable layout), so a diff in
CI means the netlist actually changed.
"""
import argparse
import json
import os
import re
import subprocess
import sys
from collections import Counter

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# --------------------------------------------------------------------------
# Classification tables.  Two independent axes:
#   category -> what the node is in the IR (drives the mosaic stripe + tag)
#   role     -> what it becomes in the RTL (drives panel B)
# --------------------------------------------------------------------------
CATEGORIES = [
    # tag, label, colour (Okabe-Ito, colour-blind safe), members
    ("A", "address / const", "#0072B2",
     {"GLOB_ADDR", "STACK_ADDR", "STR_ADDR", "CONST", "COPY", "VA_BASE"}),
    ("L", "integer LUT", "#009E73",
     {"ADD", "SUB", "MUL", "SDIV", "SMOD", "UDIV", "UMOD", "AND", "OR", "XOR",
      "SHL", "ASR", "LSR", "NEG", "BITNOT", "LNOT", "ABS", "POPCNT", "CTZ",
      "CMP"}),
    ("X", "sign / zero extend", "#E69F00",
     {"SXTB", "SXTH", "SXTW", "UXTB", "UXTH", "UXTW"}),
    ("M", "mux / immediate / DSP", "#CC79A7",
     {"MUX", "MUX_CMP_IMM", "MUX_TST1", "SMULH", "DSP_MADD", "DSP_MSUB",
      "DSP_ADD_SHL", "DSP_ADD_ASR", "DSP_FMADD", "DSP_FMSUB", "SHL_IMM",
      "ASR_IMM", "LSR_IMM", "AND_IMM", "ADD_IMM", "SUB_IMM", "CMP_IMM"}),
    ("F", "flip-flop", "#D55E00", {"FFLOP_RD", "FFLOP_WR"}),
    ("R", "memory port", "#56B4E9", {"MEM_LD", "MEM_ST", "VLOAD", "VSTORE"}),
    ("C", "control flow / call", "#6A3D9A",
     {"LABEL", "JMP", "BRZ", "BRNZ", "BR_CMP", "BR_CMP_IMM", "BR_FCMP", "RET",
      "ARG", "CORE_CALL", "CORE_TAIL", "EXTERN_CALL", "CALL_IND", "CORE_ADDR"}),
    ("P", "floating point", "#999999",
     {"FADD", "FSUB", "FMUL", "FDIV", "FNEG", "FABS", "FSQRT", "FFLOOR",
      "FMIN", "FMAX", "FCMP", "ITOF", "UTOF", "FTOI", "FTOU", "F32_TO_F64",
      "F64_TO_F32"}),
    ("S", "128-bit SIMD", "#777777",
     {"VSPLAT", "VADD", "VSUB", "VMUL", "VFMA", "VBIT", "VCMPEQZ", "VHSUM"}),
    ("B", "bare-metal MMIO", "#555555",
     {"PEEK8", "PEEK32", "PEEK64", "POKE8", "POKE32", "POKE64", "INB", "OUTB",
      "OUTW", "TIMER_TICKS", "TIMER_FREQ", "WFI", "POWEROFF"}),
    ("N", "misc", "#444444", {"NOP"}),
]

ROLES = [
    # label, colour, member test (applied in order; first match wins)
    ("DSP slice", "#E69F00",
     {"MUL", "SMULH", "DSP_MADD", "DSP_MSUB", "DSP_ADD_SHL", "DSP_ADD_ASR",
      "DSP_FMADD", "DSP_FMSUB"}),
    ("memory port", "#56B4E9", {"MEM_LD", "MEM_ST", "VLOAD", "VSTORE"}),
    ("flip-flop", "#D55E00", {"FFLOP_RD", "FFLOP_WR"}),
    ("FSM / branch", "#6A3D9A",
     {"LABEL", "JMP", "BRZ", "BRNZ", "BR_CMP", "BR_CMP_IMM", "BR_FCMP", "RET"}),
    ("IP-core call", "#009E73",
     {"ARG", "CORE_CALL", "CORE_TAIL", "EXTERN_CALL", "CALL_IND", "CORE_ADDR"}),
    ("literals", "#7f8c8d", {"CONST", "COPY"}),
    ("LUT / carry", "#0072B2", set()),          # default bucket
]

SHADES = ["#081820", "#346856", "#88C070", "#E0F8D0"]
INK = {SHADES[0]: "#E0F8D0", SHADES[1]: "#E0F8D0",
       SHADES[2]: "#081820", SHADES[3]: "#081820"}
PAPER = "#F6FAF0"
INK_DARK = "#12261c"
INK_MUTED = "#4e6357"
MONO = 'ui-monospace, SFMono-Regular, Menlo, Consolas, monospace'


def esc(s):
    return (str(s).replace("&", "&amp;").replace("<", "&lt;")
            .replace(">", "&gt;").replace('"', "&quot;"))


def category_of(op):
    for tag, _label, colour, members in CATEGORIES:
        if op in members:
            return tag, _label, colour
    return "N", "misc", "#444444"


def role_of(op):
    for label, _colour, members in ROLES:
        if op in members:
            return label
    return "LUT / carry"


def parse_dump(text):
    """Return (kinds Counter, [(core, nodes)], total live nodes)."""
    kinds = Counter()
    cores = []
    cur = None
    for line in text.splitlines():
        m = re.match(r"^=== IP Core: (\S+)", line)
        if m:
            cur = [m.group(1), 0]
            cores.append(cur)
            continue
        m = re.match(r"^\s+w\d+\s+(\S+)\s+in=\(", line)
        if m:
            kinds[m.group(1)] += 1
            if cur is not None:
                cur[1] += 1
    return kinds, cores, sum(kinds.values())


def shade_of(value, vmin, vmax):
    """Log-scale value across the *observed* range, not 0..max.

    The counts span 1..1364; normalising from 0 would leave the darkest shade
    unused and squash everything under ~70 into one step.
    """
    import math
    lo = math.log10(max(1, vmin))
    hi = math.log10(max(2, vmax))
    t = (math.log10(max(1, value)) - lo) / (hi - lo) if hi > lo else 1.0
    return SHADES[min(len(SHADES) - 1, int(t * len(SHADES)))]


def heat_colour(h):
    """Map static loop-depth heat (1, 10, 100, 1000, ...) to a thermal colour."""
    if h >= 10000: return "#EF4444"  # critical hot (red)
    if h >= 1000:  return "#F97316"  # very hot (orange)
    if h >= 100:   return "#F59E0B"  # hot (amber)
    if h >= 10:    return "#10B981"  # warm (emerald)
    return "#3B82F6"                 # cold (blue)


def parse_dump_heat(text):
    """Return (kind_max_heat dict, core_max_heat dict, has_heat bool)."""
    kind_heat = {}
    core_heat = {}
    cur_name = None
    has_heat = False
    for line in text.splitlines():
        m = re.match(r"^=== IP Core: (\S+)", line)
        if m:
            cur_name = m.group(1)
            core_heat.setdefault(cur_name, 1)
            continue
        m = re.match(r"^\s+w\d+\s+(\S+)\s+in=\(.*\bheat=(\d+)", line)
        if m:
            has_heat = True
            op, h = m.group(1), int(m.group(2))
            if h > kind_heat.get(op, 0):
                kind_heat[op] = h
            if cur_name is not None and h > core_heat.get(cur_name, 0):
                core_heat[cur_name] = h
    return kind_heat, core_heat, has_heat


def render(kinds, cores, source, cmdline, top, kind_heat=None, core_heat=None):
    total = sum(kinds.values())
    vmax = max(kinds.values()) if kinds else 1
    vmin = min(kinds.values()) if kinds else 1

    # Mosaic order: category order, then descending count inside a category.
    ordered = sorted(kinds.items(),
                     key=lambda kv: ([c[0] for c in CATEGORIES].index(category_of(kv[0])[0]),
                                     -kv[1], kv[0]))

    # Roles, biggest first.
    roles = {}
    for op, n in kinds.items():
        r = role_of(op)
        entry = roles.setdefault(r, [0, []])
        entry[0] += n
        entry[1].append(op)
    role_rows = []
    for label, colour, _ in ROLES:
        if label in roles and roles[label][0]:
            role_rows.append((label, colour, roles[label][0],
                              sorted(roles[label][1], key=lambda o: -kinds[o])))
    role_rows.sort(key=lambda r: -r[2])

    present_cats = []
    seen = set()
    for op, _ in ordered:
        tag = category_of(op)[0]
        if tag not in seen:
            seen.add(tag)
            present_cats.append(category_of(op))

    # ---- geometry -------------------------------------------------------
    W = 900
    MX = 86
    cols, cell = 7, 104
    rows = (len(ordered) + cols - 1) // cols
    grid_w = cols * cell
    grid_h = max(1, rows) * cell
    grid_x = (W - grid_w) // 2

    y_title = 52
    y_sub = 78
    y_meta = 100
    y_legend = 138

    # Flow the legend so it never runs off the canvas.
    legend_items = []
    lx, ly = MX, y_legend
    for tag, label, colour in present_cats:
        text = f"{tag} · {label}"
        w = 15 + 6.1 * len(text) + 24
        if lx + w > W - MX:
            lx, ly = MX, ly + 19
        legend_items.append((lx, ly, tag, label, colour))
        lx += w
    has_heat = bool(kind_heat or core_heat)
    y_heat_legend = ly + 22 if has_heat else ly
    y_agrid = y_heat_legend + 46
    y_aend = y_agrid + grid_h

    y_bhead = y_aend + 62
    b_row = 42
    y_bend = y_bhead + 26 + len(role_rows) * b_row

    shown = sorted(cores, key=lambda c: -c[1])[:top]
    c_row = 24
    y_chead = y_bend + 56
    y_cend = y_chead + 26 + len(shown) * c_row

    H = y_cend + 92

    out = []
    A = out.append
    title_base = os.path.basename(source) or "netlist"
    A(f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {W} {H}" '
      f'width="{W}" height="{H}" role="img" aria-labelledby="ttl dsc">')
    A(f'<title id="ttl">{esc(title_base)}: {len(kinds)} live FPGA node kinds '
      f'in {len(cores)} IP cores</title>')
    A(f'<desc id="dsc">Equal-area mosaic of the {total} live netlist nodes of '
      f'{esc(source)}, grouped by node kind, followed by the RTL role totals '
      f'and the largest IP cores.</desc>')
    A(f'<rect width="{W}" height="{H}" fill="{PAPER}"/>')
    A('<defs><style>')
    A(f'  text{{font-family:{MONO};fill:{INK_DARK}}}')
    A('  .t{font-size:22px;font-weight:700}')
    A('  .s{font-size:13px}')
    A('  .h{font-size:14px;font-weight:700;letter-spacing:.06em;'
      'text-transform:uppercase}')
    A('  .cell{font-size:11px;text-anchor:middle}')
    A('  .celln{font-size:11px;font-weight:700;text-anchor:middle}')
    A('  .cellv{font-size:10px;text-anchor:middle;opacity:.85}')
    A('  .tag{font-size:9px;font-weight:700;text-anchor:middle}')
    A('  .lab{font-size:11px}')
    A('  .num{font-size:11px;text-anchor:end}')
    A('  .meta{font-size:11px;fill:' + INK_MUTED + '}')
    A('  rect{shape-rendering:crispEdges}')
    A('  .bar{stroke:none}')
    A('  .on-dark{fill:#E0F8D0}')
    A('  .on-light{fill:#081820}')
    A('</style></defs>')

    # ---- header ---------------------------------------------------------
    A(f'<text class="t" x="{MX}" y="{y_title}">{esc(title_base)} — FPGA netlist</text>')
    A(f'<text class="s" x="{MX}" y="{y_sub}">'
      f'{esc(source)} · {len(cores)} IP cores · {total:,} live nodes · '
      f'{len(kinds)} node kinds</text>')
    A(f'<text class="meta" x="{MX}" y="{y_meta}">{esc(cmdline)}</text>')

    # ---- legend ---------------------------------------------------------
    for lx, ly, tag, label, colour in legend_items:
        A(f'<rect x="{lx}" y="{ly - 9}" width="10" height="10" fill="{colour}"/>')
        A(f'<text class="meta" x="{lx + 15}" y="{ly}">{esc(tag)} · {esc(label)}</text>')
    if has_heat:
        hlx = MX
        A(f'<text class="meta" x="{hlx}" y="{y_heat_legend}">heat:</text>')
        hlx += 42
        for hlab, hcol in (("1 (cold)", "#3B82F6"), ("10", "#10B981"),
                           ("100", "#F59E0B"), ("1k", "#F97316"),
                           ("10k+ (hot)", "#EF4444")):
            A(f'<rect x="{hlx}" y="{y_heat_legend - 9}" width="10" height="10" fill="{hcol}"/>')
            A(f'<text class="meta" x="{hlx + 15}" y="{y_heat_legend}">{esc(hlab)}</text>')
            hlx += 15 + 6.5 * len(hlab) + 22

    # ---- panel A --------------------------------------------------------
    A(f'<text class="h" x="{MX}" y="{y_agrid - 18}">A · node kinds '
      f'(area = one kind, shade = log count)</text>')
    for i, (op, n) in enumerate(ordered):
        r, c = divmod(i, cols)
        x = grid_x + c * cell
        y = y_agrid + r * cell
        tag, label, colour = category_of(op)
        bar_col = heat_colour(kind_heat.get(op, 1)) if kind_heat else colour
        heat_tip = f" · max heat={kind_heat.get(op, 1)}" if kind_heat else ""
        fill = shade_of(n, vmin, vmax)
        ink = "on-dark" if INK[fill] == SHADES[3] else "on-light"
        A(f'<g data-kind="{esc(op)}" data-n="{n}" data-role="{esc(role_of(op))}">'
          f'<title>{esc(op)} — {n:,} live nodes · {esc(label)} · '
          f'RTL: {esc(role_of(op))}{heat_tip}</title>')
        A(f'<rect x="{x}" y="{y}" width="{cell}" height="{cell}" fill="{fill}" '
          f'stroke="{PAPER}" stroke-width="2"/>')
        A(f'<rect x="{x}" y="{y}" width="5" height="{cell}" fill="{bar_col}"/>')
        A(f'<text class="celln {ink}" x="{x + cell // 2 + 2}" y="{y + 46}">'
          f'{esc(op)}</text>')
        A(f'<text class="cellv {ink}" x="{x + cell // 2 + 2}" y="{y + 66}">'
          f'{n}</text>')
        A(f'<text class="tag {ink}" x="{x + cell - 14}" y="{y + 18}">'
          f'{esc(tag)}</text>')
        A('</g>')

    # ---- panel B --------------------------------------------------------
    A(f'<text class="h" x="{MX}" y="{y_bhead}">B · what the kinds become in RTL</text>')
    absent = []
    if not any(category_of(op)[0] == "P" for op in kinds):
        absent.append("no floating point")
    if not any(category_of(op)[0] == "S" for op in kinds):
        absent.append("no SIMD")
    if not ({"SDIV", "UDIV", "SMOD", "UMOD"} & set(kinds)):
        absent.append("no divider")
    if absent:
        A(f'<text class="meta" x="{W - MX}" y="{y_bhead}" text-anchor="end">'
          f'{" · ".join(absent)}</text>')
    bmax = max(r[2] for r in role_rows) if role_rows else 1
    bar_x = MX + 152
    bar_w = W - bar_x - MX - 64
    for i, (label, colour, n, ops) in enumerate(role_rows):
        y = y_bhead + 26 + i * b_row
        w = max(3, round(bar_w * n / bmax))
        tip = f"{label}: {n:,} nodes — " + ", ".join(ops[:14])
        if len(ops) > 14:
            tip += f", +{len(ops) - 14} more"
        A(f'<g><title>{esc(tip)}</title>')
        A(f'<text class="lab" x="{bar_x - 10}" y="{y + 14}" text-anchor="end">'
          f'{esc(label)}</text>')
        A(f'<rect class="bar" x="{bar_x}" y="{y}" width="{w}" height="19" '
          f'fill="{colour}"/>')
        A(f'<text class="num" x="{W - MX}" y="{y + 14}">{n:,}</text>')
        A('</g>')

    # ---- panel C --------------------------------------------------------
    A(f'<text class="h" x="{MX}" y="{y_chead}">C · biggest IP cores '
      f'({len(cores)} total, top {len(shown)})</text>')
    cmax = max((n for _, n in shown), default=1)
    cbar_x = MX + 190
    cbar_w = W - cbar_x - MX - 64
    for i, (name, n) in enumerate(shown):
        y = y_chead + 26 + i * c_row
        w = max(2, round(cbar_w * n / cmax))
        fs = 11 if len(name) <= 24 else 9
        cbar_fill = heat_colour(core_heat.get(name, 1)) if core_heat else "#88C070"
        ch_tip = f" · max heat={core_heat.get(name, 1)}" if core_heat else ""
        A(f'<g><title>{esc(name)} — {n:,} live nodes{ch_tip}</title>')
        A(f'<text class="lab" x="{cbar_x - 10}" y="{y + 10}" text-anchor="end" '
          f'font-size="{fs}px">{esc(name)}</text>')
        A(f'<rect class="bar" x="{cbar_x}" y="{y + 1}" width="{w}" height="11" '
          f'fill="{cbar_fill}"/>')
        A(f'<text class="num" x="{W - MX}" y="{y + 11}">{n:,}</text>')
        A('</g>')

    # ---- footer + machine-readable payload ------------------------------
    A(f'<text class="meta" x="{MX}" y="{H - 50}">'
      'Shades are log10 scaled; counts are post-DCE live nodes.</text>')
    A(f'<text class="meta" x="{MX}" y="{H - 32}">'
      'Roles follow src/verilog.c: one FSM, one memory port and one start/done '
      'handshake per module.</text>')
    A(f'<text class="meta" x="{MX}" y="{H - 14}">'
      'Generated — do not edit. Re-run make fpga-mosaic.</text>')
    payload = {
        "source": source,
        "live_nodes": total,
        "ip_cores": len(cores),
        "kinds": dict(sorted(kinds.items(), key=lambda kv: (-kv[1], kv[0]))),
        "roles": {r[0]: r[2] for r in role_rows},
        "biggest_cores": [[n, c] for n, c in sorted(cores, key=lambda c: -c[1])],
    }
    A(f'<metadata id="data">{esc(json.dumps(payload, sort_keys=True))}</metadata>')
    A('</svg>')

    stats = (total, len(cores), len(kinds), role_rows, shown)
    return "\n".join(out) + "\n", stats


def load_dump(args):
    if args.dump:
        with open(args.dump, "r", errors="replace") as f:
            return f.read()
    cf = args.cfabric or os.path.join(ROOT, "cfabric")
    if not os.path.exists(cf):
        sys.exit(f"netlist_svg: {cf} not built (run make first)")
    src = args.source
    if not os.path.isabs(src) and not os.path.exists(src):
        src = os.path.join(ROOT, src)
    r = subprocess.run([cf, "--netlist", "--emit-only", src],
                       cwd=ROOT, capture_output=True, text=True)
    if r.returncode != 0:
        sys.stderr.write(r.stderr[-2000:])
        sys.exit(f"netlist_svg: cfabric exited {r.returncode}")
    # the dump goes to stderr; --stats-style chatter may share it
    return r.stderr


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("source", nargs="?", default="examples/c/gameboy/gb_core.c")
    ap.add_argument("-o", "--out", default="docs/img/gb_netlist.svg")
    ap.add_argument("--dump", help="reuse a saved `--netlist` dump")
    ap.add_argument("--cfabric", help="path to the compiler binary")
    ap.add_argument("--top", type=int, default=12, help="cores in panel C")
    args = ap.parse_args()

    text = load_dump(args)
    kinds, cores, _ = parse_dump(text)
    kind_heat, core_heat, has_heat = parse_dump_heat(text)
    if not kinds:
        sys.exit("netlist_svg: no node lines in the dump (wrong --netlist output?)")

    rel = args.source
    if os.path.isabs(rel):
        try:
            rel = os.path.relpath(rel, ROOT)
        except ValueError:
            pass
    cmdline = f"cfabric --netlist --emit-only {rel}"
    svg, (total, ncores, nkinds, role_rows, shown) = render(
        kinds, cores, rel, cmdline, args.top,
        kind_heat if has_heat else None,
        core_heat if has_heat else None)

    out = args.out
    if not os.path.isabs(out):
        out = os.path.join(ROOT, out)
    os.makedirs(os.path.dirname(out) or ".", exist_ok=True)
    with open(out, "w") as f:
        f.write(svg)

    print(f"wrote {os.path.relpath(out, ROOT)}: {ncores} cores, "
          f"{total:,} live nodes, {nkinds} kinds")
    for label, _c, n, _ops in role_rows:
        print(f"  {label:<16} {n:>6,}")


if __name__ == "__main__":
    main()
