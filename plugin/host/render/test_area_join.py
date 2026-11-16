#!/usr/bin/env python3
"""@req UI-127 - LumiLang's frame draws two dirty areas as one when the pixels their union adds cost less than the bands it saves.

    python3 plugin/host/render/test_area_join.py

Two 10x10 boxes 10 px apart in one band change together: their union adds 100 px and saves a band, so the frame draws
them apart at a slack of 0 (only areas that overlap join) and of 50, and as one area at 200, which leaves the pixels the
two left. Two full-width strips 100 lines apart never join: their union is eleven bands for two. The areas are the
frame's joined ones (`--inval`), in 10-line bands (`--partial --band-lines 10`), the slack host_render's `--join-slack`.
Then the boxes and the strips again at every slack panel_display.c can set (board_io_join_slack_px() for each bus, both
CPUs at 160 and 240 MHz, one draw buffer or two, and the QEMU panel's): the boxes join with the pixels the two left, the
strips never do.
"""
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from render_test_util import ROOT, clock_faces_render_binary, render_at  # noqa: E402
sys.path.insert(0, str(ROOT / "tools"))
from lumilangvalues import pick, read  # noqa: E402

W, H = 240, 160
LIT = pick(read("lit", eq=1), "lit")
CLASSES = {"tile": {"background-color": "surface-2", "width": 10, "height": 10},
           "strip": {"background-color": "surface-2", "width": "fill", "height": 5}, "lit": {"background-color": "accent"}}
BOXES = {"lumilang": 1, "id": "join_boxes", "classes": CLASSES,
         "root": {"type": "row", "width": "fill", "height": "fill", "padding": 20, "gap": 10, "children": [
             {"type": "box", "class": ["tile", LIT]}, {"type": "box", "class": ["tile", LIT]}]}}
STRIPS = {"lumilang": 1, "id": "join_strips", "classes": CLASSES,
          "root": {"type": "col", "width": "fill", "height": "fill", "gap": 95, "children": [
              {"type": "box", "class": ["strip", LIT]}, {"type": "box", "class": ["strip", LIT]}]}}


def patch_frames(exe, doc, slack):
    """The patch's frames: the joined areas they drew, the pixels those cover, and the panel's hash after the last."""
    result = render_at(exe, doc, W, H, ["--partial", "--band-lines", "10", "--join-slack", str(slack), "--state", '{"lit":0}',
                                        "--again-state", '{"lit":1}', "--phases", "2", "--inval"])
    frames = [json.loads(line) for line in re.findall(r"^@@INV (\{.*\})$", result.stderr, re.M)]
    frames = [frame for frame in frames if frame["phase"] == 2]
    return sum(frame["areas"] for frame in frames), sum(frame["area_px"] for frame in frames), frames[-1]["fb"] if frames else None


SLACKS_C = r"""
#include <stdio.h>
#include "board_io_flush_cost.h"
int main(void)
{
    static const struct { board_io_flush_bus_t bus; int lines; } buses[] = {
        { BOARD_IO_FLUSH_VIRTUAL, 0 }, { BOARD_IO_FLUSH_SPI, 1 }, { BOARD_IO_FLUSH_QSPI, 4 }, { BOARD_IO_FLUSH_I80, 8 },
        { BOARD_IO_FLUSH_I80, 16 }, { BOARD_IO_FLUSH_RGB, 16 }, { BOARD_IO_FLUSH_DSI, 2 } };
    for (unsigned bus = 0; bus < sizeof buses / sizeof buses[0]; bus++)
        for (int cpu = 0; cpu < 2; cpu++)
            for (int mhz = 160; mhz <= 240; mhz += 80)
                for (int overlapped = 0; overlapped < 2; overlapped++)
                    printf("%u\n", (unsigned) board_io_join_slack_px(&(board_io_flush_board_t) {
                        .bus = buses[bus].bus, .data_lines = buses[bus].lines, .cpu = (board_io_cpu_t) cpu, .cpu_mhz = mhz,
                        .overlapped = overlapped }));
    return 0;
}
"""


def board_slacks(directory):
    """Every slack board_io_join_slack_px() gives a panel, each once."""
    source, program = Path(directory) / "slacks.c", Path(directory) / "slacks"
    source.write_text(SLACKS_C)
    board_io = ROOT / "components" / "board_io"
    subprocess.run(["cc", "-o", str(program), str(source), str(board_io / "board_io_flush_cost.c"), "-I", str(board_io / "include")],
                   check=True)
    return sorted({int(line) for line in subprocess.run([str(program)], capture_output=True, text=True, check=True).stdout.split()})


def main():
    exe = clock_faces_render_binary(ROOT, f"{W}x{H}")
    failures = 0
    with tempfile.TemporaryDirectory() as directory:
        boxes, strips = Path(directory) / "boxes.lumi.json", Path(directory) / "strips.lumi.json"
        boxes.write_text(json.dumps(BOXES))
        strips.write_text(json.dumps(STRIPS))
        apart, joined = patch_frames(exe, boxes, 0), patch_frames(exe, boxes, 200)
        cases = [(apart[0] == 2 and apart[1] == 200, f"at slack 0 two boxes apart are drawn apart: {apart[0]} areas, {apart[1]} px"),
                 (patch_frames(exe, boxes, 50)[0] == 2, "at slack 50 the 100 px their union adds keep them apart"),
                 (joined[0] == 1 and joined[1] == 300, f"at slack 200 the two boxes are drawn as one area: {joined[0]} areas, {joined[1]} px"),
                 (joined[2] is not None and joined[2] == apart[2], "the joined area leaves the pixels the two did"),
                 (patch_frames(exe, strips, 100000)[0] == 2, "two strips whose union is eleven bands never join")]
        slacks = board_slacks(directory)
        boards = [(slack, patch_frames(exe, boxes, slack), patch_frames(exe, strips, slack)[0]) for slack in slacks]
        cases.append((len(slacks) > 1 and all(box_frames[0] == (1 if slack > 100 else 2) and box_frames[2] == apart[2]
                                              and kept_strips == 2 for slack, box_frames, kept_strips in boards),
                      f"at each board's slack ({', '.join(str(slack) for slack in slacks)}) the boxes join, leaving the pixels "
                      "the two did, and the strips do not"))
        for ok, label in cases:
            print(f"{'ok  ' if ok else 'FAIL'} {label}")
            failures += not ok
    print(f"{len(cases)} case(s), {failures} failure(s)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
