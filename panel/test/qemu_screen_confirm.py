#!/usr/bin/env python3
"""A board-settings change confirmed on the glass, end to end in QEMU: a setup line on the console restarts into the
pattern, four taps keep it, no taps revert it after 30 s (60 s for the first, never kept one) naming the corners, a restart mid-confirm reverts it, and the
reports wait on the console until acknowledged; `share 0` empties them. An NVS image holding a configuration and no
trial (an install nobody proposed) is asked for at its first boot and not again once kept.

    python3 panel/test/qemu_screen_confirm.py [--no-build] [--shots DIR] [--guard]

A tinylab boots it headlessly (taps go through sim_control); `--shots` needs a full lab and saves the pattern.
`--guard` (an image built with PANEL_CRASH_TEST=1 and mqtt-link) crashes a document mid-test: the revert and
doc_guard's boot-loop guard (SEC-22) both end on the confirmed configuration, the document barred.
@req HW-73 @req HW-72 @req HW-106
"""
import argparse
import json
import re
import subprocess
import sys
import time
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[1] / "tools"   # panel/tools: espsim
sys.path.insert(0, str(TOOLS))
import espsim  # noqa: E402

LINE = "setup id=qemu ctrl=ST7789 bus=spi w=320 h=240 sig=1,2,3,4,5,6,7"
ASKING = r'"t":"confirm","state":"asking".*\}'
VERDICT = r'"t":"confirm","state":"(kept|reverted)".*\}'
fails = []


def check(ok, what):
    print(f"  {'ok  ' if ok else 'FAIL'}  {what}", flush=True)
    if not ok:
        fails.append(what)


def espsim_run(*args):
    subprocess.run([sys.executable, str(TOOLS / "espsim.py"), *args], check=True,
                   stdout=subprocess.DEVNULL)


def door(line, pattern, timeout=8.0):
    off = espsim.log_size()
    espsim.send(line)
    return espsim.wait_for(pattern, off, timeout) or ""


def asked_after(line):
    """Sends a setup line and waits through its restart for the pattern; the asking line as a dict, or None."""
    off = espsim.log_size()
    espsim.send(line)
    said = espsim.wait_for(ASKING, off, 120) or ""
    match = re.search(r'\{"t":"confirm","state":"asking"[^\n]*\}', said)
    return json.loads(match.group(0)) if match else None


def corner_centres(target):
    """Each target's middle, as screen_confirm.c's confirm_corner_box() places it on a rect or round panel."""
    width, height = espsim.panel_size()
    left, top, right, bottom = target // 2, target // 2, width - target + target // 2, height - target + target // 2
    if (espsim.plugc.target(espsim.TARGET).get("sim") or {}).get("shape_round"):
        along = min(width, height) // 2 * 72 // 100 * 7071 // 10000
        left, top, right, bottom = width // 2 - along, height // 2 - along, width // 2 + along, height // 2 + along
    return {"top-left": (left, top), "top-right": (right, top), "bottom-right": (right, bottom), "bottom-left": (left, bottom)}


def tapped(point, pattern):
    """Taps `point`; the confirm line matching `pattern` it caused, as a dict, or None."""
    off = espsim.log_size()
    espsim_run("tap", *map(str, point))
    said = espsim.wait_for(r'(\{"t":"confirm","state":"' + pattern + r'"[^\n]*\})\r?\n', off, 10) or ""
    match = re.search(r'\{"t":"confirm","state":"' + pattern + r'"[^\n]*\}', said)
    return json.loads(match.group(0)) if match else None


def reports():
    """The queued reports, asked for again while fewer came back than the listing counts: a listing the panel started
    by itself may end inside the one asked for."""
    for _ in range(3):
        said = door("screen", r'"t":"screen","share"[^\n]*\}')
        found = {}
        for line in re.findall(r'(\{"t":"screen","report":[^\n]*\})\r?\n', said):   # whole lines only
            report = json.loads(line)["report"]
            found[report["id"]] = report
        counted = re.findall(r'"t":"screen","share":\w+,"queued":(\d+)', said)
        if not counted or len(found) >= int(counted[-1]):
            break
    return list(found.values()), said


def kept_by_taps(shots):
    asked = asked_after(LINE)
    check(asked is not None and asked["input"] == "touch" and asked["seconds"] == 60,
          f"the first setup line restarts into the pattern, by touch, for 60 s: {asked}")
    if not asked:
        return
    if shots:
        time.sleep(2)   # the first frame of the pattern has to finish flushing
        espsim_run("shot", str(Path(shots) / f"confirm-{'x'.join(map(str, espsim.panel_size()))}.png"))
    taps_in_order(asked)
    kept_report()


def taps_in_order(asked):
    """A miss first, then each target where the panel says it is shown, in its own order."""
    width, height = espsim.panel_size()
    start = espsim.log_size()
    missed = tapped((width // 2, height // 2), "missed")
    check(missed is not None and missed["misses"] == 1, f"a touch beside the one target shown is a miss: {missed}")
    centres, target, seen = corner_centres(asked["target_px"]), asked["target"], []
    for _ in range(4):
        reached = tapped(centres[target], "(reached|kept)")
        if not reached or reached["state"] != "reached":
            break
        seen.append(reached["corner"])
        target = reached["next"]
    verdict = espsim.wait_for(VERDICT, start, 10) or ""
    check(sorted(seen) == sorted(centres) and '"state":"kept"' in verdict,
          f"each target touched as it was shown, in the panel's own order {seen}, keeps it")


def kept_report():
    queued, _ = reports()
    result = queued[0]["result"] if len(queued) == 1 else {}
    touches = (result.get("evidence") or {}).get("events", [])
    check(result.get("ok") is True and result.get("misses") == 1 and "id=qemu" in queued[0]["config"],
          f"a kept report waits on the console: {result}")
    check(len(touches) == 5 and [touch[9] for touch in touches] == [0, 1, 1, 1, 1],
          f"with every press as evidence, the miss first: {touches}")
    check(all(word not in json.dumps(queued) for word in ("mac", "ssid", "pass")), "with no mac, Wi-Fi or password in it")
    check(bool(queued) and (queued[0].get("record") or {}).get("t") == "fp", "and with the board's fingerprint record")


def reverted_by_nobody():
    asked = asked_after(LINE.replace("w=320", "w=320 mirror_x=1"))
    check(asked is not None and asked["seconds"] == 30, f"a second change asks again, for 30 s: {asked}")
    said = espsim.wait_for(VERDICT, espsim.log_size(), 45) or ""
    check('"state":"reverted"' in said and '"reason":"timeout"' in said and '"back_on":"qemu"' in said,
          "untouched for 30 s it is reverted, back on the kept one")
    espsim.wait_for(r"@@READY", espsim.log_size(), 120)
    queued, _ = reports()
    failed = [report for report in queued if not report["result"]["ok"]]
    check(len(failed) == 1 and failed[0]["result"]["unreached"] == ["top-left", "top-right", "bottom-right", "bottom-left"]
          and "mirror_x=1" in failed[0]["config"], "its report names the failed line and all four corners")
    for report in queued:
        door(f"screen ack {report['id']}", r'"t":"screen","acked".*\}')
    check(not reports()[0], "acknowledged, they are gone")


def bench_keep():
    """A lab image answers the test with `screen keep`: kept, and not reported."""
    asked_after(LINE.replace("w=320", "w=320 mirror_y=1"))
    before = len(reports()[0])
    said = door("screen keep", VERDICT, 10)
    check('"state":"kept"' in said and '"input":"bench"' in said, "a lab image's `screen keep` keeps it, as the bench")
    check(len(reports()[0]) == before, "and reports nothing: a bench is no evidence")


def skipped():
    """@req HW-106. `screen skip`, the page's "Skip the check": kept unverified, said as input skipped, not reported."""
    asked_after(LINE.replace("w=320", "w=320 bgr=1"))
    before = len(reports()[0])
    said = door("screen skip", VERDICT, 10)
    check('"state":"kept"' in said and '"input":"skipped"' in said, "`screen skip` keeps it, as skipped")
    check(len(reports()[0]) == before, "and reports nothing: nobody saw the glass")


DOCUMENT = TOOLS.parents[1] / "panel" / "test" / "hostile_corpus" / "bf03_percent_loop.lumi.json"


def pushed(text, timeout=60.0):
    """LUMILANG `text`; its @@LUMILANG reply as a dict, or None."""
    off = espsim.log_size()
    espsim.send("LUMILANG " + json.dumps(json.loads(text), separators=(",", ":")))
    match = re.search(r"@@LUMILANG (\{.*\})", espsim.wait_for(r"@@LUMILANG |rst:", off, timeout) or "")
    return json.loads(match[1]) if match else None


def crashed():
    off = espsim.log_size()
    espsim.send("CRASH abort")
    return espsim.wait_for(r"@@READY", off, 120) or ""


def guard():
    """A document crashes the panel while a change is on trial, then again on the confirmed configuration."""
    asked_after(LINE.replace("id=qemu", "id=qemu-guard"))
    document = DOCUMENT.read_text()
    check((pushed(document) or {}).get("ok"), "a document goes up while the glass asks")
    after = crashed()
    check('"reason":"restarted"' in after and '"back_on":"qemu"' in after,
          "it crashes: the next boot reverts the change, doc_guard having counted a strike first")
    espsim.wait_for(r"@@READY", espsim.log_size(), 120)
    check('"id":"qemu"' in door("id", r'"t":"panel".*\}'), "back on the confirmed configuration")
    check((pushed(document) or {}).get("ok"), "the document goes up again")
    crashed()
    refused = pushed(document) or {}
    check(not refused.get("ok") and refused.get("err") == "barred", f"it crashed again: barred ({refused})")
    check('"id":"qemu"' in door("id", r'"t":"panel".*\}'), "and the configuration is still the confirmed one")


def installed_nvs(line):
    """NVS holding only the configuration `line` stores, as the page's writer lays it out, without its trial: what the
    probe's handover, an older image or tools/boardnvs.py leaves."""
    script = ("const N = require(process.argv[1]); process.stdout.write(Buffer.from(N.image(N.panelcfg(process.argv[2]), "
              f"{espsim.NVS_LEN})))")
    image = subprocess.run(["node", "-e", script, str(TOOLS.parents[1] / "tools" / "nvsimage.js"), line],
                           check=True, capture_output=True).stdout
    flash = bytearray(espsim.FLASH_IMG.read_bytes())
    flash[espsim.NVS_OFF:espsim.NVS_OFF + espsim.NVS_LEN] = image
    espsim.FLASH_IMG.write_bytes(flash)


def first_boot():
    """The first boot after an install nobody proposed asks the glass; kept by its taps, later boots do not. @req HW-73"""
    espsim_run("stop")
    installed_nvs(LINE.replace("setup ", "").replace("id=qemu", "id=qemu-installed"))
    espsim_run("start")
    said = espsim.wait_for(ASKING, 0, 120) or ""   # start empties the console log
    match = re.search(r'\{"t":"confirm","state":"asking"[^\n]*\}', said)
    asked = json.loads(match.group(0)) if match else None
    check(asked is not None and asked["input"] == "touch" and not asked.get("fitting"),
          f"a configuration in NVS with no trial is asked for at its first boot, by touch: {asked}")
    if not asked:
        return
    taps_in_order(asked)
    queued, _ = reports()
    installed = [report for report in queued if "id=qemu-installed" in report["config"]]
    check(bool(installed) and installed[0]["source"] == "install", "its report names the install as the source")
    for report in queued:
        door(f"screen ack {report['id']}", r'"t":"screen","acked".*\}')
    off = espsim.log_size()
    espsim.send("restart")
    espsim.wait_for(r"@@READY", off, 120)
    time.sleep(3)   # the asking would have begun by now
    check('"t":"confirm","state":"asking"' not in espsim.log_since(off), "kept, the next boot asks nothing")


def reverted_by_restart():
    before = len(reports()[0])
    asked_after(LINE.replace("w=320", "w=320 invert=1"))
    off = espsim.log_size()
    espsim.send("restart")
    said = espsim.wait_for(VERDICT, off, 120) or ""
    check('"reason":"restarted"' in said, "a restart while asking reverts at the next boot")
    espsim.wait_for(r"@@READY", espsim.log_size(), 120)
    check('"t":"confirm","state":"asking"' not in espsim.log_since(off), "without asking again")
    check(len(reports()[0]) == before + 1, "and leaves one report")
    door("screen share 0", r'"t":"screen","share".*\}')
    queued, said = reports()
    check(not queued and '"share":false' in said, "share 0 empties the queue")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--no-build", action="store_true", help="boot the last build")
    parser.add_argument("--shots", help="save the pattern's screenshot here (full lab)")
    parser.add_argument("--guard", action="store_true", help="the doc_guard part (a PANEL_CRASH_TEST=1 image with mqtt-link)")
    args = parser.parse_args()
    if not args.no_build:
        espsim_run("build", *(["launcher", "mqtt-link"] if args.guard else []))
    espsim.blank_nvs()
    espsim_run("restart")
    espsim_run("wait-boot", "--timeout", "120")
    kept_by_taps(args.shots)
    reverted_by_nobody()
    bench_keep()
    skipped()
    if args.guard:
        guard()
    first_boot()
    reverted_by_restart()
    espsim_run("stop")
    print("qemu_screen_confirm: " + ("FAILED: " + "; ".join(fails) if fails else "ok"))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
