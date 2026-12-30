#!/usr/bin/env python3
"""The panel's fingerprint never touches a pin its board configuration uses (HW-37).

For every board file, the setup line the flashing page sends (tools/boardsite.py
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
import boardgen  # noqa: E402
import firmware_headers  # noqa: E402
import boardsite  # noqa: E402

FP = ROOT / "components" / "board_fp"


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
    for key in ("sig", "data", "ispi", "tsda", "tscl", "trst", "tcs", "tmiso", "tsck", "tmosi"):
        m = re.search(rf"(?:^| ){key}=([-\d,]+)", setup)
        pins |= {int(v) for v in m.group(1).split(",")} if m else set()
    return {p for p in pins | holds if p >= 0}


def holds_of(b):
    """The holds' GPIOs, and those of the parts the board file names for the firmware: a `sda.scl` bus, an interrupt, a rail. @req DEV-67"""
    pins = {int(gpio) for hold in (b.get("hold") or {}).values() for gpio in re.findall(r"gpio:\s*(\d+)", str(hold))}
    for item in filter(None, boardgen.parts_text(b, in_firmware=True).split(",")):
        chip, bus, _, interrupt, *values = item.split(":")
        pins |= {int(pin) for pin in bus.split(".") if "." in bus} | ({int(interrupt)} if interrupt != "-" else set())
        pins |= {int(values[0])} if chip == "aht20" and int(values[0]) >= 0 else set()
    return pins


def board_lines(fails):
    """(id, chip, setup line, holds) for every board file in play."""
    boards = []
    for f in sorted((ROOT / "boards").glob("*.yml")):
        b = boardsite.read_board(f)
        if not b.get("id"):
            continue   # inert: not in play
        setup = boardsite.board_setup(b, unverified_ok=True) or dsi_setup(b)
        if setup:
            boards.append((b["id"], b["mcu"]["chip"], setup, holds_of(b)))
        else:
            fails.append(f"{b['id']}: no configuration this test can express - add its bus here")
    return boards


def collect(boards):
    firmware_headers.write(["panel"])
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "test_panel_fp"
        command = ["cc", "-Wall", "-Wextra", "-Werror", "-DCONFIG_PANEL_SENSOR_ON_BOARD=1", "-o", str(exe), str(ROOT / "panel/test/test_panel_fp.c"),
                   str(ROOT / "panel/main/panel_fp.c"), str(FP / "bfp_core.c"), str(ROOT / "components/board_io/board_io_power.c"), str(ROOT / "components/board_io/board_io_out.c"), str(ROOT / "components/board_io/board_io_part.c"),
                   f"-I{ROOT / 'panel/main'}", f"-I{ROOT / 'components/board_io/include'}", f"-I{ROOT / 'plugin/host/shim'}", f"-I{FP / 'include'}"]
        subprocess.run(command, check=True)
        return subprocess.run([str(exe)], input="".join(f"{c} {s}\n" for _, c, s, _ in boards),
                              capture_output=True, text=True, check=True).stdout.splitlines()


def judge(board, line, fails):
    board_id, chip, setup, holds = board
    answer = re.match(r"(\S+) touched=([0-9a-f]+) owned=([0-9a-f]+) u0=([01]) pins=(.*)$", line)
    if not answer or answer.group(1) != board_id:
        fails.append(f"{board_id}: unreadable answer {line!r}")
        return
    touched = int(answer.group(2), 16)
    classes = {int(pin): kind[0] for pin, kind in (pair.split("=") for pair in answer.group(5).split())}
    want = claimed(setup, holds)
    fails += [f"{board_id} ({chip}): GPIO {pin} is claimed and reported {classes.get(pin)!r}, not O"
              for pin in sorted(want) if classes.get(pin) not in ("O", "R")]
    fails += [f"{board_id} ({chip}): GPIO {pin} is claimed and the collector touched it"
              for pin in sorted(want) if touched >> pin & 1]
    uart0_used = answer.group(4) == "1"
    judge_uart0(board_id, chip, uart0_used, want, fails)
    measured = {pin for pin, kind in classes.items() if kind in "FHLAXUN"}
    if {pin for pin in range(64) if touched >> pin & 1} != measured:
        fails.append(f"{board_id}: the pins touched are not exactly the pins measured")
    print(f"  {board_id:<16} {chip:<9} {len(want):>2} claimed pins owned, {len(measured):>2} measured, UART0 pins {'used' if uart0_used else 'free'}")


def judge_uart0(board_id, chip, used, want, fails):
    """@req HW-131: on an S3 the console's pins are used exactly when the board's pins or holds include 43 or 44."""
    if chip == "ESP32-S3" and used != bool({43, 44} & want):
        fails.append(f"{board_id}: the UART0 pins 43/44 are {'used' if used else 'free'}, the board's pins say otherwise")


def main():
    fails = []
    boards = board_lines(fails)
    boards.append(("own_touch", "ESP32-S3", "id=own_touch sig=12,11,-1,10,13,-1,21 tcs=38 tmiso=43 tsck=17 tmosi=18", set()))   # @req HW-281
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
