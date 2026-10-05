#!/usr/bin/env python3
"""scroll_check.py - is a lazy `each` list RIGHT when scrolled: where, what and what a tap says.

    python3 panel/test/lvglcmp/scroll_check.py [--rows 30] [--fixed-height]

The oracle is the same rows as literal children of a plain scrolling col (scroll.py's `plain`).
For each offset the render is scrolled there and dumped, and every realised row of the lazy list is
held to: y = top + i * pitch - offset, its name room_<i>, its two label texts, its verb pick_<i>,
no row twice, every row that intersects the viewport present. A tap at each fully visible row's
centre must emit that row's verb. Also: a 1000 px drag pressed on a row and on the gutter, and the
64-name id arena (#187). Exit 1 on any mismatch, each printed with its offset, row and expected/actual.
`--fixed-height` gives the list 196 px instead of `fill`, the control that separates the
scroll-clamp fault (a `fill` list only) from the press-on-a-row fault (both).
"""
import argparse, json, re, subprocess, sys, tempfile
from pathlib import Path

import scroll

LIST_TOP, VIEW_H, PITCH = 38, 196, 54   # read off the plain dump at offset 0; main() stops if they moved


def render(exe, d, st, *args):
    with tempfile.TemporaryDirectory() as tmp:
        f = Path(tmp) / "d.lumi.json"
        f.write_text(json.dumps(d))
        r = subprocess.run([str(exe), "--size", "320x240", "--dpi", "150", "--doc", str(f), "--state", json.dumps(st),
                            "--tick", "200", "--partial", "--board-loop", *args], capture_output=True, text=True)
    ws = [json.loads(m[3:]) for m in re.findall(r"^@@W \{.*\}$", r.stdout, re.M)]
    return dict(rc=r.returncode, w=ws, err=r.stderr, fev=re.findall(r"^@@FEV (\{.*\})$", r.stdout, re.M),
                warn=sorted(set(re.findall(r"^W \(lumilang\) (.*)$", r.stderr, re.M))))


def rows_of(ws):
    """[(button, [label texts])] in dump order."""
    out = []
    for w in ws:
        if w["type"] == "button":
            out.append((w, []))
        elif w["type"] == "label" and out and w["text"]:
            out[-1][1].append(w["text"])
    return out


def container(ws):
    return next(w for w in ws if w["name"] == "rooms")


def with_height(d, fixed):
    if fixed:
        d["root"]["children"][1]["height"] = 196
    return d


def check(r, n, label, problems):
    """One dump against the formula; the scroll it says is the offset. Returns {row: button} and the offset."""
    c = container(r["w"])
    off = c.get("scroll_y", c.get("offset"))
    seen = {}
    for b, texts in rows_of(r["w"]):
        m = re.fullmatch(r"pick_(\d+)", b["emit"])
        if not m:
            problems.append(f"{label}: a row with verb {b['emit']!r} at y={b['y']}")
            continue
        i = int(m.group(1))
        if i in seen:
            problems.append(f"{label}: row {i} realised twice")
        seen[i] = b
        if b["y"] != LIST_TOP + i * PITCH - off:
            problems.append(f"{label}: row {i} y={b['y']}, expected {LIST_TOP + i * PITCH - off} (offset {off})")
        if texts != [f"Room {i}", f"{18 + i % 9}.5"]:
            problems.append(f"{label}: row {i} texts {texts}, expected ['Room {i}', '{18 + i % 9}.5']")
        if b["name"] != f"room_{i}":
            problems.append(f"{label}: row {i} is named {b['name']!r}, expected 'room_{i}'")
    for i in range(n):
        y = LIST_TOP + i * PITCH - off
        if y + 42 > LIST_TOP and y < LIST_TOP + VIEW_H and i not in seen:
            problems.append(f"{label}: row {i} is in view (y={y}) and not realised")
    return seen, off


def geometry_ok(exe, plain, st):
    r = render(exe, plain, st)
    box, rws = container(r["w"]), rows_of(r["w"])
    got = (box["y"], box["h"], rws[1][0]["y"] - rws[0][0]["y"])
    if got != (LIST_TOP, VIEW_H, PITCH):
        sys.exit(f"geometry moved: list y/h and pitch are {got}; update the constants")


def check_offsets(exe, lazy, plain, st, rows, bad):
    """Jump to each offset: lazy against the formula and against plain, then a tap on each visible row. Returns the table."""
    top = rows * PITCH - 12 - VIEW_H   # the last row's bottom at the viewport's bottom: the range's end
    offsets = [0, 1, 27, 53, 54, 55, 107, 108, 109, 400, 539, 540, 541, 700, 1000, 1200, top - 1, top, top + 1, 99999]
    table = []
    for px in offsets:
        ro = render(exe, plain, st, "--scroll", f"rooms={px}")
        rl = render(exe, lazy, st, "--scroll", f"rooms={px}")
        if rl["rc"] or ro["rc"]:
            bad.append(f"offset {px}: render exited {rl['rc']}/{ro['rc']}: {rl['err'][-200:]}")
            continue
        before, oc = len(bad), container(ro["w"]).get("scroll_y", 0)
        seen, off = check(rl, rows, f"offset {px}", bad)
        table.append((px, oc, off, min(seen, default=None), max(seen, default=None), len(bad) == before and off == oc))
        if off != oc:
            bad.append(f"offset {px}: lazy scroll_y {off}, plain {oc}")
        for b, _ in rows_of(ro["w"]):
            i = int(b["emit"][5:])
            if i in seen and seen[i]["y"] != b["y"]:
                bad.append(f"offset {px}: row {i} lazy y={seen[i]['y']} plain y={b['y']}")
        for i, b in seen.items():
            if b["y"] >= LIST_TOP and b["y"] + b["h"] <= LIST_TOP + VIEW_H:
                t = render(exe, lazy, st, "--scroll", f"rooms={px}", "--tap", f"{b['cx']},{b['cy']}")
                got = [json.loads(x)["verb"] for x in t["fev"]]
                if got != [f"pick_{i}"]:
                    bad.append(f"offset {px}: tap on row {i} at ({b['cx']},{b['cy']}) emitted {got}, expected ['pick_{i}']")
    return table


def check_walks(exe, lazy, st, rows, bad):
    """End and back by a jump against a fresh offset 0, then a stepwise walk each way."""
    top = rows * PITCH - 12 - VIEW_H
    back = render(exe, lazy, st, "--scroll", "rooms=99999", "--scroll", "rooms=0")
    fresh = render(exe, lazy, st, "--scroll", "rooms=0")
    if [(b["name"], b["y"]) for b, _ in rows_of(back["w"])] != [(b["name"], b["y"]) for b, _ in rows_of(fresh["w"])]:
        bad.append("end and back (jump): rows differ from a fresh offset 0")
    check(render(exe, lazy, st, "--sweep", f"rooms={top}:0:12"), rows, "walk end to 0", bad)
    check(render(exe, lazy, st, "--sweep", "rooms=0:-1:12"), rows, "walk 0 to end", bad)


def check_drags(exe, lazy, plain, st, bad):
    """A 1000 px drag pressed on a row (x=160) and on the gutter right of the rows (x=308), lazy against plain."""
    drags = []
    for x in (160, 308):
        ends = []
        for d in (lazy, plain):
            r = render(exe, d, st, "--drag", f"{x},220,-780,100,1500")
            ends.append(container(r["w"]).get("scroll_y"))
        drags.append((x, *ends))
        if ends[0] != ends[1]:
            bad.append(f"drag 1000 px pressed at x={x}: lazy list ended at {ends[0]}, plain at {ends[1]}")
    return drags


def check_arena(exe):
    """100 rows, the row button named, the list a fixed height so the walk to row 64 is not the clamp fault's."""
    big, st = with_height(scroll.doc("each", 100, 1, ids=True), True), scroll.state(100)
    out = {}
    for end in (54 * 50, 54 * 60, 54 * 64, 54 * 70):
        r = render(exe, big, st, "--sweep", f"rooms=0:{end}:12")
        rows = [b for b, _ in rows_of(r["w"])]
        shared = [int(b["emit"][5:]) for b in rows if b["name"] != "room_" + b["emit"][5:]]
        tap = None
        free = [b for b in rows if b["emit"][5:] and int(b["emit"][5:]) in shared
                and b["y"] >= LIST_TOP and b["y"] + b["h"] <= LIST_TOP + VIEW_H]
        if free:
            t = render(exe, big, st, "--sweep", f"rooms=0:{end}:12", "--tap", f"{free[0]['cx']},{free[0]['cy']}")
            tap = (free[0]["emit"], free[0]["name"], t["fev"])
        out[end] = dict(rows=[int(b["emit"][5:]) for b in rows], shared=shared, warn=r["warn"], tap=tap)
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--rows", type=int, default=30)
    ap.add_argument("--fixed-height", action="store_true", help="a 196 px list instead of `fill` (the control)")
    a = ap.parse_args()
    rows, fixed = a.rows, a.fixed_height
    exe = scroll.clock_faces_render_binary(scroll.ROOT, "320x240")
    st, bad = scroll.state(rows), []
    lazy = with_height(scroll.doc("each", rows, 1, ids=True), fixed)
    plain = with_height(scroll.doc("plain", rows, ids=True), fixed)
    geometry_ok(exe, plain, st)
    table = check_offsets(exe, lazy, plain, st, rows, bad)
    check_walks(exe, lazy, st, rows, bad)
    drags = check_drags(exe, lazy, plain, st, bad)
    return bad, table, drags, check_arena(exe)


if __name__ == "__main__":
    bad, table, drags, arena = main()
    print("requested -> plain landed / lazy landed, lazy rows realised, verdict")
    for px, oc, off, lo, hi, ok in table:
        print(f"  {px:6} -> {oc:6} / {off:6}  rows {lo}..{hi}  {'ok' if ok else 'WRONG'}")
    print("drag 1000 px (x, lazy landed, plain landed):", drags)
    print("64-name arena, fixed-height list, walk to offset:")
    for end, a in arena.items():
        print(f"  {end}: rows {a['rows']}, rows on the template's id {a['shared']}, warn {a['warn']}, tap on one {a['tap']}")
    print(f"{len(bad)} mismatch(es)")
    print("\n".join(bad[:40]))
    sys.exit(1 if bad else 0)
