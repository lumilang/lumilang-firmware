#!/usr/bin/env python3
"""ci_par - run independent commands side by side and print each one's result whole, in the order given. @req CI-12

    python3 tools/ci_par.py [-j N] "NAME :: COMMAND"...
    python3 tools/ci_par.py selftest

Each COMMAND runs under `bash -e`, output captured; N at a time (default 4). Afterwards, in argument
order: `PASS NAME (12s)` alone, or `FAIL NAME (12s)` and everything it printed. Exit 1 if any failed.
Only for commands that read shared inputs and write nowhere another one reads.
"""
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor


def one(spec):
    name, cmd = spec.split(" :: ", 1)
    t = time.monotonic()
    r = subprocess.run(["bash", "-e", "-c", cmd], capture_output=True, text=True)
    return name, r.returncode, time.monotonic() - t, r.stdout + r.stderr


def run(specs, jobs):
    with ThreadPoolExecutor(jobs) as pool:
        results = list(pool.map(one, specs))
    for name, rc, secs, out in results:
        print(f"{'PASS' if rc == 0 else 'FAIL'} {name} ({secs:.0f}s)")
        if rc:
            print("\n".join("    " + ln for ln in out.rstrip().splitlines()))
    return 1 if any(rc for _, rc, _, _ in results) else 0


def selftest():
    import contextlib
    import io
    buf = io.StringIO()
    with contextlib.redirect_stdout(buf):
        rc = run(["slow :: sleep 1; echo slow-out", "bad :: echo bad-out; exit 3", "good :: echo hidden"], 3)
    lines = buf.getvalue().splitlines()
    ok = (rc == 1 and lines[0].startswith("PASS slow") and lines[1].startswith("FAIL bad")
          and "    bad-out" in lines and "hidden" not in buf.getvalue() and "slow-out" not in buf.getvalue())
    print("ci_par selftest:", "ok" if ok else "FAILED\n" + buf.getvalue())
    return 0 if ok else 1


def main():
    argv = sys.argv[1:]
    if argv == ["selftest"]:
        return selftest()
    if not argv or argv[0] in ("-h", "--help") or not (argv[0] != "-j" or len(argv) > 2):
        print(__doc__)
        return 0 if argv and argv[0] in ("-h", "--help") else 2
    jobs = 4
    if argv[0] == "-j":
        jobs, argv = int(argv[1]), argv[2:]
    return run(argv, jobs)


if __name__ == "__main__":
    sys.exit(main())
