#!/usr/bin/env python3
"""ci_when - run a command only when the pull request changed a path it reads. @req CI-12

    python3 tools/ci_when.py [--base SHA] PATH... -- COMMAND...

PATH is a prefix. $CI_BASE_SHA is the base when --base is absent; with neither (a push, a lab), an
unreadable diff, or a changed PATH, COMMAND runs and its exit status is this one's. Otherwise it
prints that it did not run, and why, and exits 0.
"""
import argparse
import os
import subprocess
import sys


def main():
    argv = sys.argv[1:]
    if "--" not in argv or "--help" in argv[: argv.index("--")] or "-h" in argv[: argv.index("--")]:
        print(__doc__)
        return 0 if "--help" in argv or "-h" in argv else 2
    cut = argv.index("--")
    ap = argparse.ArgumentParser(add_help=False)
    ap.add_argument("--base", default=os.environ.get("CI_BASE_SHA", ""))
    ap.add_argument("paths", nargs="+")
    a = ap.parse_args(argv[:cut])
    cmd = argv[cut + 1:]
    if not cmd:
        print("ci_when: no command after --", file=sys.stderr)
        return 2
    if a.base:
        r = subprocess.run(["git", "diff", "--name-only", a.base, "HEAD"], capture_output=True, text=True)
        if r.returncode == 0 and not any(f.startswith(tuple(a.paths)) for f in r.stdout.split()):
            print(f"skipped: this change touches nothing under {' '.join(a.paths)}; main runs it ({' '.join(cmd)[:80]})")
            return 0
    return subprocess.call(cmd)


if __name__ == "__main__":
    sys.exit(main())
