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
    """Parse PROBE_CANDIDATES rows: id, aliases, controller, bus, w, h, sig,
    data, dw, init_spi, rot*3"""
    body = text.split("PROBE_CANDIDATES[] = {", 1)[1].split("\n};", 1)[0]
    rows = []
    for line in body.splitlines():
        m = re.match(r'\s*\{(".*?"), (".*?"), (".*?"), (\w+), (-?\d+), (-?\d+), '
                     r'\{([^}]*)\}, \{([^}]*)\}, (\d+), \{([^}]*)\}, '
                     r'(\w+), (\w+), (\w+)\},', line)
        if m:
            rows.append({
                "id": m.group(1).strip('"'),
                "controller": m.group(3).strip('"'), "bus": m.group(4),
                "w": int(m.group(5)), "h": int(m.group(6)),
                "sig": [int(x) for x in m.group(7).split(",")],
                "data": [int(x) for x in m.group(8).split(",")],
                "dw": int(m.group(9)),
                "init_spi": [int(x) for x in m.group(10).split(",")],
                "swap_xy": m.group(11) == "true",
                "mirror_x": m.group(12) == "true",
                "mirror_y": m.group(13) == "true",
            })
    return rows


def check_init_spi(c):
    """@req HW-24 - the 3-wire init bus is all three lines or none of them.

    A half-known bus is the one shape the firmware cannot act on: it would
    read as usable on the pins that are there and drive a -1.
    """
    init = c["init_spi"]
    check(len(init) == 3, f"{c['id']}: init_spi must have 3 slots")
    check(len([p for p in init if p >= 0]) in (0, 3),
          f"{c['id']}: init_spi is partly known ({init}) - three lines or "
          f"none, never some")
    check(all(-3 <= p <= 48 for p in init),
          f"{c['id']}: init_spi {init} holds something that is neither a "
          f"GPIO nor a known sentinel")


def check_candidate_shape(c):
    """One corpus row's slots, widths and sentinels."""
    check(len(c["sig"]) == 8, f"{c['id']}: sig must have 8 slots")
    check(len(c["data"]) == 16, f"{c['id']}: data must have 16 slots")
    check_init_spi(c)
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


# @req HW-11
#
# A board's stated physics, against its own resolution.
#
# These are the same rule as the rotation and backlight checks below: a board
# file is evidence (BIZ-1), and evidence that contradicts the rest of the file
# is a transcription error rather than an unusual panel. What makes this one
# worth failing on rather than reviewing is its blast radius. lumilang/TOUCH.md is
# written in millimetres and the layout engine converts them with this number,
# so a size that is wrong here is not one wrong board - it is every touch
# target on that board, wrong in the same direction, with nothing on screen
# that looks unusual.
#
# The specific mistakes being caught, each of which has an obvious symptom
# here and none anywhere else: a diagonal transcribed in inches into a field
# that says mm (out of range by 25x), a width and height swapped or one of
# them read off the enclosure (the two axes disagree), a diagonal and a
# width/height pair that describe different panels, and a round panel whose
# resolution is not square.
SHAPES = {"rect", "round"}

# The range lumilang_set_dpi() accepts, and it is refused there for the same
# reason: 60 dpi is a television and 700 is a phone nobody is holding at arm's
# length. A board file outside it is not a panel, it is a units mistake.
DPI_MIN, DPI_MAX = 60, 700

# One panel has one density, so its two axes have to agree. 3% is loose enough
# for whole-millimetre rounding on a small panel and tight enough that nothing
# a person actually gets wrong survives it.
AXIS_TOL = 0.03
# Two statements of the same size - a diagonal beside a width and height, or a
# diagonal beside the vendor's inches at the top of the file - agree to 2%.
SAME_TOL = 0.02


def dpi_of(w_px, h_px, diag_mm):
    return (w_px ** 2 + h_px ** 2) ** 0.5 / (diag_mm / 25.4)


def profiles(text, table="PROBE_BOARDS"):
    """The generated PROBE_BOARDS (or PROBE_ANSWER_KEY_BOARDS) rows, by id, for the physics fields only."""
    if f"{table}[] = {{" not in text:
        return {}
    body = text.split(f"{table}[] = {{", 1)[1].split("\n};", 1)[0]
    out = {}
    for blk in body.split("\n    {")[1:]:
        m = re.search(r'\.id = "([^"]+)"', blk)
        if not m:
            continue
        row = {}
        for k in ("width_mm", "height_mm", "diagonal_mm"):
            g = re.search(r"\.%s = (-?\d+)" % k, blk)
            row[k] = int(g.group(1)) if g else None
        g = re.search(r'\.shape = "([^"]*)"', blk)
        row["shape"] = g.group(1) if g else None
        out[m.group(1)] = row
    return out


def compiled_fallbacks():
    """What panel/main/panel_config.c comes up on when NVS is empty, one per target.

    Each is a hand-written copy of one board file - deliberately, because a
    fallback that half works is harder to diagnose than one that fails
    cleanly - and a hand-written copy of a fact is a fact that can drift. It
    names the board it is copying, so the copy is checkable, so it is checked.
    """
    src = (ROOT / "panel" / "main" / "panel_config.c").read_text()
    out = []
    for chunk in src.split("static void fallback(")[1:]:
        body = chunk.split("\n}", 1)[0]
        m = re.search(r'strlcpy\(c->id, "([^"]+)"', body)
        if not m:
            continue
        fb = {"id": m.group(1)}
        for k in ("width_mm", "height_mm", "diagonal_mm"):
            g = re.search(r"c->%s = (\d+);" % k, body)
            fb[k] = int(g.group(1)) if g else 0
        g = re.search(r'strlcpy\(c->shape, "([^"]*)"', body)
        fb["shape"] = g.group(1) if g else ""
        out.append(fb)
    return out


def check_board_physics(b):
    """One board's stated physics against its own resolution. Returns the
    fields the generated header must carry, or None for a board with no size
    to check. Also the per-board check tools/test_board_import.py runs on an
    imported board, which is in no header. @req HW-41"""
    who = b["id"]
    p = b.get("panel", {}) or {}
    w, h = p.get("width"), p.get("height")
    wm, hm, dm, shape = (p.get("width_mm"), p.get("height_mm"),
                         p.get("diagonal_mm"), p.get("shape"))

    # Shape is required, because nothing can derive it and because the
    # cost of the wrong answer is not symmetric: a round panel silently
    # treated as rectangular lays out into corners that are not there.
    check(shape in SHAPES,
          f"{who}: panel.shape is {shape!r}, and a board file has to say "
          f"rect or round - nothing downstream can work it out")
    if shape == "round":
        check(w == h,
              f"{who}: panel.shape is round and the resolution is {w}x{h} "
              f"- a round panel's framebuffer is square")

    if not (w and h):
        return None

    if (wm is None) != (hm is None):
        check(False, f"{who}: panel states {'width_mm' if wm else 'height_mm'} "
                     f"and not the other - one axis is not a size")
    elif wm is not None:
        dpi_x = w / (wm / 25.4)
        dpi_y = h / (hm / 25.4)
        mean = (dpi_x + dpi_y) / 2
        check(abs(dpi_x - dpi_y) / mean <= AXIS_TOL,
              f"{who}: {w}x{h} over {wm}x{hm} mm is {dpi_x:.0f} dpi across "
              f"and {dpi_y:.0f} dpi down - one panel has one density, so "
              f"one of those numbers is not this panel's")
        check(DPI_MIN <= mean <= DPI_MAX,
              f"{who}: {w}x{h} over {wm}x{hm} mm is {mean:.0f} dpi, which "
              f"is outside {DPI_MIN}-{DPI_MAX} and is a units mistake "
              f"rather than a panel")

    if dm is not None:
        dpi = dpi_of(w, h, dm)
        check(DPI_MIN <= dpi <= DPI_MAX,
              f"{who}: {w}x{h} over {dm} mm of diagonal is {dpi:.0f} dpi, "
              f"which is outside {DPI_MIN}-{DPI_MAX} - an inch figure in a "
              f"millimetre field reads exactly like this")
        if wm is not None and hm is not None:
            pair = (wm ** 2 + hm ** 2) ** 0.5
            check(abs(pair - dm) / dm <= SAME_TOL,
                  f"{who}: {wm}x{hm} mm has a diagonal of {pair:.1f} mm and "
                  f"the file states {dm} - two statements of one size")
        inch = b.get("diagonal_inch")
        if isinstance(inch, (int, float)):
            check(abs(inch * 25.4 - dm) / dm <= SAME_TOL,
                  f"{who}: diagonal_inch {inch} is {inch * 25.4:.1f} mm and "
                  f"panel.diagonal_mm is {dm} - the same fact twice, "
                  f"disagreeing")
    return {"width_mm": wm, "height_mm": hm, "diagonal_mm": dm, "shape": shape}


def check_physics(text):
    gen = {**profiles(text), **profiles(text, "PROBE_ANSWER_KEY_BOARDS")}
    silent, n = [], 0
    for path in sorted((ROOT / "boards").glob("*.yml")):
        b = yaml.safe_load(path.read_text())
        if not b or not b.get("id"):
            continue
        who = b["id"]
        n += 1
        st = check_board_physics(b)
        if st is None:
            continue
        wm, hm, dm, shape = st["width_mm"], st["height_mm"], st["diagonal_mm"], st["shape"]
        if wm is None and dm is None:
            silent.append(who)

        # The board file's fact has to survive into the generated header, the
        # same way the rotation and the backlight slot do below. Rounded,
        # because panel_config_t is int millimetres and a board file states
        # what is true (88.9), not what fits.
        g = gen.get(who)
        if g:
            for k, v in (("width_mm", wm), ("height_mm", hm),
                         ("diagonal_mm", dm)):
                want = 0 if v is None else int(round(v))
                check(g[k] == want,
                      f"{who}: {k} is {want} in the board file and {g[k]} in "
                      f"the generated header")
            check(g["shape"] == (shape or ""),
                  f"{who}: shape is {shape!r} in the board file and "
                  f"{g['shape']!r} in the generated header")

    for fb in compiled_fallbacks():
        path = ROOT / "boards" / f"{fb['id']}.yml"
        if not path.exists():
            check(False, f"panel_config.c falls back to {fb['id']}, which is "
                         f"not a board file")
        else:
            p = (yaml.safe_load(path.read_text()).get("panel") or {})
            for k in ("width_mm", "height_mm", "diagonal_mm"):
                want = int(round(p[k])) if p.get(k) is not None else 0
                check(fb[k] == want,
                      f"the compiled-in fallback says {k} {fb[k]} and "
                      f"{fb['id']}.yml says {want}")
            check(fb["shape"] == (p.get("shape") or ""),
                  f"the compiled-in fallback says shape {fb['shape']!r} and "
                  f"{fb['id']}.yml says {(p.get('shape') or '')!r}")

    said = ""
    if silent:
        # Not a failure. A board whose glass nobody has published a size for
        # is a real state, and it lays out at 150 dpi with panel_dpi() saying
        # so on the console. It is surfaced here so that "nobody has looked
        # yet" and "there is nothing to look up" stay distinguishable.
        said = f", {len(silent)} stating no physical size ({', '.join(silent)})"
    print(f"physics: {n} live board(s) checked{said}")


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


def check_holds_and_nvs():
    """A hold is a level on a GPIO outside the panel's own; boardnvs carries the e-paper BUSY pin. @req HW-23"""
    for path in sorted((ROOT / "boards").glob("*.yml")):
        b = yaml.safe_load(path.read_text()) or {}
        ppins = set(v for v in ((b.get("panel") or {}).get("pins") or {}).values() if isinstance(v, int))
        for k, v in (b.get("hold") or {}).items():
            check(isinstance(v.get("gpio"), int) and v.get("level") in ("low", "high") and v["gpio"] not in ppins,
                  f"{path.name}: hold {k} needs an int gpio outside the panel's pins and level low|high")

    sys.path.insert(0, str(ROOT / "tools"))
    import boardnvs
    epd = yaml.safe_load((ROOT / "boards" / "nm-epd-420.yml").read_text())
    nvs = {k: v for k, _, v in boardnvs.rows(epd)}
    check(nvs["ctrl"] == "SSD1683" and nvs["s7"] == epd["panel"]["pins"]["busy"] and nvs["bus"] == 1,
          f"boardnvs: nm-epd-420 should carry SSD1683, SPI and BUSY in s7, got {nvs}")


SENSOR_DRIVERS = {"aht20"}
SENSOR_MEASURES = {"temperature_c", "humidity_pct"}
ONE_I2C_PORT = {"ESP32-C3"}   # the panel reads a sensor on I2C_NUM_1, which these chips lack


def flat_pins(v):
    """Every int in a pin map, whatever its nesting."""
    if isinstance(v, bool):
        return []
    if isinstance(v, int):
        return [v]
    vals = v.values() if isinstance(v, dict) else v if isinstance(v, list) else []
    return [p for x in vals for p in flat_pins(x)]


def check_one_sensor(who, b, s):
    bus, pw = (b.get("buses") or {}).get(s.get("bus")) or {}, s.get("power") or {}
    tp = (b.get("touch") or {}).get("pins") or {}
    check(isinstance(bus.get("sda"), int) and isinstance(bus.get("scl"), int),
          f"{who}: sensor {s.get('chip')} names bus {s.get('bus')!r}, which buses: does not give sda and scl")
    check(isinstance(s.get("addr"), str) and 0x08 <= int(s["addr"], 0) <= 0x77,
          f"{who}: sensor {s.get('chip')} addr must be a quoted 7-bit hex string like \"0x38\"")
    check(set(s.get("measures") or []) and set(s["measures"]) <= SENSOR_MEASURES,
          f"{who}: sensor {s.get('chip')} measures {s.get('measures')} - one of {sorted(SENSOR_MEASURES)}")
    check(s.get("driver") in (None, *SENSOR_DRIVERS), f"{who}: sensor driver {s.get('driver')!r} is not one the panel has")
    if s.get("driver"):
        check((b.get("mcu") or {}).get("chip") not in ONE_I2C_PORT,
              f"{who}: a read sensor needs a second I2C port (the touch bus keeps I2C_NUM_0); {b['mcu']['chip']} has one")
        check(isinstance(pw.get("gpio"), int) and pw.get("level") in ("low", "high"),
              f"{who}: a read sensor needs power: {{gpio, level: low|high}}, the rail the panel switches")
        check(not {bus.get("sda"), bus.get("scl")} & {tp.get("sda"), tp.get("scl")},
              f"{who}: a read sensor shares pins with the touch bus; the panel opens a second I2C port and does not share a handle")


def check_sensors_and_peripherals():
    """A declared sensor is readable from its own file; a declared peripheral takes no pin the panel or a bus has. @req HW-47"""
    for b in live_boards():
        who = b["id"]
        for s in b.get("sensors") or []:
            check_one_sensor(who, b, s)
        taken = set(flat_pins((b.get("panel") or {}).get("pins"))) | set(flat_pins(b.get("buses")))
        i2s = [p for per in b.get("peripherals") or [] for p in flat_pins(per.get("i2s"))]
        check(len(i2s) == len(set(i2s)) and not set(i2s) & taken,
              f"{who}: a peripheral's i2s pins {i2s} repeat or sit on a panel or bus pin")


def check_rgb_nvs():
    """An rgb board's NVS carries its timing and guards, keyed as nvsimage.js keys them. @req HW-40"""
    sys.path.insert(0, str(ROOT / "tools"))
    import boardnvs
    crow = yaml.safe_load((ROOT / "boards" / "dis08070h.yml").read_text())
    nvs = {k: v for k, _, v in boardnvs.rows(crow)}
    check(nvs["bus"] == 3 and nvs["rpclk"] == 15000000 and nvs["rhpw"] == 48 and nvs["rvbp"] == 13
          and nvs["rhsl"] == 0 and nvs["rpn"] == 1 and nvs["rrst"] == 1 and nvs["rbb"] == 4 and nvs["ics"] == -1,
          f"boardnvs: dis08070h should carry its rgb timing and DMA guards, got {nvs}")


def live_boards():
    for path in sorted((ROOT / "boards").glob("*.yml")):
        b = yaml.safe_load(path.read_text())
        if b and b.get("id"):
            yield b


# @req HW-1. A board on file whose touch bus the probe never scans can only be
# found by its pins, and a board on native-USB pins cannot be found that way.
def check_touch_scanned():
    src = (ROOT / "probe" / "main" / "probe_main.c").read_text()
    table = src[src.index("I2C_CANDIDATES[] = {"):]
    table = table[:table.index("};")]
    pairs = {(int(a), int(b)) for a, b in re.findall(r"\{(\d+),\s*(\d+)\}", table)}
    for b in live_boards():
        t = b.get("touch") or {}
        tp = t.get("pins") or {}
        if t.get("bus") == "i2c" and isinstance(tp.get("sda"), int) and isinstance(tp.get("scl"), int):
            check((tp["sda"], tp["scl"]) in pairs,
                  f"{b['id']}: touch bus sda {tp['sda']} scl {tp['scl']} is not in "
                  f"probe_main.c's I2C_CANDIDATES, so the probe never looks there")


# An answer key (tools/boardgen.py) is driven by the panel and hidden from the probe: no
# row the probe scores against names it, and the backtest's table does.
def check_answer_keys(text, rows):
    keys = {b["id"] for b in live_boards() if b.get("probe") == "answer_key"}
    scored = set(profiles(text)) | {c["id"] for c in rows}
    held = set(profiles(text, "PROBE_ANSWER_KEY_BOARDS"))
    for k in sorted(keys):
        check(k not in scored, f"{k}: an answer key is in a table the probe scores against")
        check(k in held, f"{k}: an answer key is missing from PROBE_ANSWER_KEY_BOARDS")
    check(held <= keys, f"PROBE_ANSWER_KEY_BOARDS holds {sorted(held - keys)}, which no board file marks")
    print(f"answer keys: {len(keys)} ({', '.join(sorted(keys)) or 'none'}), none in the probe's tables")


# @req HW-31. An ST7701 scans nothing without its init, so its board file has to name the bus.
def check_init_bus(b):
    p = b.get("panel") or {}
    if p.get("interface") == "rgb" and str(p.get("controller", "")).upper().startswith("ST7701"):
        spi = (p.get("pins") or {}).get("init_spi") or {}
        check(all(isinstance(spi.get(k), int) for k in ("cs", "sck", "mosi")),
              f"{b['id']}: an ST7701 board needs panel.pins.init_spi {{cs, sck, mosi}}")


def check_board_buses(text, rows):
    check_touch_scanned()
    check_sensors_and_peripherals()
    check_answer_keys(text, rows)
    check_rgb_nvs()
    for b in live_boards():
        check_init_bus(b)


def main():
    if not HDR.exists():
        print("board_profiles.h missing - run tools/boardgen.py")
        return 1
    text = HDR.read_text()

    # Regenerating must change nothing: a stale header is firmware disagreeing with its board files.
    r = subprocess.run([sys.executable, str(ROOT / "tools" / "boardgen.py"), "--check"],
                       capture_output=True, text=True)
    check(r.returncode == 0, "a generated board header is stale - run tools/boardgen.py")

    check_holds_and_nvs()
    rows = candidates(text)
    check(len(rows) > 50, f"expected a corpus, found {len(rows)} candidates")

    list(map(check_candidate_shape, rows))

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
        want = -2 if want == "none" else (-1 if want in ("unknown", None) else want)
        check(c["sig"][slot] == want,
              f"{b['id']}: backlight is {want} in the board file but "
              f"sig[{slot}] is {c['sig'][slot]}")

    check_board_buses(text, rows)
    check_detect()
    check_rgb_control(text)
    check_physics(text)

    if fails:
        print(f"{len(fails)} problem(s):")
        for f in fails:
            print("  -", f)
        return 1
    print(f"board data ok - {len(rows)} candidates checked")
    return 0


if __name__ == "__main__":
    sys.exit(main())
