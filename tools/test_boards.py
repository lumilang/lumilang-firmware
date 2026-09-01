#!/usr/bin/env python3
# @req HW-1
"""
Checks on the generated board data.

These are the data-side counterpart to probe/test/test_logic.c, and they exist
for the same reason: several bugs that cost a flash cycle to find were visible
here the whole time. A rotation that a board file states and the generated
candidate does not carry. A backlight read from the slot the other bus uses.
A candidate whose pins were never filled in.
"""
import re
import subprocess
import sys
from pathlib import Path

import yaml

ROOT = Path(__file__).resolve().parent.parent
HDR = ROOT / "probe" / "main" / "board_profiles.h"

fails = []


def check(ok, what):
    if not ok:
        fails.append(what)


def candidates(text):
    """Parse PROBE_CANDIDATES rows: id, aliases, controller, bus, w, h, sig, data, dw, rot*3"""
    body = text.split("PROBE_CANDIDATES[] = {", 1)[1].split("\n};", 1)[0]
    rows = []
    for line in body.splitlines():
        m = re.match(r'\s*\{(".*?"), (".*?"), (".*?"), (\w+), (-?\d+), (-?\d+), '
                     r'\{([^}]*)\}, \{([^}]*)\}, (\d+), (\w+), (\w+), (\w+)\},', line)
        if m:
            rows.append({
                "id": m.group(1).strip('"'), "bus": m.group(4),
                "w": int(m.group(5)), "h": int(m.group(6)),
                "sig": [int(x) for x in m.group(7).split(",")],
                "data": [int(x) for x in m.group(8).split(",")],
                "dw": int(m.group(9)),
                "swap_xy": m.group(10) == "true",
                "mirror_x": m.group(11) == "true",
                "mirror_y": m.group(12) == "true",
            })
    return rows


# @req HW-6
DETECT_KINDS = {"efuse-pkg-ver", "panel-id", "i2c-ack", "i2c-register",
                "gpio-input", "gpio-preset"}
DETECT_IDENTIFIES = {"board", "panel-variant", "board-revision", "family",
                     "nothing"}
DETECT_BASIS = {"transcribed", "derived"}


def _detect_checks(block):
    """Every check in a block, flattened over the any_of form used where one
    wiring ships with either panel, and tagged with whether it is evidence.

    The distinction is the point of the schema: `rules` are evidence and say
    what a pass *means*; `before` are setup actions - LovyanGFX holds a
    neighbouring board's D/C line high so that board cannot answer - which
    prove nothing and say *why* they are done. Requiring the right field of
    each is what stops a setup step being read as proof."""
    for entry in block.get("rules") or []:
        if isinstance(entry, dict):
            for one in entry.get("any_of") or [entry]:
                if isinstance(one, dict):
                    yield one, True
    for entry in block.get("before") or []:
        if isinstance(entry, dict):
            yield entry, False


def check_detect():
    """A detection rule that cannot be trusted is worse than none, because it
    looks like knowledge. So the schema is enforced rather than described: a
    check names a kind something could actually evaluate, says what a pass
    proves, and cites the line it was transcribed from - pinned, not a branch
    that moves underneath it. An entry stating no rule has to say why, so
    "undecided" stays distinguishable from "nobody looked"."""
    import yaml
    corpus = ROOT / "boards" / "reference" / "esp32-display-pinmaps.yaml"
    if not corpus.exists():
        return
    seen = n = 0
    for b in yaml.safe_load(corpus.read_text())["boards"]:
        d = b.get("detect")
        if not d:
            continue
        seen += 1
        who = b.get("id", "?")
        check(d.get("identifies") in DETECT_IDENTIFIES,
              f"{who}: detect.identifies is {d.get('identifies')!r}")
        check(d.get("basis") in DETECT_BASIS,
              f"{who}: detect.basis is {d.get('basis')!r}")
        check(bool(d.get("rules")) or bool(d.get("note")),
              f"{who}: no detect.rules and no note saying why")
        for one, evidence in _detect_checks(d):
            n += 1
            k = one.get("check")
            check(k in DETECT_KINDS, f"{who}: unknown check kind {k!r}")
            if evidence:
                check(bool(one.get("means")),
                      f"{who}: a {k} rule does not say what a pass proves")
                check(k != "gpio-preset",
                      f"{who}: gpio-preset is a setup action, not evidence")
            else:
                check(bool(one.get("why")),
                      f"{who}: a {k} setup step does not say why it is done")
            src = str(one.get("source", ""))
            check("#L" in src, f"{who}: a {k} check cites no line: {src!r}")
            check("/blob/master/" not in src and "/blob/main/" not in src,
                  f"{who}: a {k} check cites a branch, which moves: {src}")
    print(f"detect: {seen} entries, {n} checks, kinds known, sources pinned")


# @req HW-4
def check_rgb_control(text):
    """The four pins that make an RGB panel scan, against the corpus they came
    from.

    The probe drives these four before it drives anything else on that bus, and
    a wrong row here is a wrong four pins on real hardware - so the generated
    table is checked against the same YAML rather than trusted because a
    generator wrote it. Three things have to hold, and each one is load-bearing
    somewhere in the search:

    - the tuples are exactly the corpus's tuples, with the right counts, or the
      bounded sweep is bounded around the wrong set;
    - every row's colour set contains the colour lines of every board behind
      it, or the scan test pulls pins that board does not use;
    - the table is in frequency order, which is what makes the sweep find the
      commonest board first."""
    import yaml
    corpus = ROOT / "boards" / "reference" / "esp32-display-pinmaps.yaml"
    if not corpus.exists() or "PROBE_RGB_CONTROL[] = {" not in text:
        check(False, "no PROBE_RGB_CONTROL table in the generated header")
        return
    body = text.split("PROBE_RGB_CONTROL[] = {", 1)[1].split("\n};", 1)[0]
    rows = []
    for line in body.splitlines():
        m = re.match(r"\s*\{(-?\d+), (-?\d+), (-?\d+), (-?\d+), (-?\d+), "
                     r"(-?\d+), (\d+), (\d+), \{([^}]*)\}\},", line)
        if m:
            rows.append({
                "tuple": tuple(int(m.group(i)) for i in (1, 2, 3, 4)),
                "w": int(m.group(5)), "h": int(m.group(6)),
                "boards": int(m.group(7)), "n_data": int(m.group(8)),
                "data": [int(x) for x in m.group(9).split(",")],
            })

    want = {}
    for b in yaml.safe_load(corpus.read_text())["boards"]:
        if (b.get("panel") or {}).get("bus") != "rgb":
            continue
        pn = b.get("pins") or {}
        key = tuple(pn.get(k) if isinstance(pn.get(k), int) else -1
                    for k in ("pclk", "de", "hsync", "vsync"))
        e = want.setdefault(key, {"n": 0, "data": set()})
        e["n"] += 1
        e["data"] |= {x for x in (pn.get("data") or [])
                      if isinstance(x, int) and 0 <= x <= 48}

    check(len(rows) == len(want),
          f"the header has {len(rows)} control tuples and the corpus has "
          f"{len(want)}")
    for r in rows:
        w = want.get(r["tuple"])
        if w is None:
            check(False, f"control tuple {r['tuple']} is in the header and in "
                         f"no corpus board")
            continue
        check(r["boards"] == w["n"],
              f"control tuple {r['tuple']} says {r['boards']} boards, the "
              f"corpus has {w['n']}")
        listed = {x for x in r["data"][:r["n_data"]]}
        check(listed == w["data"],
              f"control tuple {r['tuple']} lists colour lines {sorted(listed)} "
              f"and its boards use {sorted(w['data'])}")
        check(r["n_data"] <= 20,
              f"control tuple {r['tuple']} has {r['n_data']} colour lines, "
              f"past the array")
    for a, b in zip(rows, rows[1:]):
        check(a["boards"] >= b["boards"],
              f"control tuple {b['tuple']} is out of frequency order")
    covered = sum(r["boards"] for r in rows[:4])
    check(covered >= 25,
          f"the four commonest control tuples cover {covered} boards, which is "
          f"too few for the sweep to be worth walking in that order")
    print(f"rgb control: {len(rows)} tuples over "
          f"{sum(r['boards'] for r in rows)} boards, top four cover {covered}")


def main():
    if not HDR.exists():
        print("board_profiles.h missing - run tools/boardgen.py")
        return 1
    text = HDR.read_text()

    # Regenerating must change nothing. A stale header means the firmware and
    # the board files disagree, which is invisible until hardware behaves oddly.
    r = subprocess.run([sys.executable, str(ROOT / "tools" / "boardgen.py"), "--check"],
                       capture_output=True, text=True)
    check(r.returncode == 0, "board_profiles.h is stale - run tools/boardgen.py")

    rows = candidates(text)
    check(len(rows) > 50, f"expected a corpus, found {len(rows)} candidates")

    for c in rows:
        check(len(c["sig"]) == 7, f"{c['id']}: sig must have 7 slots")
        check(len(c["data"]) == 16, f"{c['id']}: data must have 16 slots")
        check(c["dw"] <= 16, f"{c['id']}: data_width {c['dw']} exceeds the array")
        # Every declared data line must be a real pin.
        for i in range(c["dw"]):
            check(0 <= c["data"][i] <= 48,
                  f"{c['id']}: data[{i}] is {c['data'][i]}, not a GPIO")
        for v in c["sig"]:
            check(-2 <= v <= 48, f"{c['id']}: sig value {v} is not a pin or sentinel")
        # A parallel bus needs its width; an SPI one must not claim data lines.
        if c["bus"] == "BUS_I80":
            check(c["dw"] in (8, 16), f"{c['id']}: i80 width {c['dw']} is neither 8 nor 16")
        if c["bus"] == "BUS_SPI":
            check(c["dw"] == 0, f"{c['id']}: an SPI map should declare no data lines")

    # The rotation a board file states must survive into its candidate. This
    # is the bug that brought a panel up unrotated and underflowed the touch
    # coordinates.
    by_id = {c["id"]: c for c in rows}
    for path in sorted((ROOT / "boards").glob("*.yml")):
        b = yaml.safe_load(path.read_text())
        # Inert: commented out on purpose, so there is no candidate to check
        # it against and its absence is not a drift between the two.
        if not b or not b.get("id"):
            continue
        rot = (b.get("panel", {}) or {}).get("rotation", {}) or {}
        if not rot or b["id"] not in by_id:
            continue
        c = by_id[b["id"]]
        for k in ("swap_xy", "mirror_x", "mirror_y"):
            check(bool(rot.get(k)) == c[k],
                  f"{b['id']}: {k} is {rot.get(k)} in the board file "
                  f"and {c[k]} in the generated candidate")

    # The backlight slot differs by bus, and reading the wrong one meant every
    # SPI board drove its reset line instead.
    for path in sorted((ROOT / "boards").glob("*.yml")):
        b = yaml.safe_load(path.read_text())
        if not b or not b.get("id"):
            continue
        panel = b.get("panel", {}) or {}
        pins = panel.get("pins", {}) or {}
        if b["id"] not in by_id or "backlight" not in pins:
            continue
        c = by_id[b["id"]]
        # Mirrors pl_backlight_slot: the layout differs per bus and reading a
        # constant here was wrong twice.
        slot = {"BUS_SPI": 6, "BUS_RGB": 4}.get(c["bus"], 5)
        want = pins["backlight"]
        want = -1 if want in ("none", None) else (-1 if want == "unknown" else want)
        check(c["sig"][slot] == want,
              f"{b['id']}: backlight is {want} in the board file but "
              f"sig[{slot}] is {c['sig'][slot]}")

    check_detect()
    check_rgb_control(text)

    if fails:
        print(f"{len(fails)} problem(s):")
        for f in fails:
            print("  -", f)
        return 1
    print(f"board data ok - {len(rows)} candidates checked")
    return 0


if __name__ == "__main__":
    sys.exit(main())
