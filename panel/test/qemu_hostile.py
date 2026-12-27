#!/usr/bin/env python3
"""The hardening corpus on the booted panel: a hostile document's privileged verb reaches no handler, the panel's own
settings sheet still does, the layout documents that restarted the panel render and it stays up, and a document that
restarts the panel twice is not put up a third time.

Full lab (espsim boots the esp32c3 image; PANEL_CRASH_TEST=1 for the last part, a test image with mqtt-link only):

    PANEL_CRASH_TEST=1 python3 panel/test/qemu_hostile.py [--no-build] [--before]

`--before` runs against an image without the fixes and reports what it does instead of failing.

@req SEC-20
@req SEC-22
"""
import argparse
import json
import re
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(ROOT / "panel" / "tools"))
import espsim  # noqa: E402  - the emulator's own console helpers
from settings_pages import TILE, row, switch  # noqa: E402

CORPUS = ROOT / "panel" / "test" / "hostile_corpus"
fails = []


def check(ok, what):
    print(f"  {'ok  ' if ok else 'FAIL'}  {what}", flush=True)
    if not ok:
        fails.append(what)


def push(doc, timeout=60.0):
    """LUMILANG `doc` (text); its @@LUMILANG reply, and the console after it."""
    time.sleep(1)   # the journal settles first: boot text flushed late would match `rst:` below
    off = espsim.log_size()
    espsim.send("LUMILANG " + json.dumps(json.loads(doc), separators=(",", ":")))
    said = espsim.wait_for(r"@@LUMILANG |Guru|LVGL assert|rst:", off, timeout) or ""
    m = re.search(r"@@LUMILANG (\{.*\})", said)
    return (json.loads(m[1]) if m else None), said


def console_since(off, pattern, timeout):
    return espsim.wait_for(pattern, off, timeout) or ""


def alive():
    off = espsim.log_size()
    espsim.send("ALIVE")
    return bool(espsim.wait_for(r"@@HERE", off, 10.0))


def boot():
    subprocess.run(["espsim", "stop"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    subprocess.run(["espsim", "start"], check=True, stdout=subprocess.DEVNULL)
    subprocess.run(["espsim", "wait-boot", "--timeout", "180"], check=True, stdout=subprocess.DEVNULL)


def rebooted_after(off, timeout=90.0):
    """Waits for the panel to come back after a reset since `off`; true when it did."""
    return bool(espsim.wait_for(r"@@READY", off, timeout))


def verbs(a):
    r, _ = push((CORPUS / "ac_sys_verbs.lumi.json").read_text())
    check(r is not None and r.get("ok"), f"the corpus document with sys. verbs builds ({r})")
    for widget, verb in (("short", "sys.wifi"), ("tap", "sys.restart")):
        off = espsim.log_size()
        subprocess.run(["espsim", "click", widget], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        said = console_since(off, r"@@VERBDROP|restarting from the settings|@@READY", 8.0)
        if a.before:
            print(f"  before: tap on {widget} ({verb}): {said.strip()[:200]!r}")
            if "@@READY" in said or "restarting" in said:
                espsim.wait_for(r"@@READY", off, 90.0)
            continue
        check("@@VERBDROP" in said and verb in said and "restarting" not in said,
              f"a tap on '{widget}' ({verb}) from a pushed document is dropped and counted, no handler runs")
    check(alive(), "...and the panel still answers")


def settings_still_work(a):
    off = espsim.log_size()
    w, h = espsim.panel_size()
    espsim.send(f"SWIPE {w // 2} 1 {w // 2} {h * 3 // 4} 300")   # down from the top edge: the settings sheet
    espsim.wait_for(r"@@TAPEND|@@SWIPE|settings", off, 10.0)
    off = espsim.log_size()
    for step in (TILE["about"], "Service and diagnostics", "Frame rate chart"):
        nodes = json.loads(subprocess.run(["espsim", "tree", "--json"], capture_output=True, text=True, check=True).stdout)
        subprocess.run(["espsim", "click", row(nodes, step) or switch(nodes, step) or step], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        time.sleep(1)
    said = console_since(off, r'@@VERB \{"v":"sys.fps"\}|@@VERBDROP', 10.0)
    check('"sys.fps"' in said and "@@VERBDROP" not in said, "the settings sheet's own row still reaches its handler")


def layouts(a):
    for name in ("bf03_percent_loop", "bf03b_wrap_loop", "bf03c_bound_loop"):
        off = espsim.log_size()
        r, said = push((CORPUS / f"{name}.lumi.json").read_text())
        if a.before:
            back = rebooted_after(off, 30.0)
            print(f"  before: {name}: reply {r}, reset {back}: {said.strip()[-200:]!r}")
            continue
        check(r is not None and r.get("ok") and "LVGL assert" not in said, f"{name} renders ({r})")
        check(alive(), f"...and the panel stays up after {name}")


def guard(a):
    doc = (CORPUS / "bf03_percent_loop.lumi.json").read_text()
    for strike in (1, 2):
        r, _ = push(doc)
        off = espsim.log_size()
        espsim.send("CRASH abort")
        check(rebooted_after(off), f"strike {strike}: the panel restarts after a crash with the document up")
    r, said = push(doc)
    check(r is not None and not r.get("ok") and r.get("err") == "barred",
          f"the third time the document is refused, not put up ({r})")
    check(alive(), "...and the panel is up, on its own notice")
    time.sleep(2)   # the console journal settles past the refusal's reply before the next push is timed
    r, _ = push((CORPUS / "ac_emit_topic.lumi.json").read_text())
    check(r is not None and r.get("ok"), "another document still goes up")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--no-build", action="store_true", help="boot the last build")
    ap.add_argument("--before", action="store_true", help="an image without the fixes: report, do not fail")
    ap.add_argument("--no-guard", action="store_true", help="skip the crash part (an image without PANEL_CRASH_TEST)")
    a = ap.parse_args()
    if not a.no_build:
        # mqtt-link brings cap_control, which carries the CRASH verb of a PANEL_CRASH_TEST image
        subprocess.run(["espsim", "build", "launcher", *([] if a.no_guard or a.before else ["mqtt-link"])], check=True)
    boot()
    verbs(a)
    if not a.before:
        settings_still_work(a)
    layouts(a)
    if not a.before and not a.no_guard:
        guard(a)
    print(f"qemu_hostile: {len(fails)} failed")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
