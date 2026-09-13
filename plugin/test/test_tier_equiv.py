#!/usr/bin/env python3
"""Live-boot half of LAB-18/LAB-20: assertions `tools/tierequiv.py` cannot
make by reading source alone, because the thing being asserted only shows up
in a real run.

Like `tierequiv.py`, both cases here are INVERTED: a PASS means the named
gap is still present. `test_qemu.py`'s own header explains why "it booted
and did not crash" is the weak version of a check; these two are the same
discipline applied to the *runner's own honesty* rather than to the panel -
issue #490 (a self-skipped host test reads as a pass) and
`~/research/tool-suite-hang-audit.md` §3.2 (`espsim send`'s exit code never
reflects reply success), asserted live so a fix to either is noticed as a
change here, not silently.

Needs a tinylab (host cc + headless QEMU); no X server, no pixels.

    python3 plugin/test/test_tier_equiv.py
"""
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent

FAILED = []


# Deliberately not test_qemu.py's own sh()/espsim(): those hardcode
# SIM_DISPLAY=":97" for a full lab's Xvfb, and this file's whole point is
# running headless in a plain tinylab.
def _sh(cmd, timeout=300):
    return subprocess.run(["bash", "-lc", cmd], cwd=str(ROOT), capture_output=True,
                           text=True, timeout=timeout)


def _espsim(args, timeout=180):
    return _sh(f"SIM_DISPLAY=none python3 panel/tools/espsim.py {args}", timeout)


def _check(name, ok, detail_fn=lambda: ""):
    detail = "" if ok else detail_fn()
    print(("ok   " if ok else "FAIL ") + name + (f" — {detail}" if detail else ""))
    if not ok:
        FAILED.append(name)


# @req LAB-18
# harness.py test's summary counts only checks that ran; samsung-tv's two
# self-guarded tests (issue #490) print "(skipped: ...)" and return without
# asserting anything, and neither the exit code nor the summary line says so.
#
# A first invocation on a lab that has never composed anything can fail on
# an unrelated cold-start race (panel/managed_components/espressif__cjson
# not fetched yet - PLAB-20's gap 3, distinct from what this checks); harness
# prints a Refused compile failure to stderr, so both streams are checked.
# One retry is allowed before this reports what it is actually here to report.
def check_harness_skip_is_invisible():
    for _attempt in range(2):
        r = _sh("python3 plugin/host/harness.py test samsung-tv", timeout=120)
        if r.returncode == 0 or "cJSON.c did not compile" not in (r.stdout + r.stderr):
            break
    skipped = len(re.findall(r"\(skipped:", r.stdout))
    clean_summary = re.search(r"\b0 failures\b", r.stdout) is not None
    _check("harness.py test samsung-tv: #490's skip-invisibility still holds",
           r.returncode == 0 and skipped >= 2 and clean_summary,
           lambda: f"returncode={r.returncode} skipped_lines={skipped}\n"
                   f"{r.stdout[-2000:]}\n{r.stderr[-1000:]}")


# @req LAB-20
# espsim send has no sys.exit() of its own (tools/tierequiv.py's static
# check); this is the same fact proved live against a booted image. An
# unrecognised verb gets a real, explicit `@@ERR unknown command: ...` back
# from the firmware - not silence - and cmd_send still exits 0, which is the
# sharper version of the claim: the exit code carries no information about
# whether the reply was success, failure, or nothing at all.
def check_espsim_send_exit_code_ignores_reply():
    boot = _espsim("run clock-face")
    if boot.returncode != 0:
        _check("espsim send: exit code ignores reply outcome (#3.2)", False,
               lambda: f"boot failed: {boot.stdout[-1000:]}\n{boot.stderr[-500:]}")
        return
    try:
        r = _espsim("send NOSUCHVERB probably-unanswered", timeout=15)
        got_err_reply = "@@ERR" in (r.stdout or "")
        _check("espsim send: exit code ignores reply outcome (#3.2)",
               r.returncode == 0 and got_err_reply,
               lambda: f"returncode={r.returncode} stdout={r.stdout!r}")
    finally:
        _espsim("stop")


def main():
    check_harness_skip_is_invisible()
    check_espsim_send_exit_code_ignores_reply()
    if FAILED:
        print(f"\n{len(FAILED)} of 2 gap(s) no longer confirmed: {FAILED}", file=sys.stderr)
        print("A gap closing is good news for the product and stale news for "
              "this file - re-read requirements/LAB-18.md / LAB-20.md before "
              "deciding which.", file=sys.stderr)
        return 1
    print("\nboth tracked gaps confirmed present, live")
    return 0


if __name__ == "__main__":
    sys.exit(main())
