#!/usr/bin/env python3
"""The panel's fingerprint never touches a pin its board configuration uses (HW-37).

For every board file, the setup line the flashing page sends (tools/mksite.py
board_setup) and the board's holds go through panel_fp_owned() and the shared
collector with a recording HAL: every claimed pin must come out O (or R where
the chip reserves it) and the HAL must never have been called on it. And the
panel's collector carries no decay sweep and no I2C scan.

    python3 panel/test/test_panel_fp.py

@req HW-37
"""
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import firmware_headers  # noqa: E402
import mksite  # noqa: E402

FP = ROOT / "probe" / "components" / "board_fp"


def dsi_setup(b):
    """The pins a stored MIPI-DSI configuration claims: rst and backlight in sig[0..1] and the touch bus (panel_config.c)."""
    p, t = b.get("panel", {}), b.get("touch", {})
    if p.get("interface") != "mipi_dsi":
        return None
    pin = lambda v: v if isinstance(v, int) else -1  # noqa: E731
    return (f"id={b['id']} sig={pin(p.get('rst'))},{pin(p.get('backlight'))} "
            f"tsda={pin(t.get('sda'))} tscl={pin(t.get('scl'))} trst={pin(t.get('rst'))}")


def claimed(setup, holds):
    pins = set()
    for key in ("sig", "data", "ispi", "tsda", "tscl", "trst"):
        m = re.search(rf"(?:^| ){key}=([-\d,]+)", setup)
        pins |= {int(v) for v in m.group(1).split(",")} if m else set()
    return {p for p in pins | holds if p >= 0}


def holds_of(b):
    return {int(m) for v in (b.get("hold") or {}).values()
            for m in re.findall(r"gpio:\s*(\d+)", str(v))}


def board_lines(fails):
    """(id, chip, setup line, holds) for every board file in play."""
    boards = []
    for f in sorted((ROOT / "boards").glob("*.yml")):
        b = mksite.read_board(f)
        if not b.get("id"):
            continue   # inert: not in play
        setup = mksite.board_setup(b, unverified_ok=True) or dsi_setup(b)
        if setup:
            boards.append((b["id"], b["mcu"]["chip"], setup, holds_of(b)))
        else:
            fails.append(f"{b['id']}: no configuration this test can express - add its bus here")
    return boards


def collect(boards):
    firmware_headers.write(["panel"])
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "test_panel_fp"
        cc = ["cc", "-Wall", "-Wextra", "-Werror", "-o", str(exe), str(ROOT / "panel/test/test_panel_fp.c"),
              str(ROOT / "panel/main/panel_fp.c"), str(FP / "bfp_core.c"), str(ROOT / "components/board_io/board_io_power.c"), str(ROOT / "components/board_io/board_io_out.c"), str(ROOT / "components/board_io/board_io_part.c"),
              f"-I{ROOT / 'panel/main'}", f"-I{ROOT / 'components/board_io/include'}", f"-I{ROOT / 'plugin/host/shim'}", f"-I{FP / 'include'}"]
        subprocess.run(cc, check=True)
        return subprocess.run([str(exe)], input="".join(f"{c} {s}\n" for _, c, s, _ in boards),
                              capture_output=True, text=True, check=True).stdout.splitlines()


def judge(board, line, fails):
    bid, chip, setup, holds = board
    m = re.match(r"(\S+) touched=([0-9a-f]+) owned=([0-9a-f]+) pins=(.*)$", line)
    if not m or m.group(1) != bid:
        fails.append(f"{bid}: unreadable answer {line!r}")
        return
    touched = int(m.group(2), 16)
    cls = {int(g): c[0] for g, c in (e.split("=") for e in m.group(4).split())}
    want = claimed(setup, holds)
    fails += [f"{bid} ({chip}): GPIO {p} is claimed and reported {cls.get(p)!r}, not O"
              for p in sorted(want) if cls.get(p) not in ("O", "R")]
    fails += [f"{bid} ({chip}): GPIO {p} is claimed and the collector touched it"
              for p in sorted(want) if touched >> p & 1]
    measured = {p for p, c in cls.items() if c in "FHLAXUN"}
    if {p for p in range(64) if touched >> p & 1} != measured:
        fails.append(f"{bid}: the pins touched are not exactly the pins measured")
    print(f"  {bid:<16} {chip:<9} {len(want):>2} claimed pins owned, {len(measured):>2} measured")


def main():
    fails = []
    boards = board_lines(fails)
    out = collect(boards)
    if len(out) != len(boards):
        fails.append(f"{len(boards)} boards in, {len(out)} answers out")
    for board, line in zip(boards, out):
        judge(board, line, fails)
    src = re.sub(r"/\*.*?\*/", "", (ROOT / "panel/main/panel_fp.c").read_text(), flags=re.S)
    fails += [f"panel_fp.c calls {w}...: the panel never sweeps decay or scans I2C"
              for w in ("decay", "i2c_", "bfp_add_i2c", "probe_") if re.search(rf"\b{w}", src)]
    for f in fails:
        print("  FAIL ", f)
    print(f"test_panel_fp: {len(boards)} boards, {'FAIL' if fails else 'ok'}")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
