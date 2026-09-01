#!/usr/bin/env python3
# @req HW-1
"""
Harvests *detection* rules - not pin maps - into the reference corpus.

The corpus already answers "where is the backlight on a board like this".
It could not answer the question that comes first: **which board is this?**
A pin map is a description; a detection rule is a decision procedure, and the
projects we harvested pins from were carrying decision procedures the whole
time. LovyanGFX exists to run one at boot.

So this reads the same files, pinned at the same commits the corpus already
cites, and extracts the conditions each project actually tests: a panel ID
register read back over the display bus, an I2C part answering at an address,
a register holding a known value, a pin that reads low when nothing drives it.

Two rules govern what lands in the file:

* **Every predicate carries the line it was read from.** A detection rule with
  no citation is worth less than no rule, because it looks like knowledge.
* **Nothing is inferred.** Where a source states no test - and several do
  state exactly that, in a comment reading "write only" - the entry says so
  and stays undecided. A guessed rule is worse than a board left unnamed.

The field it writes, on each board entry:

    detect:
      identifies: board | panel-variant | board-revision | family | nothing
      basis:      transcribed | derived      # read from the cited source, or
                                             # worked out here by comparison
      before:  [ check, ... ]   # set up first; proves nothing on its own
      rules:   [ check, ... ]   # ALL must hold. Absent means no rule exists,
                                # and the note says why. Never treat an absent
                                # rules: as satisfied.
      ambiguous_with: [ id, ... ]           # a pass cannot separate these
      note:  <prose>
      source: <url with a line anchor>

A check is one of - each carrying `means:` (what a pass proves) and `source:`:

    check: efuse-pkg-ver   value_any        # chip package; a hard exclusion
    check: panel-id        via, cmd, mask, value, and_rddst_nonzero
    check: i2c-ack         sda, scl, addr
    check: i2c-register    sda, scl, addr, reg, value | value_any
    check: gpio-input      pin, pull, expect
    check: gpio-preset     pin, level, why      # `before:` only

`rules:` may hold `{any_of: [check, ...]}` where a wiring ships with either of
two panels and the ID read says which.

Nothing in `detect:` is a guess. There is deliberately nowhere in it to put
one: a porch value can be a starting point to confirm against hardware, but a
predicate that is wrong does not degrade into a hint - it names the wrong
board. Anything not transcribed from a cited line is marked basis: derived.

Run with no arguments to patch boards/reference/esp32-display-pinmaps.yaml in
place; --check reports what would change without writing; --measure prints the
uniqueness analysis alone.

Upstream checkouts are expected under --src (default /tmp/harvest), each at
the commit named in PINS - nothing here reaches the network:

    mkdir -p /tmp/harvest && cd /tmp/harvest
    git clone --filter=blob:none --no-checkout \
        https://github.com/lovyan03/LovyanGFX.git lovyangfx
    git -C lovyangfx checkout 45dc36beb61f67dfd33a19954a1227acb02cad25 \
        -- src/lgfx/v1_autodetect

Only LovyanGFX is read mechanically. The esp-bsp, Sunton and smartdisplay
findings are tables below, each entry transcribed from the line it cites, so
those checkouts are needed only to check the work.
"""
import argparse
import pathlib
import re
import sys

import yaml

ROOT = pathlib.Path(__file__).resolve().parent.parent
CORPUS = ROOT / "boards" / "reference" / "esp32-display-pinmaps.yaml"

# Commits, not branches. The corpus cites LovyanGFX at 45dc36b already; using
# anything else would make two line anchors in the same file mean two
# different files.
PINS = {
    "lovyangfx": ("lovyan03/LovyanGFX", "45dc36beb61f67dfd33a19954a1227acb02cad25"),
    "esp-bsp": ("espressif/esp-bsp", "5518e88c4bc7261470f8aae4e4f323259d379ef0"),
    "sunton": ("rzeldent/platformio-espressif32-sunton",
               "0d9a9b1a494bd245744f139d7cc583584fe3bce1"),
    "smartdisplay": ("rzeldent/esp32-smartdisplay",
                     "456360c0e938bdc7e1806cab6eca5d8cadb5398e"),
}
LGFX_FILE = "src/lgfx/v1_autodetect/LGFX_AutoDetect_ESP32_all.hpp"


def url(project, path, line=None, endline=None):
    repo, sha = PINS[project]
    u = f"https://github.com/{repo}/blob/{sha}/{path}"
    if line:
        u += f"#L{line}" + (f"-L{endline}" if endline else "")
    return u


def hx(s):
    """Normalise a C hex literal: lowercase 0x, uppercase digits, even width.
    LovyanGFX writes the same mask as 0xff and 0xFF in different detectors and
    a corpus that copied that faithfully would collide on nothing."""
    v = int(s, 16) if str(s).lower().startswith("0x") else int(s)
    d = "%X" % v
    return "0x" + ("0" + d if len(d) % 2 else d)


# ---------------------------------------------------------------- LovyanGFX

def lgfx_blocks(src):
    """Every _detector_*_t struct, with the (cmd, mask, value) triple it
    constructs its base with. That triple *is* LovyanGFX's panel test: read
    register `cmd` back over the bus, mask it, compare. Everything else in a
    detector is pins, which the corpus already has."""
    lines = src.splitlines()
    out = []
    for i, ln in enumerate(lines):
        m = re.match(r"\s*struct (_detector_\w+_t) : public (_detector_\w+_t)\s*$", ln)
        if not m:
            continue
        depth, started, end = 0, False, i
        for j in range(i, len(lines)):
            depth += lines[j].count("{") - lines[j].count("}")
            started = started or "{" in lines[j]
            if started and depth <= 0:
                end = j
                break
        body = lines[i:end + 1]
        bm = re.search(r"board_t::board_(\w+)", "\n".join(body))
        triple = None
        for k, bl in enumerate(body):
            if "board_t::board_" not in bl:
                continue
            for off in (1, 2):
                if k + off >= len(body):
                    break
                cand = body[k + off]
                nums = re.findall(r"0x[0-9A-Fa-f]+|\b\d+\b", cand.split("//")[0])
                if len(nums) >= 3:
                    cmt = cand.split("//", 1)[1].strip() if "//" in cand else ""
                    triple = (nums[0], nums[1], nums[2], cmt, i + 1 + k + off)
                    break
            break
        out.append({"struct": m.group(1), "board": bm.group(1) if bm else None,
                    "line": i + 1, "end": end + 1, "triple": triple})
    return out


# Detectors that override detect() or judgement() and so test something the
# constructor triple does not express. Each was read at the line cited; none
# is inferred. Keyed by the structs first line, which is also the anchor the
# corpus already uses in its source: URLs.
LGFX_OVERRIDES = {
    # M5StackCoreS3 - the PMIC and the IO expander must both answer before the
    # panel is even addressed, because CoreS3 shares its SPI pins with nothing
    # else that would be safe to poke.
    1109: {"before": [], "rules": [
        {"check": "i2c-register", "sda": 12, "scl": 11, "addr": "0x34",
         "reg": "0x03", "value": "0x4A",
         "means": "AXP2101 PMIC identifies itself", "line": 1139},
        {"check": "i2c-register", "sda": 12, "scl": 11, "addr": "0x58",
         "reg": "0x10", "value": "0x23",
         "means": "AW9523B IO expander identifies itself", "line": 1142},
    ]},
    # M5StackCoreInk - no extra test, but reset is forced: a sleeping ESP32
    # fails the ID read otherwise. Recorded because it changes how the rule
    # must be run, not what it proves.
    1997: {"note": "LovyanGFX forces a panel reset before this test; without "
                   "it a sleeping board fails its own ID read.", "line": 2016},
    # M5Station - AXP192, distinguished from Core2s AXP2101 by the same
    # register holding a different value.
    2161: {"rules": [
        {"check": "i2c-register", "sda": 21, "scl": 22, "addr": "0x34",
         "reg": "0x03", "value": "0x03",
         "means": "AXP192 PMIC identifies itself", "line": 2185},
    ]},
    # M5StackCore2 / M5Tough share one detector: either PMIC generation gates
    # it, and the two boards are then told apart by which touch controller
    # answers. LovyanGFX picks the Tough controller for the test and says why
    # in a comment - Core2s own controller sleeps, and a GoPlus2 module makes
    # a Tough answer at Core2s address.
    2218: {"rules": [
        {"check": "i2c-register", "sda": 21, "scl": 22, "addr": "0x34",
         "reg": "0x03", "value_any": ["0x03", "0x4A"],
         "means": "an AXP192 (0x03) or AXP2101 (0x4A) PMIC identifies itself",
         "line": 2248},
    ]},
    # M5Paper and M5StackCoreInk below are read but never emitted: the corpus
    # harvested no e-paper board, so no entry cites either detector. Kept
    # because they are the only GPIO-state test in the file, and because the
    # day an e-paper board is harvested the rule is already here.
    #
    # M5Paper - the e-paper BUSY line is
    # pulled up and read: something has to hold it low for this to be an EPD.
    2683: {"rules": [
        {"check": "gpio-input", "pin": 27, "pull": "up", "expect": "low",
         "means": "the IT8951 e-paper controller holds its BUSY line low",
         "line": 2715},
        {"check": "panel-id", "via": "panel-bus", "protocol": "it8951-devinfo",
         "value": "0x03C0021C",
         "means": "IT8951 reports a 960x540 panel (0x03C0=960, 0x021C=540)",
         "line": 2765},
    ], "before": [
        {"check": "gpio-preset", "pin": 2, "level": "high",
         "why": "M5EPD_MAIN_PWR_PIN - the panel is unpowered until this is set",
         "line": 2718},
    ], "drop_triple": True},
    # Makerfabs TouchCamera and the Sunton 2432S028 have near-identical SPI
    # wiring and the same panel parts. Each detector holds the *other* boards
    # D/C line high so that boards panel cannot answer. This proves nothing
    # on its own, which is why it is a precondition and not a rule.
    2815: {"before": [
        {"check": "gpio-preset", "pin": 2, "level": "high",
         "why": "GPIO2 is the Sunton ESP32-2432S028 D/C line; holding it high "
                "stops that board answering this test",
         "line": 2839},
    ]},
    3073: {"before": [
        {"check": "gpio-preset", "pin": 33, "level": "high",
         "why": "GPIO33 is the Makerfabs TouchCamera D/C line; holding it high "
                "stops that board answering this test",
         "line": 3103},
    ]},
    # WT32-SC01 - the panel is write-only, so there is no panel ID to read.
    # LovyanGFX identifies the board by its *touch* controllers ID register
    # instead. This is the clearest example in the file of identity coming
    # from a part that is not the panel.
    3268: {"rules": [
        {"check": "i2c-register", "sda": 18, "scl": 19, "addr": "0x38",
         "reg": "0xA8", "value": "0x11",
         "means": "FocalTech touch controller panel-ID register - the panel "
                  "itself is write-only and cannot be read back",
         "line": 3293},
    ], "drop_triple": True},
}

# Detectors whose base class supplies the precondition.
LGFX_INHERITS = {3139: 3073, 3173: 3073, 3207: 3073}


def clean_ctrl(cmt):
    c = cmt.split(";")[0].strip()
    c = re.sub(r"\s*\(.*\)\s*$", "", c).strip()
    return c if re.match(r"^[\w /+.-]+$", c or "x") else ""


def lgfx_rules(anchors, blocks, gates=None):
    """anchors: {entry index: [line, ...]}, see corpus_anchors."""
    by_line = {b["line"]: b for b in blocks}
    gates = gates or {}
    u = url("lovyangfx", LGFX_FILE)
    out = {}
    for idx, lines in anchors.items():
        rules, before, notes, undetectable = [], [], [], []
        alt = []
        for ln in lines:
            blk = by_line.get(ln)
            if not blk:
                continue
            ov = dict(LGFX_OVERRIDES.get(ln, {}))
            if ln in LGFX_INHERITS:
                ov.setdefault("before", [])
                ov["before"] = ov["before"] + LGFX_OVERRIDES[LGFX_INHERITS[ln]]["before"]
            for r in ov.get("before", []):
                r = dict(r)
                r["source"] = u + "#L%d" % r.pop("line")
                before.append(r)
            for r in ov.get("rules", []):
                r = dict(r)
                r["source"] = u + "#L%d" % r.pop("line")
                rules.append(r)
            if ov.get("note"):
                notes.append(ov["note"])
            t = blk["triple"]
            if not t or ov.get("drop_triple"):
                continue
            cmd, mask, value, cmt, tline = t
            if int(mask, 16) == 0:
                undetectable.append(
                    "LovyanGFX sets no ID check for this detector (%s): the panel "
                    "cannot be read back, so the board is reached only through a "
                    "compile-time LGFX_DEFAULT_BOARD." % (cmt or "id_mask 0"))
                continue
            ctrl = clean_ctrl(cmt)
            r = {"check": "panel-id", "via": "panel-bus", "cmd": hx(cmd),
                 "mask": hx(mask), "value": hx(value)}
            means = ("%s answers the ID read" % ctrl) if ctrl \
                    else "the panel answers the ID read"
            if int(value, 16) == 0 and int(cmd, 16) == 0x04:
                r["and_rddst_nonzero"] = True
                means += ("; and RDDST (0x09) must be non-zero, because an "
                          "all-zero ID is also what a bus with nothing on it "
                          "returns")
                r["guard_source"] = u + "#L782"
            r["means"] = means
            r["source"] = u + "#L%d" % tline
            alt.append(r)
        gate = next((gates[ln] for ln in lines if ln in gates), None)
        if len(alt) == 1:
            rules.insert(0, alt[0])
        elif len(alt) > 1:
            rules.insert(0, {"any_of": alt,
                             "means": "this wiring ships with either panel; the "
                                      "ID read says which"})
        if gate and rules:
            rules.insert(0, gate)
        if not rules and not undetectable:
            continue
        d = {"identifies": "board" if rules else "nothing",
             "basis": "transcribed"}
        if before:
            d["before"] = before
        if rules:
            d["rules"] = rules
        if undetectable:
            notes = undetectable + notes
        if notes:
            d["note"] = " ".join(notes)
        d["source"] = u + "#L%d" % lines[0]
        out[idx] = d
    return out


# On classic ESP32, LovyanGFX does not walk one candidate list. It reads the
# package out of efuse and picks a list per package, so a PICO-D4 board is
# never even offered a WROVER board's test. PROBING.md 3.2 calls this the
# strongest single discriminator available, and it costs one efuse read.
#
# Recorded with the EFUSE_RD_CHIP_VER_PKG_* names the source uses rather than
# numbers: the numeric encoding lives in the SDK, and transcribing a constant
# we did not read would be exactly the guess this file refuses to make.
LGFX_PKG_LISTS = {
    "detector_list_D0WDQ5": ("EFUSE_RD_CHIP_VER_PKG_ESP32D0WDQ5", 3632, ""),
    "detector_list_D0WDQ6": ("EFUSE_RD_CHIP_VER_PKG_ESP32D0WDQ6", 3636, ""),
    "detector_list_PICO_D4": ("EFUSE_RD_CHIP_VER_PKG_ESP32PICOD4", 3641,
                              " This is also the switch's default branch, so "
                              "the list runs for any package not named."),
    "detector_list_PICO_V3": ("6", 3645,
                              " LovyanGFX writes the bare literal 6 here, with "
                              "no named constant; transcribed as written."),
}


def lgfx_package_gates(src, blocks):
    """{struct line: efuse check} - which chip packages LovyanGFX will even
    consider a detector on."""
    lines = src.splitlines()
    inst = {}
    for ln in lines:
        m = re.match(r"\s*static constexpr const (_detector_\w+_t)\s+(detector_\w+);", ln)
        if m:
            inst[m.group(2)] = m.group(1)
    struct_line = {b["struct"]: b["line"] for b in blocks}

    seen, unmatched = {}, []
    for i, ln in enumerate(lines):
        m = re.match(r"\s*static constexpr const _detector_t\* (detector_list_\w+)\[\]", ln)
        if not m or m.group(1) not in LGFX_PKG_LISTS:
            continue
        pkg, sw, extra = LGFX_PKG_LISTS[m.group(1)]
        for j in range(i, len(lines)):
            if "nullptr" in lines[j]:
                break
            e = re.match(r"\s*&(detector_\w+),", lines[j])
            if not e:
                continue
            st = inst.get(e.group(1))
            line = struct_line.get(st) if st else None
            if line is None:
                unmatched.append(e.group(1))
                continue
            seen.setdefault(line, ([], i + 1, extra))[0].append(pkg)
    if unmatched:
        print("  note: %d list entries had no struct and were skipped: %s"
              % (len(unmatched), ", ".join(sorted(set(unmatched)))), file=sys.stderr)
    u = url("lovyangfx", LGFX_FILE)
    out = {}
    for line, (pkgs, listline, extra) in seen.items():
        out[line] = {
            "check": "efuse-pkg-ver", "value_any": sorted(set(pkgs)),
            "means": "the chip package efuse says this board is possible at all; "
                     "LovyanGFX offers this test on no other package" + extra,
            "source": u + "#L%d" % listline,
            "switch_source": u + "#L3630",
        }
    return out


# ------------------------------------------------------------------ esp-bsp
# esp-bsp does far less detecting than LovyanGFX - most BSPs state their board
# rather than test for it - but where it does test, the test is Espressif's
# own and worth having. Each was read at the line cited.
BSP = {
    "esp-box-3": {
        "basis": "transcribed",
        "identifies": "panel-variant",
        "rules": [
            {"check": "i2c-ack", "sda": 8, "scl": 18, "addr": "0x24",
             "means": "a TT21100 touch controller answers, which on this board "
                      "means the ST7789 panel; its absence means ILI9341",
             "source": url("esp-bsp", "bsp/esp-box-3/esp-box-3.c", 602)},
        ],
        "note": "The BSP also picks the touch driver by address: GT911 at 0x5D, "
                "then 0x14, then TT21100 at 0x24.",
        "source": url("esp-bsp", "bsp/esp-box-3/esp-box-3.c", 716, 723),
    },
    "esp32_s3_lcd_ev_board": {
        "basis": "transcribed",
        "identifies": "board-revision",
        "rules": [
            {"check": "i2c-ack", "sda": 8, "scl": 18, "addr": "0x38",
             "means": "FT5x06 answers - sub-board 2, a 480x480 GC9503 panel",
             "source": url("esp-bsp", "bsp/esp32_s3_lcd_ev_board/src/bsp_probe.c", 57)},
        ],
        "note": "The same probe reads GT1151 at 0x14 instead for sub-board 3, an "
                "800x480 ST7262 panel, so the two sub-boards are told apart by "
                "touch address alone. The module is separately identified by "
                "PSRAM size (>8 MB means R16), and the R16 module moves the I2C "
                "bus to sda 47 / scl 48.",
        "source": url("esp-bsp", "bsp/esp32_s3_lcd_ev_board/src/bsp_probe.c", 39, 79),
    },
    "esp32_s3_korvo_2": {
        "basis": "transcribed",
        "identifies": "panel-variant",
        "rules": [
            {"check": "i2c-ack", "sda": 17, "scl": 18, "addr": "0x5D",
             "means": "GT911 answers; a TT21100 at 0x24 is the alternative this "
                      "board also ships with",
             "source": url("esp-bsp", "bsp/esp32_s3_korvo_2/src/bsp_display.c", 236)},
        ],
        "note": "The IO expander is probed the same way: TCA9554A first, then "
                "TCA9554, at bsp_io_expander.c#L24.",
        "source": url("esp-bsp", "bsp/esp32_s3_korvo_2/src/bsp_display.c", 236, 242),
    },
    "m5stack_tab5": {
        "basis": "transcribed",
        "identifies": "board-revision",
        "rules": [
            {"check": "i2c-ack", "sda": 31, "scl": 32, "addr": "0x14",
             "means": "GT911 at its backup address answers - board version 1, "
                      "an ILI9881C panel",
             "source": url("esp-bsp", "bsp/m5stack_tab5/src/bsp_display.c", 184)},
        ],
        "note": "Version 2 is identified instead by an ST7123 that answers and "
                "reports a firmware version; its I2C address is defined in an "
                "external component rather than in esp-bsp, so it is not "
                "recorded here rather than guessed.",
        "source": url("esp-bsp", "bsp/m5stack_tab5/src/bsp_display.c", 156, 190),
    },
}


# ------------------------------------------------------- Sunton / smartdisplay
# esp32-smartdisplay selects its board entirely from -D build flags; there is
# no runtime test anywhere in src/. That is a real answer, not a gap: the
# family it covers contains boards that are genuinely indistinguishable, and
# the flags are how the vendor works around that. Recording *which* boards
# collide is the useful part.
def sunton_ambiguity(boards):
    """Group corpus entries whose entire observable I2C signature is equal."""
    groups = {}
    for b in boards:
        t = b.get("touch") or {}
        if not isinstance(t.get("sda"), int) or not t.get("controller"):
            continue
        key = (t.get("controller"), t.get("sda"), t.get("scl"),
               t.get("int"), t.get("rst"))
        groups.setdefault(key, []).append(b["id"])
    return {k: v for k, v in groups.items() if len(v) > 1}


# ------------------------------------------------------------------ patching

def corpus_anchors(boards, needle, fname):
    """{entry index: [line, ...]} from the corpus's own source URLs, so the
    map from board to detector is the original harvest's and not ours.

    Indexed rather than keyed by id because three ids appear twice - a
    conflict_group deliberately keeps two sources' view of one board - and
    only the entry that cites a detector should be given that detector's
    rule."""
    out = {}
    for i, b in enumerate(boards):
        s = b.get("source") or []
        if isinstance(s, str):
            s = [s]
        lines = []
        for u2 in s:
            if needle in u2 and fname in u2 and "#L" in u2:
                lines.append(int(u2.rsplit("#L", 1)[1].split("-")[0]))
        if lines:
            out[i] = sorted(set(lines))
    return out


def render(detect):
    txt = yaml.dump({"detect": detect}, sort_keys=False, width=104,
                    allow_unicode=True, default_flow_style=False)
    return ["  " + l if l.strip() else l for l in txt.splitlines()]


def patch(raw, additions):
    """Insert each detect block at the end of its entry. Existing lines are
    never rewritten - the corpus is 145 kB of somebody else's formatting and
    a reformat would bury the change."""
    lines = raw.splitlines()
    starts = [i for i, l in enumerate(lines) if re.match(r"^- id: \S+\s*$", l)]
    out, cursor, done = [], 0, 0
    for n, i in enumerate(starts):
        if n not in additions:
            continue
        end = starts[n + 1] if n + 1 < len(starts) else len(lines)
        while end > i + 1 and not lines[end - 1].strip():
            end -= 1
        # Idempotent: a detect: block from a previous run is replaced, not
        # appended to. YAML would keep the later of two duplicate keys and
        # nothing would look wrong.
        keep = end
        for k in range(i, end):
            if lines[k] == "  detect:":
                keep = k
                break
        out += lines[cursor:keep]
        out += render(additions[n])
        cursor = end
        done += 1
    out += lines[cursor:]
    return "\n".join(out) + "\n", done


# -------------------------------------------------------------- measurement

def touch_signature(b):
    t = b.get("touch") or {}
    if not t.get("controller") or not isinstance(t.get("sda"), int):
        return None
    return ("touch", t["controller"], t["sda"], t.get("scl"))


def detect_signature(b):
    d = b.get("detect") or {}
    rules = d.get("rules")
    if not rules:
        return None
    def norm(r):
        if "any_of" in r:
            return "any_of(%s)" % "|".join(sorted(norm(x) for x in r["any_of"]))
        return repr(sorted((k, str(v)) for k, v in r.items()
                           if k not in ("means", "source")))
    # Only the lines the test *drives*: two boards clock the same command
    # onto the same pins whether or not one of them also routes MISO, so
    # including MISO here would hide a collision behind a read-path detail.
    pins = b.get("pins") or {}
    bus = tuple(sorted((k, v) for k, v in pins.items()
                       if k in ("mosi", "sck", "cs", "dc", "wr")
                       and isinstance(v, int)))
    return ("detect", bus, tuple(sorted(norm(r) for r in rules)))


def measure(boards, label, only=None):
    if only:
        boards = [b for b in boards if (b.get("panel") or {}).get("bus") == only]
    def count(fn):
        sigs = {}
        for b in boards:
            s = fn(b)
            if s:
                sigs.setdefault(s, []).append(b["id"])
        have = sum(len(v) for v in sigs.values())
        uniq = sum(1 for v in sigs.values() if len(v) == 1)
        return have, uniq, sigs
    th, tu, _ = count(touch_signature)
    dh, du, dsig = count(detect_signature)
    both = {b["id"] for b in boards
            if touch_signature(b) or detect_signature(b)}
    print(f"--- {label} ({len(boards)} boards)")
    print(f"    I2C touch signature:      {th:3d} have, {tu:3d} unique in corpus")
    print(f"    published detect rule:    {dh:3d} have, {du:3d} unique in corpus")
    print(f"    any discriminator at all: {len(both):3d}")
    return dsig


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--src", default="/tmp/harvest",
                    help="directory holding the pinned upstream checkouts")
    ap.add_argument("--check", action="store_true", help="report, do not write")
    ap.add_argument("--measure", action="store_true", help="measure only")
    args = ap.parse_args()

    raw = CORPUS.read_text()
    data = yaml.safe_load(raw)
    boards = data["boards"]

    print("MEASURED" if args.measure else "BEFORE")
    measure(boards, "the corpus as it stands")
    measure(boards, "the RGB slice", only="rgb")

    if args.measure:
        return 0

    hpp = pathlib.Path(args.src) / "lovyangfx" / LGFX_FILE
    if not hpp.exists():
        print(f"missing {hpp} - clone {PINS['lovyangfx'][0]} at "
              f"{PINS['lovyangfx'][1]} under --src", file=sys.stderr)
        return 2
    blocks = lgfx_blocks(hpp.read_text(encoding="utf-8"))
    anchors = corpus_anchors(boards, "LovyanGFX", "LGFX_AutoDetect_ESP32_all.hpp")
    additions = lgfx_rules(anchors, blocks,
                           lgfx_package_gates(hpp.read_text(encoding="utf-8"),
                                              blocks))

    where = {}
    for i, b in enumerate(boards):
        where.setdefault(b["id"], []).append(i)
    for bid, d in BSP.items():
        for i in where.get(bid, []):
            additions.setdefault(i, dict(d))

    # Boards that no published source separates. Recorded on the entries
    # themselves, so a reader meeting one is told, rather than finding out by
    # running a probe that cannot conclude. This grouping is ours - computed
    # by comparing corpus entries, not read anywhere - hence basis: derived.
    # Only among entries that have no rule of their own. A board with a
    # published test is not ambiguous with anything its test excludes, however
    # alike the two look on the touch bus - the Makerfabs S3 boards share a
    # touch wiring and are separated cleanly by their panel ID.
    has_rule = {boards[i]["id"] for i in additions if additions[i].get("rules")}
    for ids in sunton_ambiguity(boards).values():
        ids = sorted(set(ids) - has_rule)
        if len(ids) < 2:
            continue
        for bid in ids:
            others = [x for x in ids if x != bid]
            if not others:
                continue
            for i in where[bid]:
                d = additions.setdefault(
                    i, {"identifies": "family", "basis": "derived"})
                d["ambiguous_with"] = others
                d["note"] = ((d.get("note", "") + " ").strip() + " " +
                             "Every touch field this corpus records is equal "
                             "across these entries - same controller at the "
                             "same address on the same pins, same INT and RST. "
                             "esp32-smartdisplay picks between them with a -D "
                             "build flag because there is nothing to test."
                             ).strip()
                d.setdefault("source",
                             url("smartdisplay", "src/esp32_smartdisplay.c"))

    for i, d in additions.items():
        boards[i]["detect"] = d

    # A predicate that two entries publish identically names a family, not a
    # board, however confidently it was transcribed. Earned rather than
    # asserted: identifies: board survives only where nothing else matches it.
    same = {}
    for i in additions:
        sig = detect_signature(boards[i])
        if sig:
            same.setdefault(sig, []).append(i)
    for group in same.values():
        names = {boards[i]["id"] for i in group}
        if len(names) < 2:
            continue
        for i in group:
            d = additions[i]
            d["identifies"] = "family"
            d["ambiguous_with"] = sorted(
                set(d.get("ambiguous_with", [])) | (names - {boards[i]["id"]}))
            d["note"] = ((d.get("note", "") + " ").strip() + " " +
                         "These entries publish the same test on the same bus "
                         "pins, so a pass names the group and not the board."
                         ).strip()

    print("\nAFTER")
    measure(boards, "corpus with detection rules")
    measure(boards, "the RGB slice", only="rgb")

    new, n = patch(raw, additions)
    if args.check:
        print(f"\n--check: would add detect: to {n} entries "
              f"({len(new.splitlines()) - len(raw.splitlines())} lines)")
        return 0
    check = yaml.safe_load(new)
    assert len(check["boards"]) == len(boards), "entry count changed"
    for a, b in zip(check["boards"], boards):
        assert a["id"] == b["id"], "order changed"
        for k, v in b.items():
            if k != "detect":
                assert a.get(k) == v, f"{a['id']}: {k} changed"
    CORPUS.write_text(new)
    print(f"\nwrote {CORPUS.relative_to(ROOT)}: detect: added to {n} entries")
    return 0


if __name__ == "__main__":
    sys.exit(main())
