#!/usr/bin/env python3
"""poolsweep - the LVGL pool a LumiLang document needs, per screen of the fleet's boards. @req CAP-1 @req MEA-1

    poolsweep.py run    [--out FILE] [--screens 240x240r,...] [--states] [--jobs N]   every corpus document at every screen
    poolsweep.py record ROWS [--head SHA]                                            benchmarks/pool-floor.json from the rows of `run`
    poolsweep.py check  [--rows N]                                                   the recorded tightest rows, measured again

The instrument is tools/wasmsim's render.wasm (pointers are four bytes, as on the boards) driven by wasmrun: the pool
figure is LVGL's own high water (`@@MEM max_used`) over the load, the build and the first draw of one document, drawn
whole-frame, the example's own state. The corpus is lumilang/examples, lumilang/*.lumi.json and plugin/plugins; the panel's
own layers (panel/main/screens/sys_*) are measured the same way and become the allowance a document's peak is given.
A screen is a board's panel as tools/fleetboards.py states it (size, density, round or not, mono).

@boundary Pool bytes of the 32-bit renderer: no Wi-Fi, no panel_display.c, no heap. Not a board's own high water.
"""
import argparse
import concurrent.futures
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path[:0] = [str(ROOT / "tools"), str(ROOT / "lumilang"), str(ROOT / "tools" / "wasmsim")]
import fleetboards  # noqa: E402
import libdoc  # noqa: E402

RECORD = ROOT / "benchmarks" / "pool-floor.json"
MEMORY = re.compile(r"^@@MEM (\{.*\})$", re.M)
LUMILANG = re.compile(r"^@@LUMILANG (\{.*\})$", re.M)
LAYERS = ("sys_settings", "sys_nav", "sys_gesture", "sys_console", "sys_fps")
# What ui_settings.c sends the sheet with every row present: an absent key hides its row, so no state is the smallest sheet.
SHEET_STATE = json.dumps(dict(network="home-wifi-5g", time="12:34 Wed 18 Nov", sntp="pool.ntp.org", update="checked 2 min ago",
                              image="0.7.2", set="launcher", store="https://store.example", control="mqtt connected",
                              navigation="gesture", bar=0, pill=0, fps="off", display_test=1, display_options=1,
                              sleep="after 5 min", checkin="every 30 min", level=80, light="auto"))
BEST = 5


def screen_name(width, height, shape, mono):
    return f"{width}x{height}{'r' if shape == 'round' else ''}{'m' if mono else ''}"


def screens():
    """{name: panel facts} for every distinct panel in boards/*.yml, with the boards that have it."""
    found = {}
    for board in fleetboards.profiles():
        name = screen_name(board["w"], board["h"], board["shape"], board["color"])
        entry = found.setdefault(name, dict(w=board["w"], h=board["h"], dpi=board["dpi"], shape=board["shape"],
                                            color=board["color"], boards=[]))
        entry["boards"].append(board["id"])
    return found


def corpus():
    examples = sorted(path for folder in (ROOT / "lumilang" / "examples").iterdir() if folder.is_dir()
                      for path in folder.glob("*.lumi.json"))
    return (examples + sorted((ROOT / "lumilang").glob("*.lumi.json")) + sorted((ROOT / "plugin" / "plugins").glob("*/*.lumi.json"))
            + sorted((ROOT / "panel" / "main" / "screens").glob("*.lumi.json")))


def states_of(document, every):
    """The state files a document is drawn with: its sequence, else its state; every one of them with --states."""
    folder = document.parent
    if folder.parent != ROOT / "lumilang" / "examples":
        return [None]
    own = [folder / f"{folder.name}.sequence.json", folder / f"{folder.name}.state.json"]
    chosen = sorted(folder.glob("*.state.json")) + sorted(folder.glob("*.sequence.json")) if every else [p for p in own if p.exists()][:1]
    return chosen or [None]


def state_text(document, state):
    """The state as the renderer reads it: JSON text, not a path. The sheet is drawn with every row."""
    if state:
        return Path(state).read_text()
    return SHEET_STATE if Path(document).name == "sys_settings.lumi.json" else None


def module():
    import wasmsim
    return wasmsim.build_module(), wasmsim.build_runner(), wasmsim.BUILD


def measure(tools, document, panel, state, scratch):
    """One document on one screen: its pool figures, or why it did not draw."""
    wasm, runner, build = tools
    command = [str(runner), "--dir", str(ROOT), "--dir", str(build), "--dir", str(scratch), "--", str(wasm), "--size",
               f"{panel['w']}x{panel['h']}", "--dpi", str(panel["dpi"]), "--shape", panel["shape"], "--no-tree", "--doc", str(document)]
    command += (["--color", panel["color"]] if panel["color"] else []) + (["--state", state_text(document, state)] if state_text(document, state) else [])
    done = subprocess.run(command, capture_output=True, text=True, errors="replace", timeout=600)
    memory = {m["tag"]: m for m in map(json.loads, MEMORY.findall(done.stdout))}
    if done.returncode not in (0, 3) or "drawn" not in memory:   # 3: the document was refused
        return None
    lumilang = [json.loads(f) for f in LUMILANG.findall(done.stdout)]
    return dict(boot=memory["boot"]["used"], peak=memory["drawn"]["max_used"], resident=memory["drawn"]["used"],
                heap_peak=lumilang[-1].get("heap_peak") if lumilang else None)


def run(arguments):
    tools, wanted = module(), (arguments.screens.split(",") if arguments.screens else None)
    panels = {name: panel for name, panel in screens().items() if not wanted or name in wanted}
    scratch = Path(tempfile.mkdtemp(prefix="poolsweep-"))
    lowered, jobs = {}, []
    for document in corpus():
        folder = scratch / str(len(lowered))
        folder.mkdir()
        lowered[document] = libdoc.resolved_path(document, folder)
        jobs += [(document, name, state) for name in panels for state in states_of(document, arguments.states)]
    with open(arguments.out, "w") as out, concurrent.futures.ThreadPoolExecutor(arguments.jobs) as pool:
        futures = {pool.submit(measure, tools, lowered[d], panels[n], s, scratch): (d, n, s) for d, n, s in jobs}
        for future in concurrent.futures.as_completed(futures):
            document, name, state = futures[future]
            row = future.result()
            out.write(json.dumps(dict(doc=str(document.relative_to(ROOT)), screen=name, state=state.name if state else None,
                                      **(row or dict(refused=True)))) + "\n")
    return 0


def layer_cost(rows, layer):
    """What one of the panel's layers holds above an idle pool: its tallest measured row, whichever state it was drawn with."""
    return max((r["peak"] - r["boot"] for r in rows if r["doc"].endswith(f"/{layer}.lumi.json")), default=0)


def record(arguments):
    rows = [json.loads(line) for line in Path(arguments.rows).read_text().splitlines()]
    panels, found = screens(), {}
    for name, panel in panels.items():
        own = [r for r in rows if r["screen"] == name and not r.get("refused") and not r["doc"].startswith(("panel/main/screens/", "lumilang/fixtures/"))]
        layers = [r for r in rows if r["screen"] == name and r["doc"].rsplit("/", 1)[-1][:-len(".lumi.json")] in LAYERS and not r.get("refused")]
        own.sort(key=lambda r: (-r["peak"], r["doc"], r["state"] or ""))
        worst = {}
        for r in own:
            worst.setdefault(r["doc"], r)
        found[name] = dict(boards=panel["boards"], documents=len(worst), rows=len(own), peak=own[0]["peak"],
                           allowance=sum(layer_cost(layers, layer) for layer in LAYERS),
                           tightest=[[r["peak"], r["doc"], r["state"]] for r in list(worst.values())[:BEST]])
    RECORD.write_text(json.dumps(dict(
        instrument="tools/wasmsim render.wasm (wasm32, LVGL max_used over load, build and first draw, whole-frame)",
        head=arguments.head, margin=dict(fraction=0.25, least=4096), granule=dict(psram=8192, internal=4096), screens=found),
        indent=1) + "\n")
    print(f"poolsweep: wrote {RECORD.relative_to(ROOT)}, {len(found)} screens")
    return 0


def verdict(recorded, measured):
    """`ok`: as recorded. `low`: the draw is under its record, so the floor holds more than it needs. FAIL: over it, or not drawn.
    Only a rise is a fault: this check runs on main alone (235 s, past a pull request's four minutes), so a saving that no pull
    request could measure must not turn main red. @req CI-52
    """
    if measured is None or measured > recorded:
        return "FAIL"
    return "ok  " if measured == recorded else "low "


def check(arguments):
    """The recorded tightest rows of each screen, measured again: a draw above its record says the floor is too low.
    The rows are independent, so they are measured --jobs at a time (one after another they took the whole 10-minute
    step on a busy runner); the monochrome screens, whose rows are the slow ones (440 s and 211 s of the 780 s the nine rows take one at a time in a tinylab,
    against 0 to 45 s for the colour rows), start first, and they are printed in the recorded order.
    """
    recorded, tools, bad, low = json.loads(RECORD.read_text()), module(), 0, 0
    panels, scratch = screens(), Path(tempfile.mkdtemp(prefix="poolcheck-"))
    rows = [(name, peak, document, state) for name, entry in recorded["screens"].items() for peak, document, state in entry["tightest"][:arguments.rows]]

    def again(index):
        name, _, document, state = rows[index]
        path, folder = ROOT / document, scratch / str(index)
        folder.mkdir()
        return measure(tools, libdoc.resolved_path(path, folder), panels[name], (path.parent / state) if state else None, scratch)

    first = sorted(range(len(rows)), key=lambda index: (not rows[index][0].endswith("m"), -rows[index][1]))   # a mono screen's name ends in m
    with concurrent.futures.ThreadPoolExecutor(arguments.jobs) as pool:
        done = dict(zip(first, pool.map(again, first)))
    for index, (name, peak, document, _state) in enumerate(rows):
        row = done[index]
        have = row["peak"] if row else None
        found = verdict(peak, have)
        bad += found == "FAIL"
        low += found == "low "
        print(f"{found} {name:9} {document.rsplit('/', 1)[-1]:34} recorded {peak:6} measured {have}")
    if low:
        print(f"{low} row(s) draw under their record: the floor is higher than it needs, which is safe; `run`, then `record`, lowers it")
    return int(bad > 0)


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    sub = parser.add_subparsers(dest="command", required=True)
    one = sub.add_parser("run")
    one.add_argument("--out", default="pool-rows.jsonl")
    one.add_argument("--screens")
    one.add_argument("--states", action="store_true")
    one.add_argument("--jobs", type=int, default=2)
    two = sub.add_parser("record")
    two.add_argument("rows")
    two.add_argument("--head", default="")
    three = sub.add_parser("check")
    three.add_argument("--rows", type=int, default=1)
    three.add_argument("--jobs", type=int, default=4)
    arguments = parser.parse_args()
    return dict(run=run, record=record, check=check)[arguments.command](arguments)


if __name__ == "__main__":
    sys.exit(main())
