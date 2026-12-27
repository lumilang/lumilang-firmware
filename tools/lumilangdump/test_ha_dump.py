#!/usr/bin/env python3
"""UI-65's judgements over the HA library: every ha_widgets page on every board, in each state, at rest and mid-motion.

    python3 tools/lumilangdump/test_ha_dump.py [--list] [--page NAME] [--board WxH] [--jobs N] [--records]

Each gallery page (lumilang/examples/ha_widgets*) is resolved against lumilang/lib
(lumilanglib) and dumped by render_harness-lumilangdump on the five TOUCH.md 13
boards: the three rect panels this project targets and the two rounds. It
runs in three states - the page's own, the same with every 0/1 flipped (on
and off, armed and not), and every tap target held down - and at two ticks,
settled (1000 ms) and mid-motion (250 ms). A node may not be `clip`, `off`
(outside a scrollable parent, lumilangdump's rule) or `starved`, nor show a
`glyph_gap`, nor draw through a layer past lumilangcheck's `layer_bytes`
(#1173); every render finishes within 30 s (a hang is a finding); and on
every board, the rounds included (look.md 11), each tap target - an emit, a
set, a nav or a drag - is the finger's for 6.5 mm (TOUCH.md 1): lumilang grows a
smaller one's grab to 6.5 mm, so a grown grab may not share another target's.
A layer and a grab control prove each judgement can see what it judges.
Prints the counts per board and judgement, and every finding with --list.
@req UI-65 @req UI-66
"""
import argparse
import json
import subprocess
import sys
import tempfile
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from os import cpu_count
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
sys.path[:0] = [str(ROOT / "lumilang" / "render_harness"), str(ROOT / "lumilang")]
import build  # noqa: E402
import libdoc  # noqa: E402
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from lumilangvalues import calc  # noqa: E402

BOARDS = (("320x240", 167, "rect"), ("480x320", 165, "rect"), ("800x480", 133, "rect"),
          ("240x240", 188, "round"), ("466x466", 461, "round"))
JUDGEMENTS = ("clip", "off", "starved", "glyph_gap")
TICKS = (1000, 250)
GRAB_MM = 6.5
# lumilangcheck's motion.json: the most a look's layer may take of the 96 KB pool beside a page's widgets
LAYER_BYTES = json.loads((ROOT / "lumilang-tools/packages/lumilangcheck/motion.json").read_text())["while"]["budget"]["colour"]["layer_bytes"]
RENDER_S = 30   # one render's limit: a render past it is a finding (a hang), not a stalled run


class Refused(Exception):
    """render_harness hung or failed on one page, board and state: itself a finding."""


def harness(records=None):
    """render_harness with lumilangdump linked in, built if it is stale; `records` 1: the records-only build (UI-157)."""
    build.main(extra_srcs=[HERE / "lumilangdump.c"], variant="-lumilangdump", records=records)
    return build.BUILD / ("render_harness-lumilangdump" + ("-records1" if records else ""))


def flipped(st):
    """`st` with every 0 and 1 swapped: on is off, armed is disarmed."""
    if isinstance(st, dict):
        return {k: flipped(v) for k, v in st.items()}
    if isinstance(st, list):
        return [flipped(v) for v in st]
    return 1 - st if st in (0, 1) and not isinstance(st, bool) else st


def pages(tmp):
    """(name, resolved document, state) for every HA gallery page."""
    out = []
    (tmp / "lib").mkdir(exist_ok=True)
    for d in sorted((ROOT / "lumilang" / "examples").glob("ha_widgets*")):
        doc = d / f"{d.name}.lumi.json"
        side = d / f"{d.name}.state.json"
        if doc.exists():
            out.append((d.name, libdoc.resolved_path(doc, tmp / "lib"), json.loads(side.read_text()) if side.exists() else {}))
    return out


def dump(exe, doc, board, state, tick, tmp, press=None):
    """One render's dump, in its own directory; a hang or a refusal raised as a finding."""
    size, dpi, shape = board
    tmp = Path(tempfile.mkdtemp(dir=tmp))
    st = tmp / "state.json"
    st.write_text(json.dumps(state))
    out = tmp / "d.json"
    argv = [str(exe), "--doc", str(doc), "--size", size, "--dpi", str(dpi), "--shape", shape, "--state", str(st),
            "--tick", str(tick), "--out", str(tmp / "r.png"), "--dump", str(out)]
    if press:
        argv += ["--press", ",".join(press)]
    try:
        done = subprocess.run(argv, capture_output=True, timeout=RENDER_S)
    except subprocess.TimeoutExpired:
        raise Refused("hang", f"no frame in {RENDER_S} s") from None
    if done.returncode:
        raise Refused("refused", done.stderr.decode(errors="replace").strip()[-160:])
    return json.loads(out.read_text())["nodes"]


def tappable(n):
    """A tap target: an id'd node that takes a finger - an emit, a `set`, a `nav` or a drag - not a scrolling container."""
    return bool(n.get("clickable") and n.get("enabled", True) and n.get("name") and not n.get("scroll"))


def overlaps(a, b):
    return a[0] < b[0] + b[2] and b[0] < a[0] + a[2] and a[1] < b[1] + b[3] and b[1] < a[1] + a[3]


def grab_findings(nodes, floor):
    """A target under 6.5 mm is grown to it (zone.pad), but only a grab no other target's grab shares is the finger's."""
    targets = [n for n in nodes if tappable(n) and n.get("grab")]
    found = []
    for n in targets:
        g = n["grab"]
        if min(g[2], g[3]) < floor - 0.5:
            found.append((n["name"], "grab", f"{min(g[2], g[3])} px < {floor:.0f} px"))
        elif min(n["w"], n["h"]) < floor - 0.5:
            shared = [m["name"] for m in targets if m is not n and overlaps(g, m["grab"])]
            if shared:
                found.append((n["name"], "grab", f"{min(n['w'], n['h'])} px grown to {floor:.0f} px into {shared[0]}'s"))
    return found


def judge(nodes, board):
    """Every finding in one dump: (node, judgement, detail)."""
    size, dpi, shape = board
    found = []
    for i, n in enumerate(nodes):
        name = n.get("name") or f"#{i}:{n.get('type')}"
        found += [(name, j, n[j]) for j in JUDGEMENTS if n.get(j)]
        if n.get("layer_bytes", 0) > LAYER_BYTES:
            found.append((name, "layer", f"{n['layer_bytes'] // 1024} KB > {LAYER_BYTES // 1024} KB"))
    return found + grab_findings(nodes, GRAB_MM * dpi / 25.4)


def controls_seen(exe, tmp):
    """The controls: an 18 mm box held scaled reads a layer past the budget (a whole tile's no longer does: the pool
    guard draws it untransformed, #1174), and 3 mm targets packed in a row
    - each grown to 6.5 mm into its neighbours' - a shared grab."""
    tiny = lambda i: {"type": "box", "id": f"tiny{i}", "width": "3mm", "height": "3mm", "on": {"tap": {"set": {"x": i}}},
                      "style": {"background-color": "surface-2"}}
    doc = tmp / "control.lumi.json"
    doc.write_text(json.dumps({"lumilang": 1, "id": "ctl", "root": {"type": "col", "padding": "2mm", "children": [
        {"type": "box", "id": "big", "width": "18mm", "height": "12mm", "style": {"background-color": "surface-2"},
         "while": [{"state": calc("1"), "scale": 96}]},
        {"type": "row", "gap": 0, "children": [tiny(i) for i in range(4)]}]}}))
    found = [f[:2] for f in judge(dump(exe, doc, BOARDS[0], {"x": 0}, 1000, tmp), BOARDS[0])]
    return {"layer": ("big", "layer") in found, "grab": ("tiny1", "grab") in found}


def page_jobs(exe, tmp, name, doc, state, board):
    """One page on one board: its resting dump judged, then each state and tick as its own job."""
    try:
        rest = dump(exe, doc, board, state, 1000, tmp)
    except Refused as e:
        return [(name, board[0], "state", 1000, "(render)", *e.args)], []
    ids = sorted({n["name"] for n in rest if tappable(n)})
    done = [(name, board[0], "state", 1000, *f) for f in judge(rest, board)]
    jobs = [(name, board[0], label, tick, doc, board, st, press)
            for label, st, press in (("state", state, None), ("flipped", flipped(state), None), ("pressed", state, ids))
            for tick in TICKS if (label, tick) != ("state", 1000)]
    return done, jobs


def run_job(exe, tmp, job):
    name, b, label, tick, doc, board, st, press = job
    try:
        return [(name, b, label, tick, *f) for f in judge(dump(exe, doc, board, st, tick, tmp, press), board)]
    except Refused as e:
        return [(name, b, label, tick, "(render)", *e.args)]


def run_all(exe, tmp, only_page=None, only_board=None, jobs=None):
    """Every page on every board, the renders spread over `jobs` workers."""
    work = [(name, doc, state, board) for name, doc, state in pages(tmp) if only_page in (None, name)
            for board in BOARDS if only_board in (None, board[0])]
    findings = []
    with ThreadPoolExecutor(max_workers=jobs or cpu_count() or 4) as pool:
        per_page = list(pool.map(lambda w: page_jobs(exe, tmp, *w), work))
        rest = [job for done, pending in per_page for job in pending]
        findings += [f for done, _ in per_page for f in done]
        for got in pool.map(lambda job: run_job(exe, tmp, job), rest):
            findings += got
    return findings


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--list", action="store_true", help="print every finding")
    ap.add_argument("--page", help="one gallery page, e.g. ha_widgets_weather")
    ap.add_argument("--board", help="one board, e.g. 480x320")
    ap.add_argument("--jobs", type=int, help="renders at once (default: the CPUs)")
    ap.add_argument("--records", action="store_true", help="judge the records-only build (UI-157) instead of the object build")
    args = ap.parse_args()
    harness_binary = harness(1 if args.records else None)
    with tempfile.TemporaryDirectory(prefix="hadump") as t:
        seen = controls_seen(harness_binary, Path(t))
        findings = run_all(harness_binary, Path(t), args.page, args.board, args.jobs)
    for what, ok in seen.items():
        if not ok:
            print(f"FAIL  the {what} control reads nothing: the {what} check sees nothing")
    return report(findings, args, all(seen.values()))


def print_counts(distinct):
    by = Counter((board, j) for _, board, _, j in distinct)
    for board, *_ in BOARDS:
        row = {j: by[(board, j)] for j in (*JUDGEMENTS, "grab", "layer", "hang", "refused")}
        print(f"  {board}: " + ", ".join(f"{j} {c}" for j, c in row.items()))


def report(findings, args, seen):
    """The counts per board and every finding with --list; 1 on a finding or a control that saw nothing."""
    # One finding a node, page, board and judgement: the states and ticks it shows in are its detail.
    distinct = sorted({f[:2] + f[4:6] for f in findings})
    print_counts(distinct)
    if args.list:
        list_findings(findings, distinct)
    print(f"ha dump: {len(distinct)} finding(s) over {1 if args.board else len(BOARDS)} board(s)")
    return 1 if distinct or not seen else 0


def list_findings(findings, distinct):
    for page, board, node, j in distinct:
        mine = [f for f in findings if f[:2] == (page, board) and f[4:6] == (node, j)]
        where = sorted({f"{f[2]}@{f[3]}" for f in mine})
        print(f"  {page} {board} {node} {j} {mine[0][6]} [{' '.join(where)}]")


if __name__ == "__main__":
    sys.exit(main())
