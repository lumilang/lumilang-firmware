#!/usr/bin/env python3
"""The two watches on the booted panel (QEMU esp32c3, a PANEL_CRASH_TEST image with mqtt-link, which carries the WDOG verb):
queries alone never start the agent-control period and the panel is not restarted in plain operation past 5 minutes;
control then silence restarts it at the period with the cause recorded, further control extends it, a query does not,
FOLLOW RELEASE ends it; a display loop that is blocked or spinning is reset in seconds with the cause "ui stalled";
a document is settled by finished passes of the display loop, not by time alone (SEC-22);
a panel whose display does not start tries it over three starts, then runs on without it (OTA-4).

Full or tiny lab, one QEMU at a time, about 10 minutes:

    PANEL_CRASH_TEST=1 python3 panel/test/qemu_watchdog.py [--no-build] [--quick]

`--quick` skips the 5-minute plain-operation wait, `--only plain|lapse|stall|settle|display|first` runs one group. QEMU delivers no timer-group
watchdog interrupt (esp32c3 and esp32s3), so the stall cases end through the expiry's own IDF path (`WDOG fire`) and the
hardware reset is only proved on glass.

@req DEV-27
@req DEV-41
@req SEC-22
@req OTA-4
"""
import argparse
import json
import os
import re
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(ROOT / "panel" / "tools"))
import espsim  # noqa: E402  - the emulator's own console helpers

os.environ.setdefault("SIM_DISPLAY", "none")   # headless: nothing here reads a pixel
ESPSIM = [sys.executable, str(ROOT / "panel" / "tools" / "espsim.py")]   # a tinylab's espsim is a shell function

RESET = r"ESP-ROM:"   # the ROM banner: the chip restarted
LAPSE_MS = 20000
STALL_SECONDS = 30          # the display watchdog's timeout
fails = []


def check(ok, what):
    print(f"  {'ok  ' if ok else 'FAIL'}  {what}", flush=True)
    if not ok:
        fails.append(what)


def boot():
    subprocess.run([*ESPSIM, "stop"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    subprocess.run([*ESPSIM, "start"], check=True, stdout=subprocess.DEVNULL)
    subprocess.run([*ESPSIM, "wait-boot", "--timeout", "180"], check=True, stdout=subprocess.DEVNULL)


def state():
    off = espsim.log_size()
    espsim.send("WDOG state")
    said = espsim.wait_for(r'@@WDOG \{"taken":(true|false)[^\n]*\}', off, 10.0) or ""
    found = re.search(r'"taken":(true|false)', said)
    return found is not None and found[1] == "true"


def pass_age_ms():
    off = espsim.log_size()
    espsim.send("WDOG state")
    said = espsim.wait_for(r'"pass_age_ms":\d+', off, 10.0) or ""
    found = re.search(r'"pass_age_ms":(\d+)', said)
    return int(found[1]) if found else None


def health_pass():
    """The [since boot, recent] longest display pass in ms that HEALTH says, or None."""
    off = espsim.log_size()
    espsim.send("HEALTH")
    said = espsim.wait_for(r'"disp_pass_ms":\[\d+,\d+\]', off, 10.0) or ""
    found = re.search(r'"disp_pass_ms":\[(\d+),(\d+)\]', said)
    return (int(found[1]), int(found[2])) if found else None


def restart_after(off, timeout):
    """Seconds until the chip restarts, or None."""
    began = time.monotonic()
    said = espsim.wait_for(RESET, off, timeout)
    return (time.monotonic() - began) if said else None


def settle(off):
    """Past the boot that followed the restart seen since `off`, to where verbs are answered."""
    if not espsim.wait_for(r"@@READY", off, 120.0):
        raise SystemExit("the panel did not come back after its restart")
    time.sleep(3)


def lapse_case():
    espsim.send(f"WDOG lapse {LAPSE_MS}")
    check(not state(), "after boot nobody has control")
    for verb in ("ALIVE", "HEALTH", "INFO", "MEM", "PLUGLIST", "FOLLOW"):
        espsim.send(verb)
        time.sleep(0.5)
    check(not state(), "queries (ALIVE, HEALTH, INFO, MEM, PLUGLIST, FOLLOW) take no control")

    off = espsim.log_size()
    espsim.send("TAP 5 5")
    began = time.monotonic()
    check(state(), "a TAP takes control")
    time.sleep(LAPSE_MS / 2000)
    for verb in ("ALIVE", "HEALTH"):
        espsim.send(verb)
    after = restart_after(off, LAPSE_MS / 1000 + 25)
    took = None if after is None else time.monotonic() - began
    check(took is not None and LAPSE_MS / 1000 - 2 <= took <= LAPSE_MS / 1000 + 12,
          f"silence after control restarts the panel at the period, queries not extending it ({took and round(took, 1)} s, want ~{LAPSE_MS // 1000})")
    settle(off)
    log = espsim.log_since(off)
    check('"kind":"restart"' in log and "agent control lapsed" in log,
          "...and the fault record names it: kind restart, cause agent control lapsed")
    check(not re.search(r"Guru|abort\(\)|panic", log), "...and it is a decided restart, not a panic")
    check(not state(), "...and the restarted panel starts with no control taken")


def extend_case():
    espsim.send(f"WDOG lapse {LAPSE_MS}")
    off = espsim.log_size()
    began = time.monotonic()
    for _ in range(5):   # five taps 8 s apart: 40 s, twice the period
        espsim.send("TREE")
        time.sleep(8)
    survived = restart_after(off, 0.1) is None
    check(survived, f"a control verb every 8 s keeps the panel up past the period ({round(time.monotonic() - began)} s)")
    check(state(), "...and control is still taken")
    off = espsim.log_size()
    check(restart_after(off, LAPSE_MS / 1000 + 25) is not None, "then silence restarts it")
    settle(off)


def release_case():
    espsim.send(f"WDOG lapse {LAPSE_MS}")
    off = espsim.log_size()
    espsim.send("FOLLOW HOLD")
    check(state(), "FOLLOW HOLD takes control")
    espsim.send("FOLLOW RELEASE")
    check(not state(), "FOLLOW RELEASE gives it up")
    check(restart_after(off, LAPSE_MS / 1000 + 15) is None, "...and no restart follows")


def plain_case(seconds):
    off = espsim.log_size()
    began = time.monotonic()
    while time.monotonic() - began < seconds:
        espsim.send("HEALTH")
        time.sleep(20)
    check(restart_after(off, 0.1) is None and not state(),
          f"{seconds} s of queries only: no restart, no control (default period, past 300 s)")


def stall_case(how):
    """QEMU delivers no timer-group watchdog interrupt, so `WDOG fire` runs the expiry's own IDF path once the loop is overdue."""
    time.sleep(STALL_SECONDS + 3)   # a loop that never passed would be overdue by now
    age = pass_age_ms()
    check(age is not None and age < 2000, f"a healthy display loop passes continuously (last pass {age} ms ago)")
    seen = health_pass()
    check(seen is not None and 0 < seen[0] < 2000 and seen[1] <= seen[0],
          f"HEALTH carries the longest display pass, since boot and recent, small on a healthy loop ({seen})")
    boot_log = espsim.log_size()
    espsim.send(f"WDOG {how}")
    time.sleep(STALL_SECONDS / 2)
    espsim.send("WDOG fire")
    check(espsim.wait_for(r"@@WDOG not due", boot_log, 3.0) is not None and restart_after(boot_log, 1.0) is None,
          f"a display loop that is {how} is not yet overdue half the timeout in")
    time.sleep(STALL_SECONDS / 2 + 1)
    espsim.send("WDOG fire")
    took = restart_after(boot_log, 20)
    check(took is not None, f"a display loop that has been {how} past {STALL_SECONDS} s ends in a reset through the watchdog's own path")
    settle(boot_log)
    log = espsim.log_since(boot_log)
    check('"cause":"ui stalled"' in log and '"kind":"twdt"' in log, "...and the fault record says kind twdt, cause ui stalled")


DOCUMENT = '{"lumilang":1,"id":"settle","root":{"type":"label","text":"settle"}}'


def pushed():
    """DOCUMENT put up over LUMILANG: its reply as a dict, or {}."""
    off = espsim.log_size()
    espsim.send("LUMILANG " + DOCUMENT)
    match = re.search(r"@@LUMILANG (\{.*\})", espsim.wait_for(r"@@LUMILANG [^\n]*\n", off, 20.0) or "")
    return json.loads(match[1]) if match else {}


def settle_case():
    """No pass finishes after the document went up: time alone does not settle it, so the second reset sets it aside."""
    for turn in ("first", "second"):
        check(pushed().get("ok") is True, f"the document goes up the {turn} time")
        off = espsim.log_size()
        espsim.send("WDOG hang")
        time.sleep(STALL_SECONDS + 2)
        espsim.send("WDOG fire")
        check(restart_after(off, 20) is not None, "...and the panel resets with no pass finished")
        settle(off)
    check(pushed().get("err") == "barred", "after the second the document is set aside")
    check(pass_age_ms() is not None, "...and the panel answers without it")


def display_case(fault, what, seconds):
    """The bench's display does `fault` at its next starts (main.c's bench_display_start()): three tries, then none."""
    espsim.send(f"WDOG display {fault}")
    time.sleep(1)
    off = espsim.log_size()
    espsim.send("restart")
    check(espsim.wait_for(r"@@READY", off, 4 * seconds + 120.0) is not None, f"a panel whose display {what} runs on without it")
    log = espsim.log_since(off)
    check(len(re.findall(RESET, log)) == 4, f"...after three tries ({len(re.findall(RESET, log))} starts, want 4)")
    check("running on without it" in log and "Guru" not in log, "...and says so")
    time.sleep(3)
    check(pass_age_ms() is not None and health_pass() is not None, "...its loop passes and it answers")
    espsim.send("WDOG display 0")
    time.sleep(1)
    off = espsim.log_size()
    espsim.send("restart")
    check(espsim.wait_for(r"QEMU RGB panel up", off, 60.0) is not None, "the next restart tries the display again")
    settle(off)


def first_screen_case():
    """The first screen is watched like every later pass, and a failed LVGL check is recorded and reported as a fault."""
    espsim.send("WDOG display 3")
    time.sleep(1)
    off = espsim.log_size()
    espsim.send("restart")
    check(espsim.wait_for(r"The display watchdog resets", off, 60.0) is not None, "the display watchdog starts before the first screen")
    time.sleep(STALL_SECONDS + 2)
    espsim.send("WDOG display 0")
    time.sleep(1)
    off = espsim.log_size()
    espsim.send("WDOG fire")
    check(restart_after(off, 20) is not None, "a first screen past the timeout ends in a reset")
    settle(off)
    check('"cause":"ui stalled"' in espsim.log_since(off), "...named in the fault record")
    off = espsim.log_size()
    espsim.send("CRASH assert")
    settle(off)
    log = espsim.log_since(off)
    check("LVGL assert" in log and '"kind":"abort"' in log, "a failed LVGL check leaves a fault record")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--no-build", action="store_true", help="boot the last build")
    parser.add_argument("--quick", action="store_true", help="skip the 5-minute plain-operation wait")
    parser.add_argument("--only", choices=("plain", "lapse", "stall", "settle", "display", "first"), help="one group of cases")
    args = parser.parse_args()
    if not args.no_build:
        subprocess.run([*ESPSIM, "build", "launcher", "mqtt-link"], check=True)
    boot()
    if args.only == "plain" or (not args.only and not args.quick):
        plain_case(330)
    if args.only in (None, "lapse"):
        lapse_case()
        extend_case()
        release_case()
    if args.only in (None, "stall"):
        stall_case("hang")
        stall_case("spin")
    if args.only in (None, "settle"):
        settle_case()
    if args.only in (None, "display"):
        display_case(1, "does not start", 0)
        display_case(2, "never answers", 60)
    if args.only in (None, "first"):
        first_screen_case()
    subprocess.run([*ESPSIM, "stop"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    print(f"qemu_watchdog: {len(fails)} failed")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
