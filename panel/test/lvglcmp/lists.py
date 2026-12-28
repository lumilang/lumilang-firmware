#!/usr/bin/env python3
"""lists.py - a long list on LumiLang against LVGL's own ways to show one, at 50 to 1,000 rows.

    python3 panel/test/lvglcmp/lists.py <bindir> [--rows 50,200,500,1000] [--kinds text,rich] [--speed 16] [--json OUT]

Arms, each the same rows drawn the same (widget_screens.h):
  lumilang  an `each` over the state's items: only the rows on screen are built; it keeps 64 rows and drops the rest
  lvgl      every row an object: one lv_label for a text row, for a rich row an image, two labels and an lv_switch
  table     LVGL's lv_table, which draws its cells without an object each: text rows only, it holds no icon or switch

Per arm and length: build Ir (callgrind, bench_build), RAM after the build (the arm's own heap plus LVGL's pool), and a
steady drag through the pointer, `--speed` px a 33 ms frame, from the middle of the list: Ir per frame (each frame its
own callgrind dump), the worst frame, and the frames on which a new row comes into view. The harness's flush_cb (the
copy into the test framebuffer) is taken off every frame. Pixels: a still frame at the middle, each LVGL arm against
LumiLang. A crash or refusal is the result for that arm and length, reported, not worked around.

Host tier, x86-64, LVGL at the target's CONFIG_LV_* block with lv_list, lv_table and lv_switch on, -Os: Ir are not
Xtensa instructions, and 64-bit pointers make LVGL's objects larger than on a chip.
"""
import argparse, glob, json, os, re, subprocess, tempfile
from pathlib import Path

import suite

HEIGHT = {"text": 48, "rich": 64}
LUMILANG_ROWS = 64   # LUMILANG_EACH_LIMIT_MAX: a longer list is cut, so its figures are a limit, not a cost
GAP = 2
SCREEN_HEIGHT = 320
FRAMES = 14
SCREENS = {("lumilang", "text"): "list-text", ("lumilang", "rich"): "list-rich", ("lvgl", "text"): "list-text",
           ("lvgl", "rich"): "list-rich", ("table", "text"): "table-text"}


def binary(bindir, arm):
    return str(Path(bindir) / ("cmp.lumilang.os" if arm == "lumilang" else "cmp.lvgl.os"))


def tagged(out, tag, name):
    rows = [json.loads(line.split(" ", 1)[1]) for line in out.splitlines() if line.startswith(f"@@{tag} ")]
    return next((row for row in rows if row.get("tag") == name), None) if name else rows


def middle(kind, rows):
    return max(0, (rows * (HEIGHT[kind] + GAP) - GAP - SCREEN_HEIGHT) // 2)


def argv(bindir, arm, kind, rows, op, extra=()):
    return [binary(bindir, arm), "--screen", SCREENS[arm, kind], "--n", str(rows), "--op", op, *extra]


def gesture(speed):
    travel = speed * FRAMES
    return ["--touch-before", "down 200 290;move 200 270 2", "--touch", f"move 200 {270 - travel} {FRAMES}"]


def flush_ir(profile):
    ann = subprocess.run(["callgrind_annotate", "--inclusive=yes", "--threshold=100", profile],
                         capture_output=True, text=True, check=True).stdout
    found = re.search(r"^\s*([\d,]+) .*:flush_cb \[", ann, re.M)
    return int(found.group(1).replace(",", "")) if found else 0


def total_ir(profile):
    found = re.search(r"^(?:summary|totals): (\d+)", Path(profile).read_text(), re.M)
    return int(found.group(1)) if found else 0


def build_figures(bindir, arm, kind, rows, scratch):
    run = subprocess.run(argv(bindir, arm, kind, rows, "build"), capture_output=True, text=True,
                         env=dict(os.environ, LVGLCMP_PEAK="1"))
    if run.returncode or "@@REFUSED" in run.stdout:
        tail = (run.stderr.strip().splitlines() or [f"exit {run.returncode}"])[-1]
        return {"failed": "refused" if "@@REFUSED" in run.stdout else f"exit {run.returncode}: {tail[:120]}"}
    ram, pool = tagged(run.stdout, "RAM", "built"), tagged(run.stdout, "POOL", "built")
    profile = f"{scratch}/build.cg"
    subprocess.run(["valgrind", "--tool=callgrind", "--toggle-collect=bench_build", f"--callgrind-out-file={profile}", "--quiet"]
                   + argv(bindir, arm, kind, rows, "build"), capture_output=True, check=True)
    nodes = re.search(r'@@NODES \{"nodes":(\d+)', run.stdout)
    both = suite.together(suite.at(run.stdout, "BOTH")[:])
    return {"build_ir": total_ir(profile), "held": both.get("held"), "peak": both.get("peak"), "heap": ram["live"], "pool": pool["used"], "ram": ram["live"] + pool["used"],
            "pool_max": max(p["max_used"] for p in tagged(run.stdout, "POOL", None)), "nodes": int(nodes.group(1)) if nodes else None}


def fling_figures(bindir, arm, kind, rows, speed, scratch):
    at = middle(kind, rows)
    for old in glob.glob(f"{scratch}/fling.cg*"):
        os.remove(old)
    profile = f"{scratch}/fling.cg"
    run = subprocess.run(["valgrind", "--tool=callgrind", "--toggle-collect=bench_fling_frame", "--dump-after=bench_fling_frame",
                          f"--callgrind-out-file={profile}", "--quiet"]
                         + argv(bindir, arm, kind, rows, "fling", ["--scroll", str(at)] + gesture(speed)),
                         capture_output=True, text=True)
    frames = tagged(run.stdout, "FRAME", None)
    dumps = sorted(glob.glob(f"{profile}.*"), key=lambda path: int(path.rsplit(".", 1)[1]))
    if run.returncode or len(dumps) < len(frames) or not frames:
        return {"fling_failed": f"exit {run.returncode}, {len(dumps)} dumps for {len(frames)} frames"}
    per_frame = [total_ir(path) - flush_ir(path) for path in dumps[:len(frames)]]
    pitch, offsets = HEIGHT[kind] + GAP, [frame["offset"] for frame in frames]
    before = [at] + offsets[:-1]
    shown = lambda offset: (offset // pitch, (offset + SCREEN_HEIGHT - 1) // pitch)
    new_row = [shown(now) != shown(was) for now, was in zip(offsets, before)]
    reaching = [ir for ir, new in zip(per_frame, new_row) if new]
    others = [ir for ir, new in zip(per_frame, new_row) if not new]
    return {"start": at, "moved_px": offsets[-1] - offsets[0], "frame_ir": sum(per_frame) // len(per_frame), "worst_ir": max(per_frame),
            "new_row_ir": sum(reaching) // len(reaching) if reaching else None, "new_rows": len(reaching),
            "plain_ir": sum(others) // len(others) if others else None, "per_frame": per_frame}


def still(bindir, arm, kind, rows, scratch):
    framebuffer = f"{scratch}/{arm}.fb"
    run = subprocess.run(argv(bindir, arm, kind, rows, "fling", ["--scroll", str(middle(kind, rows)), "--fb", framebuffer]),
                         capture_output=True, text=True)
    return Path(framebuffer).read_bytes() if not run.returncode and Path(framebuffer).exists() else None


def differ(first, second, lane_from=465, width=480):
    if first is None or second is None:
        return None
    pixels = [index // 3 for index in range(0, len(first), 3) if first[index:index + 3] != second[index:index + 3]]
    return {"px": len(pixels), "outside_scrollbar": sum(1 for pixel in pixels if pixel % width < lane_from)}


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("bindir")
    parser.add_argument("--rows", default="50,200,500,1000")
    parser.add_argument("--kinds", default="text,rich")
    parser.add_argument("--arms", default="lumilang,lvgl,table")
    parser.add_argument("--speed", type=int, default=16, help="px a 33 ms frame (16 = 485 px/s)")
    parser.add_argument("--json")
    options = parser.parse_args()
    results = []
    with tempfile.TemporaryDirectory() as scratch:
        for kind in options.kinds.split(","):
            for rows in map(int, options.rows.split(",")):
                pictures = {}
                for arm in options.arms.split(","):
                    if (arm, kind) not in SCREENS:
                        continue
                    row = {"kind": kind, "rows": rows, "arm": arm}
                    if arm == "lumilang" and rows > LUMILANG_ROWS:
                        row["note"] = f"cut to {LUMILANG_ROWS} rows"
                    row.update(build_figures(options.bindir, arm, kind, rows, scratch))
                    if "failed" not in row:
                        row.update(fling_figures(options.bindir, arm, kind, rows, options.speed, scratch))
                        pictures[arm] = still(options.bindir, arm, kind, rows, scratch)
                    if arm != "lumilang" and "lumilang" in pictures:
                        row["pixels"] = differ(pictures["lumilang"], pictures.get(arm))
                    results.append(row)
                    print(json.dumps({key: value for key, value in row.items() if key != "per_frame"}), flush=True)
    if options.json:
        Path(options.json).write_text(json.dumps(results, indent=1))


if __name__ == "__main__":
    main()
