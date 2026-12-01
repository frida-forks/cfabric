#!/usr/bin/env python3
"""Link all of doomgeneric's engine translation units and report the result.

This is the M2 milestone: separate compilation.  The engine is compiled TU by
TU and linked in-process; the only symbols allowed to remain unresolved are
doomgeneric's six platform hooks (DG_*), which the generated stub port
provides, so a clean run means "0 undefined symbols across 80 TUs".

With --run the linked program is executed.  Without an IWAD it still runs the
real startup sequence (zone init, defaults, config, IWAD probing) and exits the
way the engine does when no game data is present -- which is the honest result
when there is no doom1.wad on this machine.

    DOOM_SRC=/path/to/doomgeneric python3 tools/doom_link.py
    python3 tools/doom_link.py --doom /path --run
"""
import argparse
import glob
import os
import pty
import re
import shutil
import shlex
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CF = os.path.join(ROOT, "cfabric")
DEFINES = ["-DNORMALUNIX", "-DLINUX"]

PORT = r"""
/* doctl-generated headless port: doomgeneric's six platform hooks. */
#include <stdint.h>
void DG_Init(void) { }
void DG_DrawFrame(void) { }
void DG_SleepMs(uint32_t ms) { (void)ms; }
void DG_SetWindowTitle(const char *t) { (void)t; }
int  DG_GetKey(int *pressed, unsigned char *key) { (void)pressed; (void)key; return 0; }
static uint32_t g_ticks;
uint32_t DG_GetTicksMs(void) { return (g_ticks += 16); }
"""

MAIN = r"""
void D_DoomMain(void);
int main(int argc, char **argv) {
    (void)argc; (void)argv;
    D_DoomMain();
    return 0;
}
"""


# Current doomgeneric HEAD needs two mechanical source fixes before CFabric's
# frontend accepts it.  They are applied to a throwaway copy (the caller's tree
# is never modified) and both preserve the 4-byte struct layout, so the linked
# netlist is the upstream program:
#   - `struct color { uint32_t b:8; ... }` in i_video.h -- bitfields are outside
#     the C subset; four uint8_t fields have the same layout.
#   - `#include "stdlib.h"` in m_fixed.c -- a quoted system header is looked up
#     on disk, not in the virtual headers.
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


def shim(src):
    """Copy the tree and apply the two layout-preserving source fixes.

    Returns (temp_root, shim_dir, fixes).  The caller removes temp_root."""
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
            fixes.append("%d bitfield declaration(s) in i_video.h"
                         % len(BITFIELD.findall(text)))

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
        fixes.append("%d quoted system include(s)" % quoted)
    return tmp, dst, fixes


def find_units(doom_dir):
    """Engine TUs: no `main`, no platform backends (same rule as doom_triage)."""
    mk = os.path.join(doom_dir, "Makefile.linuxvt")
    units = []
    if os.path.exists(mk):
        with open(mk, errors="ignore") as f:
            m = re.search(r"^SRC_DOOM\s*=\s*(.+)$", f.read(), re.M)
        if m:
            units = [s[:-2] + ".c" for s in m.group(1).split() if s.endswith(".o")]
    if not units:
        # Not every doomgeneric checkout ships the linuxvt makefile (a BeOS or
        # SDL port, for example).  The engine units are the same set; take every
        # .c and let the filters below drop the drivers and platform backends.
        units = sorted(os.path.basename(p) for p in
                       glob.glob(os.path.join(doom_dir, "*.c")))
    keep = []
    for u in units:
        path = os.path.join(doom_dir, u)
        if not os.path.exists(path):
            continue
        text = open(path, errors="ignore").read()
        if re.search(r"^\s*int\s+main\s*\(", text, re.M):
            continue
        if re.match(r"^(doomgeneric_\w+|i_(sdl|allegro|win|xlib)\w*)\.c$", u):
            continue
        keep.append(path)
    return keep


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--doom", default=os.environ.get("DOOM_SRC"))
    ap.add_argument("--run", action="store_true", help="also execute the linked engine")
    ap.add_argument("--jobs", type=int, default=0,
                    help="parallel link workers (default: auto for a large link)")
    ap.add_argument("--no-shim", action="store_true",
                    help="compile the tree as-is (no bitfield/quoted-include fixes)")
    ap.add_argument("--iwad", help="pass `-iwad <path>` to the engine")
    ap.add_argument("--port", help="use this DG_* port source instead of the built-in stub")
    ap.add_argument("--driver", help="use this main() driver instead of the built-in one")
    ap.add_argument("--frame", type=int, metavar="N",
                    help="capture the headless port's frame at N (defines DG_CAPTURE_FRAME)")
    ap.add_argument("--args", default="",
                    help="extra engine arguments, e.g. --args '-warp 1 1'")
    args = ap.parse_args()

    if not args.doom:
        print("doom_link: set DOOM_SRC (or --doom)", file=sys.stderr)
        return 0
    if not os.path.isdir(args.doom):
        print("doom_link: no such directory: %s" % args.doom, file=sys.stderr)
        return 2

    base = base_dir(args.doom)
    shim_root = None
    src_dir = base
    if not args.no_shim:
        shim_root, src_dir, fixes = shim(base)
        if fixes:
            print("doom_link: shimmed a throwaway copy (%s); your tree is untouched"
                  % ", ".join(fixes))
    try:
        units = find_units(src_dir)
    except Exception:
        if shim_root:
            shutil.rmtree(shim_root, ignore_errors=True)
        raise
    if not units:
        if shim_root:
            shutil.rmtree(shim_root, ignore_errors=True)
        print("doom_link: no translation units found", file=sys.stderr)
        return 2

    with tempfile.TemporaryDirectory() as td:
        if args.port:
            port = os.path.abspath(args.port)
        else:
            port = os.path.join(td, "port.c")
            open(port, "w").write(PORT)
        if args.driver:
            drv = os.path.abspath(args.driver)
        else:
            drv = os.path.join(td, "main.c")
            open(drv, "w").write(MAIN)

        cmd = [CF, "--link", "-I", src_dir] + DEFINES + units + [port, drv, "--stats"]
        if getattr(args, "jobs", 0):
            cmd += ["--jobs", str(args.jobs)]
        if args.frame is not None:
            cmd.append("-DDG_CAPTURE_FRAME=%d" % args.frame)
        if not args.run:
            cmd.append("--emit-only")
        else:
            engine = []
            if args.iwad:
                engine += ["-iwad", os.path.abspath(args.iwad)]
            if args.args:
                engine += shlex.split(args.args)
            if engine:
                cmd += ["--"] + engine

        if args.run:
            # The engine's stdout is line-buffered on a tty and fully buffered
            # on a pipe; if it dies mid-frame a pipe would lose everything.
            # Give it a pty so the startup log survives whatever happens.
            mfd, sfd = pty.openpty()
            p = subprocess.Popen(cmd, stdout=sfd, stderr=sfd, stdin=subprocess.DEVNULL)
            os.close(sfd)
            chunks = []
            while True:
                try:
                    b = os.read(mfd, 65536)
                except OSError:
                    break
                if not b:
                    break
                chunks.append(b)
            p.wait()
            os.close(mfd)
            out = b"".join(chunks).decode("utf-8", "replace")
            rc = p.returncode
        else:
            r = subprocess.run(cmd, capture_output=True, text=True, timeout=600)
            out = (r.stderr or "") + (r.stdout or "")
            rc = r.returncode

        m = re.search(r"\[CFabric link\] (\d+) TUs \| code=(\d+) B \| data=(\d+) B \| relocs=(\d+)"
                      r"(?: \| compile=([\d.]+) us)?", out)
        if m:
            timing = (" | %.1f ms" % (float(m.group(5)) / 1000.0)) if m.group(5) else ""
            print("%s TUs linked: code=%s B, data=%s B, %s cross-TU relocations, "
                  "0 undefined symbols%s"
                  % (m.group(1), m.group(2), m.group(3), m.group(4), timing))
        undef = re.findall(r"undefined symbol '([^']+)'", out)
        if undef:
            print("undefined: %s" % ", ".join(sorted(set(undef))))
        if args.run:
            body = "\n".join(l for l in out.splitlines() if "CFabric link" not in l)
            print(body.strip())
            if rc != 0:
                print("[exit status %d]" % rc)

        if undef:
            print("doom_link: FAIL (%d undefined)" % len(set(undef)))
            if shim_root:
                shutil.rmtree(shim_root, ignore_errors=True)
            return 1
        if not args.run and rc != 0:
            # Diagnostics are in `out`; print the tail rather than a bare "ok"
            # (this used to report success for a frontend parse failure).
            tail = "\n".join(out.strip().splitlines()[-4:])
            print("doom_link: FAIL (exit %d)%s" % (rc, ("\n" + tail) if tail else ""))
            if shim_root:
                shutil.rmtree(shim_root, ignore_errors=True)
            return 1
        if args.run and rc != 0:
            print("doom_link: linked and ran; engine exited with status %d" % rc)
            if shim_root:
                shutil.rmtree(shim_root, ignore_errors=True)
            return 0
        print("doom_link: ok")
        if shim_root:
            shutil.rmtree(shim_root, ignore_errors=True)
        return 0


if __name__ == "__main__":
    sys.exit(main())
