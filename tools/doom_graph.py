#!/usr/bin/env python3
"""Draw doomgeneric's linked netlist: 82 TUs, ~168k live nodes.

This is the Doom adapter around tools/netlist_graph.py.  It does the four
things Doom needs that the generic tool should not know about:

  1. find the engine TUs (`SRC_DOOM` in Makefile.linuxvt, minus the platform
     backends and the two files that define main, same rule as doom_link.py);
  2. add the headless DG_* port and a main() driver, exactly as doom_link.py;
  3. work around two constructs CFabric's frontend does not accept, in a
     throwaway copy of the tree:
       - `struct color { uint32_t b:8; ... }` in i_video.h (bitfields are not
         in the C subset).  Rewritten to four uint8_t fields: identical 4-byte
         layout, so the netlist shape is unaffected;
       - `#include "stdlib.h"` in m_fixed.c (quoted system header).  Rewritten
         to `<stdlib.h>`.
     Neither change is applied to the user's tree; the copy is deleted;
  4. run the *real* link with CF_LINK_NETLIST set, so the graph is the same
     program `make doom-link` builds (82 TUs, 0 undefined symbols).

    DOOM_SRC=/path/to/doomgeneric python3 tools/doom_graph.py
    python3 tools/doom_graph.py --doom /path --core R_StoreWallRange

Outputs (defaults):
    docs/img/doom_graph.svg         all 167,846 nodes
    docs/img/doom_logic_graph.svg   the same without __cf_init_globals
    docs/netlist/doom.html          pan/zoom viewer over everything
    docs/img/doom_core.svg          one labelled core (default R_StoreWallRange)
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import doom_link as dl  # noqa: E402  (same-directory tool module)

ROOT = os.path.dirname(HERE)
TOOL = os.path.join(HERE, "netlist_graph.py")

BITFIELD = re.compile(r"uint32_t\s+(\w+)\s*:\s*8\s*;")
SYS_INCLUDE = re.compile(
    r'#include\s+"(stdlib|stdio|string|math|stdint|stddef|stdbool|ctype|time|'
    r'errno|limits|inttypes)\.h"')

PLATFORM_RE = re.compile(r"^(doomgeneric_\w+|i_(sdl|allegro|win|xlib)\w*)\.c$")


def base_dir(path):
    """The directory that holds the Doom sources (and Makefile.linuxvt)."""
    if os.path.exists(os.path.join(path, "Makefile.linuxvt")):
        return path
    inner = os.path.join(path, "doomgeneric")
    if os.path.exists(os.path.join(inner, "Makefile.linuxvt")):
        return inner
    return path


def discover(base):
    units = dl.find_units(base)
    if units:
        return units
    # No Makefile.linuxvt: same rule as doom_link, applied to every .c file.
    out = []
    for name in sorted(os.listdir(base)):
        if not name.endswith(".c") or PLATFORM_RE.match(name):
            continue
        text = open(os.path.join(base, name), errors="ignore").read()
        if re.search(r"^\s*int\s+main\s*\(", text, re.M):
            continue
        out.append(os.path.join(base, name))
    return out


def shim(src):
    """Copy the tree and apply the two layout-preserving source fixes."""
    tmp = tempfile.mkdtemp(prefix="cf_doom_shim_")
    dst = os.path.join(tmp, "doom")
    shutil.copytree(src, dst)
    fixes = []

    iv = os.path.join(dst, "i_video.h")
    if os.path.exists(iv):
        text = open(iv, errors="ignore").read()
        new = BITFIELD.sub(r"uint8_t \1;", text)
        if new != text:
            open(iv, "w").write(new)
            fixes.append(f"{len(BITFIELD.findall(text))} bitfield declarations "
                         "in i_video.h")

    quoted = 0
    for dirpath, _dirs, files in os.walk(dst):
        for name in files:
            if not name.endswith((".c", ".h")):
                continue
            path = os.path.join(dirpath, name)
            text = open(path, errors="ignore").read()
            new = SYS_INCLUDE.sub(lambda m: "#include <%s.h>" % m.group(1), text)
            if new != text:
                open(path, "w").write(new)
                quoted += 1
    if quoted:
        fixes.append(f"{quoted} quoted system include(s)")
    return tmp, dst, fixes


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--doom", default=os.environ.get("DOOM_SRC"))
    ap.add_argument("--core", default="R_StoreWallRange",
                    help="core for the detail figure")
    ap.add_argument("--poster", default="docs/img/doom_graph.svg")
    ap.add_argument("--logic-poster", default="docs/img/doom_logic_graph.svg")
    ap.add_argument("--viewer", default="docs/netlist/doom.html")
    ap.add_argument("--core-svg", default="docs/img/doom_core.svg")
    ap.add_argument("--cfabric")
    args = ap.parse_args()

    if not args.doom:
        print("doom_graph: set DOOM_SRC (or --doom)", file=sys.stderr)
        return 2
    if not os.path.isdir(args.doom):
        print("doom_graph: no such directory: %s" % args.doom, file=sys.stderr)
        return 2
    base = base_dir(args.doom)
    units = discover(base)
    if not units:
        print("doom_graph: no translation units found", file=sys.stderr)
        return 2

    tmp, shadow, fixes = shim(base)
    try:
        if fixes:
            print("doom_graph: shimmed a throwaway copy (%s); your tree is untouched"
                  % ", ".join(fixes))

        port = os.path.join(shadow, "cf_port.c")
        driver = os.path.join(shadow, "cf_main.c")
        open(port, "w").write(dl.PORT)
        open(driver, "w").write(dl.MAIN)

        rel_units = [os.path.relpath(u, base) for u in units]
        sources = [os.path.join(shadow, r) for r in rel_units] + [port, driver]

        common = [sys.executable, TOOL] + sources
        if args.cfabric:
            common += ["--cfabric", args.cfabric]
        common += ["-I", shadow, "-D", "NORMALUNIX", "-D", "LINUX",
                   "--label", "doom", "--core", args.core]

        r = subprocess.run(common + ["--poster", args.poster,
                                     "--viewer", args.viewer,
                                     "--core-svg", args.core_svg],
                           cwd=ROOT)
        if r.returncode != 0:
            return r.returncode
        print("doom_graph: %d TUs" % len(sources))

        # The engine logic without the two giant static-table initialisers.
        r = subprocess.run(common + ["--exclude", "__cf_init_globals",
                                     "--poster", args.logic_poster,
                                     "--no-viewer", "--no-core-svg"],
                           cwd=ROOT)
        return r.returncode
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
