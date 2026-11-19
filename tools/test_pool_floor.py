#!/usr/bin/env python3
"""Every image class's LVGL pool holds the corpus's tightest draw on its boards' screens, with headroom. @req CAP-1 @req HW-32 @req HW-55

    python3 tools/test_pool_floor.py [--live] [--mutants]

benchmarks/pool-floor.json holds, per screen, the corpus peak of LVGL's pool (tools/poolsweep.py: the 32-bit renderer's
high water) and the allowance for the panel's own layers. A board's floor is that peak plus the allowance plus the larger
of a quarter of the two and 4 KiB, rounded up to the granule (8 KiB for a pool in PSRAM, 4 KiB for one in internal RAM).
The pool a board runs is read as the image is configured (tools/fleetboards.py: the sdkconfig fragments and
lv_pool_alloc.c's fallback), so a fragment cut below the floor fails here, naming the board, the screen and the document.

  --mutants  each tier's pool set one granule under its floor, in a copy of the fragments, must fail naming that tier;
             the floor itself must pass; the copy is the only thing written
  --live     the tightest documents drawn through lumilang/render_harness at the board's pool and at 96 KB must be the
             same picture: a circle mask the pool could not hold is skipped (patch 0007) and the pixels differ
"""
import argparse
import hashlib
import json
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "lumilang"))
import fleetboards  # noqa: E402
import poolsweep  # noqa: E402

RECORD = ROOT / "benchmarks" / "pool-floor.json"
RENDERERS = [ROOT / "lumilang" / "render_harness" / "build" / name for name in ("render_harness", "render_harness-san")]
REFERENCE_POOL = 98304
HOST_RATIO = 1.231      # lv_host_pool.h: HOST_POOL_BYTES(board) = (board - 5896) * 1.231 + 9448
HOST_ABOVE_BOARD = 340  # what a record renderer's resident pool is over a board's: 1,600 B on the 64-bit host, 1,260 B on wasm32


def roundup(value, granule):
    return -(-value // granule) * granule


def floor_of(entry, record, in_psram):
    """(floor in bytes, headroom) of a screen: its peak and the panel's layers, headroom, rounded up."""
    need = entry["peak"] + entry["allowance"]
    headroom = max(int(need * record["margin"]["fraction"] + 0.999), record["margin"]["least"])
    return roundup(need + headroom, record["granule"]["psram" if in_psram else "internal"]), headroom


def in_psram(board):
    return board["psram"] and bool(fleetboards.targets()[board["image_class"]].get("psram_bytes"))


def tiers():
    """{tier name: [board profiles]}: boards are alike when their image class and where the pool lives are."""
    found = {}
    for board in fleetboards.profiles():
        where = "psram" if in_psram(board) else "internal"
        found.setdefault(f"{board['image_class']} ({where})", []).append(board)
    return found


def screen_of(board):
    shape = "r" if board["shape"] == "round" else ""
    return f"{board['w']}x{board['h']}{shape}{'m' if board['color'] else ''}"


def judge(record):
    """The boards whose pool is under their floor, each as a sentence naming what binds."""
    failures = []
    for board in fleetboards.profiles():
        entry = record["screens"][screen_of(board)]
        floor, headroom = floor_of(entry, record, in_psram(board))
        if board["pool"] < floor:
            peak, document, state = entry["tightest"][0]
            failures.append(f"{board['id']} ({board['image_class']}): LVGL pool {board['pool']} B is under its floor {floor} B: "
                            f"{document.rsplit('/', 1)[-1]} [{state}] peaks at {peak} B on {screen_of(board)}, panel layers {entry['allowance']} B, "
                            f"headroom {headroom} B")
    return failures


def reset_fleetboards():
    for function in (fleetboards.targets, fleetboards.internal_pool, fleetboards.pool_of_class, fleetboards._profiles):
        function.cache_clear()


def with_pools(settings, action):
    """`action()` with the fragments of a copy of panel/ and lv_pool_alloc.c carrying `settings` {class or 'fallback': bytes}."""
    original_root = fleetboards.ROOT
    with tempfile.TemporaryDirectory() as scratch:
        copy = Path(scratch)
        shutil.copytree(ROOT / "panel", copy / "panel", ignore=shutil.ignore_patterns("managed_components", "sets", "build*", "test", ".sim"),
                        symlinks=True)
        shutil.copytree(ROOT / "boards", copy / "boards")
        shutil.copytree(ROOT / "plugin", copy / "plugin", ignore=shutil.ignore_patterns("host", "plugins", "build*"), symlinks=True)
        shutil.copytree(ROOT / "lumilang" / "include", copy / "lumilang" / "include")
        for name, size in settings.items():
            if name == "fallback":
                path = copy / "panel" / "main" / "lvhook" / "lv_pool_alloc.c"
                path.write_text(re.sub(r"^(#define INTERNAL_POOL_BYTES )\d+", rf"\g<1>{size}", path.read_text(), flags=re.M))
                continue
            setting = [copy / "panel" / fragment for fragment in fragments_of(name)
                       if (copy / "panel" / fragment).exists() and re.search(r"^CONFIG_LV_MEM_SIZE=\d+$", (copy / "panel" / fragment).read_text(), re.M)]
            setting[-1].write_text(re.sub(r"^CONFIG_LV_MEM_SIZE=\d+$", f"CONFIG_LV_MEM_SIZE={size}", setting[-1].read_text(), flags=re.M))
        fleetboards.ROOT = copy
        reset_fleetboards()
        try:
            return action()
        finally:
            fleetboards.ROOT = original_root
            reset_fleetboards()


def fragments_of(image_class):
    target = fleetboards.targets()[image_class]
    return ["sdkconfig.defaults", *target["fragments"]] if target.get("fragments") else ["sdkconfig.defaults", f"sdkconfig.defaults.{target['chip']}"]


def mutate_tier(record, tier, boards):
    """One tier at its floor passes and one granule under it fails naming a board of it. Returns the failures."""
    image_class, psram = boards[0]["image_class"], in_psram(boards[0])
    floor = max(floor_of(record["screens"][screen_of(board)], record, psram)[0] for board in boards)
    knob = image_class if psram or not fleetboards.targets()[image_class].get("psram_bytes") else "fallback"
    bad = 0
    for size, want_fail in ((floor, False), (floor - record["granule"]["psram" if psram else "internal"], True)):
        got = with_pools({knob: size}, lambda: judge(record))
        named = [line for line in got if any(board["id"] in line for board in boards)]
        ok = bool(named) if want_fail else not named
        bad += not ok
        print(f"{'ok  ' if ok else 'FAIL'} mutant {tier}: pool {size} B ({'under its floor' if want_fail else 'at its floor'}) "
              f"{'refused: ' + named[0][:170] if named else 'accepted'}")
    return bad


def mutate_verdict():
    """poolsweep's check against its record: a draw above it, or none, fails; at it or under it does not. Returns the failures."""
    wanted = {"a draw one byte above its record": ((1000, 1001), "FAIL"), "a document that no longer draws": ((1000, None), "FAIL"),
              "a draw as recorded": ((1000, 1000), "ok  "), "a draw 41,184 B under its record (espresso, the bar ramp's saving)": ((49540, 8356), "low ")}
    bad = 0
    for what, (figures, want) in wanted.items():
        got = poolsweep.verdict(*figures)
        bad += got != want
        print(f"{'ok  ' if got == want else 'FAIL'} mutant poolsweep check: {what} is {got.strip()}, wanted {want.strip()}")
    return bad


def mutants(record):
    """Each tier cut one granule under its floor fails naming a board of it; at its floor it passes. Returns the failures."""
    bad = mutate_verdict() + sum(mutate_tier(record, tier, boards) for tier, boards in tiers().items())
    if any(path.exists() for path in RENDERERS):   # the live draw can see an exhausted pool: the Tab5 at 24 KiB
        wrong, count = live(record, pools={"m5stack-tab5": 24576}, boards_wanted={"m5stack-tab5"}, quiet=True)
        bad += not (count and wrong == count)
        print(f"{'ok  ' if count and wrong == count else 'FAIL'} mutant live draw: the Tab5 at a 24,576 B pool differs on {wrong} of {count} documents")
    return bad


def host_pool_argument(board_pool):
    """render_harness's --pool for a host whose pool is a board's plus the 340 B its structures are larger by. lv_host_pool.h
    would give it 7.8 KB and 23 % more: its constants are the object engine's, a box's 9,448 B, where a record keeps 1.6 KB."""
    return round((board_pool + HOST_ABOVE_BOARD - 9448) / HOST_RATIO + 5896)


def render(binary, document, board, pool, scratch, state):
    key = hashlib.sha1(f"{document}{board['id']}{pool}".encode()).hexdigest()[:10]
    out = scratch / f"{key}.png"
    command = [str(binary), "--doc", str(document), "--size", f"{board['w']}x{board['h']}", "--dpi", str(board["dpi"]), "--shape", board["shape"],
               "--pool", str(pool), "--out", str(out), "--verdict"] + (["--color", board["color"]] if board["color"] else []) \
        + (["--state", str(state)] if state else [])
    done = subprocess.run(command, capture_output=True, text=True, errors="replace", timeout=300)
    return (hashlib.sha1(out.read_bytes()).hexdigest() if out.exists() else None), done.returncode


def live(record, pools=None, boards_wanted=None, quiet=False):
    """The tightest documents of each board, drawn at its pool and at 96 KB: the pictures must be one. Returns (bad, count)."""
    binary = next((path for path in RENDERERS if path.exists()), None)
    if not binary:
        print("test_pool_floor: --live needs python3 lumilang/render_harness/build.py; skipped")
        return 0, 0
    sys.path.insert(0, str(ROOT / "lumilang"))
    import libdoc
    bad = count = 0
    with tempfile.TemporaryDirectory() as scratch_name:
        scratch = Path(scratch_name)
        for board in fleetboards.profiles():
            if boards_wanted and board["id"] not in boards_wanted:
                continue
            for _, document, state in record["screens"][screen_of(board)]["tightest"][:2]:
                path = ROOT / document
                sent = libdoc.resolved_path(path, scratch)
                held = (pools or {}).get(board["id"], board["pool"])
                mine, code = render(binary, sent, board, host_pool_argument(held), scratch, (path.parent / state) if state else None)
                full, _ = render(binary, sent, board, REFERENCE_POOL, scratch, (path.parent / state) if state else None)
                count += 1
                if mine is None or mine != full or code not in (0, 3):
                    bad += 1
                    quiet or print(f"FAIL {board['id']}: {path.name} [{state}] at a {held} B pool is not the picture at 96 KB "
                          f"(exit {code}): a circle mask the pool could not hold was skipped")
    return bad, count


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--live", action="store_true")
    parser.add_argument("--mutants", action="store_true")
    arguments = parser.parse_args()
    record = json.loads(RECORD.read_text())
    failures = judge(record)
    for line in failures:
        print(f"FAIL {line}")
    boards = fleetboards.profiles()
    print(f"test_pool_floor: {len(boards)} boards, {len(failures)} under their floor; pools "
          + ", ".join(f"{tier}: {boards_[0]['pool']}" for tier, boards_ in tiers().items()))
    bad = len(failures)
    if arguments.mutants:
        bad += mutants(record)
    if arguments.live:
        wrong, count = live(record)
        bad += wrong
        print(f"test_pool_floor: {count} live draws, {wrong} differ")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
