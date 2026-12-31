#!/usr/bin/env python3
"""A panel an update rolled back boots and runs, and says which image it left behind, on QEMU esp32s3 (OTA-22).

    python3 panel/test/qemu_rollback_event.py [--work DIR] [--no-build] [--minutes N]
    python3 panel/test/qemu_rollback_event.py --display [--work DIR] [--no-build]

The signed bench of qemu_ota_https.py (throwaway key A, the NIC, no PSRAM) delivers its connection through the default event loop,
as a board's Wi-Fi handler does. An image signed by key A is installed over the air on top of a running one and killed before it
is confirmed; the bootloader aborts it on the next reset, so otadata names its slot invalid. Every boot after that must run `--minutes`
(10) with no panic, the watch started, `up/health` carrying `rolled_back` with the left-behind version, and the same again after a power
cycle. A build that looks the slot up in the event handler panics on every boot, the `sys_evt` stack canary among them, which the run prints (a later panic can be the first one's damage).
`--display` installs an update that works but whose display does not start (WDOG display 1): it runs, reaches its origin, and after its
first minute the image before it is back; with a display that starts, the same update is kept.
Full lab only (a NIC). Exit 0 when every check passed.

@req OTA-22 @req OTA-4
"""
import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "panel" / "test"))
import qemu_ota_https as bench  # noqa: E402  - the signed bench, its throwaway keys and image stamping
from qemu_ota_channel import health  # noqa: E402
from qemu_ota_https import Board, Origin, RUNNING_NUMBER, SIGNED_BUILD, check, stamped  # noqa: E402

PANIC = r"Guru Meditation Error"
RUNNING = r"ota: running \S+, checking"
PANICS_ENOUGH = 3                                   # a build that panics is shown to do it on every boot


def boot(flash, version, whom):
    """Boots `flash` until the watch starts or `PANICS_ENOUGH` panics: (board, [(task, reason)] one per panic)."""
    board = Board(flash, psram=False)
    panics = []
    while len(panics) < PANICS_ENOUGH:
        start = len(board.log)
        line = board.wait(f"{RUNNING}|{PANIC}", 300)
        if line is None or re.search(RUNNING, line):
            break
        fault = board.wait(r"crash: fault: ", 60) or ""   # the next boot's report of this one, naming the task
        reason = next((entry for entry in board.log[start:] if "Debug exception reason" in entry or "panic'ed" in entry), line)
        task = re.search(r'"task":"([^"]*)"', fault)
        panics.append((task.group(1) if task else "?", reason.strip()))
    check(not panics, f"{whom}: no panic before the watch starts ({len(panics)} seen)")
    for task, reason in panics:
        print(f"    task {task}: {reason}", flush=True)
    check(not panics and any(re.search(RUNNING, entry) for entry in board.log),
          f"{whom}: the watch starts and says it runs {version}")
    return board, panics


def clean(board, version, left_behind, minutes, whom):
    """Health names the image left behind, the panel runs `minutes` without a panic, and answers at the end."""
    found = health(board)
    check(found.get("rolled_back") == left_behind, f"{whom}: up/health carries rolled_back={left_behind} ({found.get('rolled_back')})")
    start = len(board.log)
    board.drain(minutes * 60)
    check(not any(re.search(PANIC, line) for line in board.log[start:]), f"{whom}: {minutes} min with no panic")
    again = health(board)
    check(again.get("rolled_back") == left_behind and again.get("version", version) == found.get("version", version),
          f"{whom}: still answering and still reporting rolled_back at the end")


def display_decides(flash, running, update):
    """The same update twice: not kept without its display, kept with it."""
    Origin.offer = running
    board = Board(flash, psram=False)
    check(board.running(300) == running[1], "a fresh flash boots r1")
    board.send("WDOG display 1")
    board.drain(3)
    Origin.offer = update
    check(bench.installed(board, update[1]), "r2 booted and started its watch without its display")
    check(any("running on without it" in line for line in board.log), "...which it says")
    back = board.wait(RUNNING, 600)
    check(back is not None and running[1] in back, f"r1 is back by itself ({back})")
    check(health(board).get("rolled_back") == update[1], "...and says which image it left behind")
    board.send("WDOG display 0")
    board.drain(3)
    board.stop()
    return board


def display_starts(flash, running, update):
    Origin.offer = update
    board = Board(flash, psram=False)
    check(board.running(300) == running[1] and bench.installed(board, update[1]), "with its display, r2 is installed")
    board.drain(100)
    board.stop()
    kept_log = board.log
    board = Board(flash, psram=False)
    check(board.running(300) == update[1], "...and kept: a power cycle boots it again")
    board.log = kept_log + board.log
    return board


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--minutes", type=int, default=10, help="how long each clean boot must run")
    parser.add_argument("--display", action="store_true", help="whether an update is kept with and without its display")
    parser.add_argument("--no-build", action="store_true", help="reuse the signed build the set directory holds")
    parser.add_argument("--work", default="/tmp/qemu_ota_https", help="the directory qemu_ota_https.py keeps its keys and signed build in")
    args = parser.parse_args()
    work = Path(args.work)
    server = bench.serve(work, Origin)
    board = None
    try:
        if args.display:   # the bench clears PANEL_*: this build keeps the WDOG display line
            plain = bench.bench_environment
            bench.bench_environment = lambda: {**plain(), "PANEL_CRASH_TEST": "1"}
        keys = bench.signed_build(work, not args.no_build)
        stem = (work / "signed.bin").read_bytes()[bench.plugc.VERSION_FIELD].split(b"\0")[0].decode().rsplit(".", 1)[0]
        Origin.key = keys["a"].read_text()
        running = stamped(work / "signed.bin", work / "app-r1.bin", f"{stem}.r1", RUNNING_NUMBER, keys["a"])
        update = stamped(work / "signed.bin", work / "app-r2.bin", f"{stem}.r2", RUNNING_NUMBER + 1, keys["a"])
        flash = bench.flash_image(work, running[0], SIGNED_BUILD)
        if args.display:
            board = display_decides(flash, running, update)
            board = display_starts(bench.flash_image(work, running[0], SIGNED_BUILD), running, update)
            return 1 if bench.fails else 0
        print("1. r1 installs r2 over the air; r2 is killed unconfirmed, so the bootloader aborts it", flush=True)
        Origin.offer = update
        board = Board(flash, psram=False)
        check(board.running(300) == running[1], "a fresh flash boots r1 and starts the watch")
        check(bench.installed(board, update[1]), "r1 fetched, verified and booted r2, which is on probation")
        board.stop()
        Origin.offer = running                       # nothing newer: the rest of the run installs nothing
        print("2. the bootloader returns to r1 with r2's slot marked invalid; Wi-Fi up, the watch must start", flush=True)
        board, panics = boot(flash, running[1], "after the rollback")
        if panics:
            check(any(task == "sys_evt" for task, _ in panics), f"a panic is in the sys_evt task ({len(panics)} panics, tasks {', '.join(task for task, _ in panics)})")
        else:
            clean(board, running[1], update[1], args.minutes, "after the rollback")
            line = next((entry for entry in board.log if re.search(r"panel: \S+: \d+ bytes of its stack never used", entry)), "")
            found = re.search(r"panel: (\S+): (\d+) bytes of its stack", line)
            check(bool(found) and found.group(1) == "sys_evt", f"the connection was handled on sys_evt ({line.strip() or 'no line'})")
            if found:
                print(f"  sys_evt stack never used [QEMU esp32s3, signed bench, no PSRAM, first connection]: {found.group(2)} B", flush=True)
            print("3. a power cycle: the slot is still invalid, the next boot is the same", flush=True)
            board.stop()
            board, panics = boot(flash, running[1], "after a power cycle")
            if not panics:
                clean(board, running[1], update[1], 1, "after a power cycle")
    finally:
        if board:
            board.stop()
            (work / "console-rollback-event.log").write_text("\n".join(board.log) + "\n")
        server.shutdown()
    print(f"qemu rollback event: {'FAILED ' + str(len(bench.fails)) if bench.fails else 'ok'}", flush=True)
    return 1 if bench.fails else 0


if __name__ == "__main__":
    sys.exit(main())
