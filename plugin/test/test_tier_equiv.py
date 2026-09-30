#!/usr/bin/env python3
"""Live-boot half of LAB-18/LAB-20: assertions `tools/tierequiv.py` cannot
make by reading source alone, because the thing being asserted only shows up
in a real run.

Both check the *runner's own honesty* rather than the panel: that
`harness.py test` counts a self-skipped test as skipped (#490), and - INVERTED,
a PASS means the gap is still present - that `espsim send`'s exit code never
reflects reply success (`~/research/tool-suite-hang-audit.md` §3.2), so a fix
is noticed here, not silently.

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
# #490: a guarded test calls hp_skip(), and harness.py test counts it in the
# suite's tally and names it in its closing line - a skip never reads as a pass.
#
# A first invocation on a lab that has never composed anything can fail on
# an unrelated cold-start race (panel/managed_components/espressif__cjson
# not fetched yet - PLAB-20's gap 3); one retry is allowed.
def check_harness_counts_skips():
    for _attempt in range(2):
        r = _sh("python3 plugin/host/harness.py test samsung-tv", timeout=120)
        if r.returncode == 0 or "cJSON.c did not compile" not in (r.stdout + r.stderr):
            break
    suite_out = r.stdout.split("\ntier 1:")[0]
    reasons = re.findall(r"^  SKIP  \S", suite_out, re.M)
    tally = re.search(r"\b0 failures, 2 skipped\b", r.stdout)
    closing = re.search(r"^tier 1: 1 suite\(s\), 2 test\(s\) SKIPPED", r.stdout, re.M)
    _check("harness.py test samsung-tv: both guarded tests counted as skipped (#490)",
           r.returncode == 0 and len(reasons) == 2 and tally and closing,
           lambda: f"returncode={r.returncode} reasons={len(reasons)}\n"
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
    check_harness_counts_skips()
    check_espsim_send_exit_code_ignores_reply()
    if FAILED:
        print(f"\n{len(FAILED)} of 2 check(s) failed: {FAILED}", file=sys.stderr)
        print("An inverted gap closing is good news for the product and stale "
              "news for this file - re-read requirements/LAB-18.md / LAB-20.md "
              "before deciding which.", file=sys.stderr)
        return 1
    print("\nboth checks hold, live")
    return 0


if __name__ == "__main__":
    sys.exit(main())
