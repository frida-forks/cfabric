#!/usr/bin/env python3
"""Preprocessor line accounting: a header must emit the same number of lines when
it is skipped because its include guard is already set as when it is read.

Diagnostics report line numbers into the preprocessed text (`CF_DUMP_PP`), which
is just the concatenation of every file's emitted lines plus one newline per
source line.  So the two passes have to agree: if dead code accounted for lines
differently, the same error would be reported one line off depending on whether
the header had been included before.

The dead-region fast path therefore has to reproduce three things the live path
does, and each one is in the fixture below:

  * a block comment (it can open on one line and close on another),
  * a backslash-newline splice (two physical lines, one emitted line),
  * a declaration that leaves a parenthesis open (joined the same way).
"""
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CF = os.path.join(ROOT, "cfabric")

HEADER = """\
#ifndef PP_LINES_H
#define PP_LINES_H

/* A block comment that
   spans two lines. */

int declared_across(
        int two,
        int lines);

#define SPLICED(first) first + \\
    1

static int pp_lines_value(void) { return declared_value + SPLICED(0); }

#endif
"""

PROBE_ONE = '#include "pp_lines.h"\n'
PROBE_TWO = '#include "pp_lines.h"\n#include "pp_lines.h"\n'

# `declared_value` is never declared: the point of the header is its line
# accounting, not its validity, and the error it raises is what makes the
# compiler's line numbering observable at all.


def newlines(text):
    return text.count("\n")


def dump(cwd, source, name):
    path = os.path.join(cwd, name)
    open(path, "w").write(source)
    env = dict(os.environ, CF_DUMP_PP="1")
    subprocess.run([CF, "--emit-only", path], cwd=cwd, capture_output=True, env=env)
    with open("/tmp/pp.txt") as f:
        return f.read()


def main():
    print("\n=== Preprocessor line accounting ===")
    with tempfile.TemporaryDirectory() as td:
        open(os.path.join(td, "pp_lines.h"), "w").write(HEADER)

        # First include: the guard is unset, so the header is read normally.
        live = dump(td, PROBE_ONE, "probe_one.c")
        # Second include: the guard is set, so the body is dead and the fast path
        # takes over.  Subtracting the first probe leaves only the dead pass.
        both = dump(td, PROBE_TWO, "probe_two.c")

        live_lines = newlines(live)
        # probe_one is the `#include` line plus the header's own emitted lines.
        live_body = live_lines - 1
        # probe_two adds one `#include` line and then the dead pass.
        dead_body = newlines(both) - live_lines - 1
        if live_body != dead_body:
            print("  [FAIL] dead pass emitted %d lines, live pass %d"
                  % (dead_body, live_body))
            return 1
        print("  [PASS] a guarded (dead) include accounts for the same %d lines"
              % live_body)

        # And the header must not be empty in the live pass, or the check above
        # would pass for the wrong reason.
        if "declared_across" not in live or "SPLICED" in live:
            print("  [FAIL] the live pass did not expand the header as expected")
            return 1
        print("  [PASS] the live pass expanded the header")
    return 0


if __name__ == "__main__":
    sys.exit(main())
