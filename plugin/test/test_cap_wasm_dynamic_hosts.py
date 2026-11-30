#!/usr/bin/env python3
# @req PLG-62
"""
cap_wasm_host()'s table against the real WAMR interpreter, three times in
one process at three different sizes - the replacing path nothing else
exercises, because every other real-tier test calls cap_wasm_host() exactly
once per process. plugin/test/wasm_dynamic_hosts.c is the driver; this
builds it with the device's own cap_wasm.c, not the host tier's mirror.

    python3 plugin/test/test_cap_wasm_dynamic_hosts.py
"""
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(ROOT / "plugin" / "host"))
import harness                                              # noqa: E402


def main(argv):
    try:
        driver = harness.dynamic_hosts_driver()
    except harness.Refused as exc:
        print(f"refused: {exc}", file=sys.stderr)
        return 2
    print(harness.wasm_note("real"))
    r = subprocess.run([str(driver)], capture_output=True, text=True)
    print(r.stdout, end="")
    bad = r.returncode != 0

    # The driver prints the two numbers its over-ceiling call expects to see
    # named; the warning itself is cap_wasm_host()'s own, on this process's
    # real stderr - checked here rather than re-captured in C.
    m = re.search(r"expect the warning to name (\d+) and (\d+)", r.stdout)
    if m:
        n, ceiling = m.group(1), m.group(2)
        warned = n in r.stderr and ceiling in r.stderr
        print(f"{'ok  ' if warned else 'FAIL'}  "
              f"...and a warning on stderr names {n} and {ceiling}")
        bad = bad or not warned
    else:
        print("FAIL wasm_dynamic_hosts printed no expectation to check "
              "stderr against", file=sys.stderr)
        bad = True

    if r.stderr.strip():
        print(r.stderr, file=sys.stderr, end="")
    if r.returncode != 0:
        print(f"FAIL wasm_dynamic_hosts exited {r.returncode}", file=sys.stderr)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
