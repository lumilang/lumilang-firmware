#!/usr/bin/env python3
"""The emulator's own press and gate switch are in no board image.

    python3 panel/test/test_bench_press_out.py --board ELF [--board ELF ...] [--bench ELF]

The bench verbs FINGER and HANDGATE (sim_control.c) let an emulator test enter a press where a touch controller's sample enters,
and switch the hand rule on. A board image that carried either would be a way round the rule, so each `--board` image must hold
none of their names; the `--bench` image (an emulator build) must hold all, or this test looks at nothing. The source half: the
one call in ctrl_channel.c stands inside `#if PANEL_SIM`, and sim_control.c is linked only under it.

@req SEC-63
"""
import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
NAMES = [b"sim_finger_read", b"@@OK FINGER", b"@@FINGEREND", b"HANDGATE", b"@@OK TESTCA", b"@@OK TIMESERVER"]


def source_failures():
    fails = []
    channel = (ROOT / "panel" / "main" / "ctrl_channel.c").read_text()
    for found in re.finditer(r"sim_finger_read", channel):
        before = channel[:found.start()]
        if before.rfind("#if PANEL_SIM") <= before.rfind("#endif"):
            fails.append("ctrl_channel.c calls sim_finger_read outside #if PANEL_SIM")
    cmake = (ROOT / "panel" / "main" / "CMakeLists.txt").read_text()
    for line in cmake.splitlines():
        if "sim_control.c" in line and "PANEL_SIM" not in cmake[:cmake.index(line)].rsplit("if(", 1)[-1]:
            fails.append("sim_control.c is added to the sources outside an if(PANEL_SIM) block")
    return fails


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--board", action="append", default=[])
    parser.add_argument("--bench")
    args = parser.parse_args()
    fails = source_failures()
    if not args.board:
        fails.append("no board image given: this test looks at nothing")
    for image in args.board:
        data = Path(image).read_bytes()
        fails += [f"{image}: carries {name.decode()}" for name in NAMES if name in data]
    if args.bench:
        data = Path(args.bench).read_bytes()
        fails += [f"{args.bench}: an emulator image without {name.decode()}: this test looks at nothing" for name in NAMES if name not in data]
    for fail in fails:
        print("FAIL", fail)
    print(f"test_bench_press_out: {len(args.board)} board image(s), {1 if args.bench else 0} bench image, {len(fails)} failures")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
