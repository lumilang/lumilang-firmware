#!/usr/bin/env python3
"""test_display_test - the display test screen (UI-118): its behaviour, and its documents drawn by host LVGL and read pixel by pixel.

    python3 panel/test/test_display_test.py [--mutants] [--out DIR] [--no-pool]

1. Builds test_display_test.c with panel/main/display_test.c, board_io's letter table, gesture.c and its wake-source table, lumilang faked, and runs
   it: the verbs, the strip, keys, the awake hold, the 10 minute cap, a refused mode, who may open it.
2. Checks display_test.o names no NVS, config or settings symbol: entering, running and leaving it writes nothing.
2b. Builds test_display_size.c on the records build with LUMILANG_DENSITY: the size it writes for is in document pixels.
3. Renders each mode's document with harness.py's tier-2 renderer (real LVGL and lumilang) at 480x480 and 240x240 round
   and reads the pixels against the register's rules: frame, grid, ticks, F, circle, bars at a given uptime, colours,
   burst's two tones, ghost's box and 1 px patches, light's steps, and the strip's controls on a rectangular and a round glass.
4. Pool: each mode with its strip, the pool its render holds above the renderer's boot, under the 8 KB (32 KB pool class)
   cap. Host tier, the 96 KB pool.
5. --mutants plants each slip of MUTANTS into a copy of display_test.c; the test must go red for every one.
--out keeps each picture as a PNG. Exit 0 passed, 1 failed, 2 could not build.

@req UI-118
"""
import json
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT / "plugin" / "host"), str(ROOT / "lumilang")]
import harness  # noqa: E402
import lumilang_cc  # noqa: E402
from displaysim import read_png  # noqa: E402

MAIN = ROOT / "panel" / "main"
CARRIER = "clock-faces"   # any app: the renderer draws the --doc given in place of its view
POOL_CAP_BYTES = 8192
WHITE, GREY = 0xFFFF, 0x9492   # RGB565 of #ffffff and #909090
SPEEDS = (60, 180, 540)
BAR_WIDTH = 12
COLOUR_BARS = (0xFFFFFF, 0xFFFF00, 0x00FFFF, 0x00FF00, 0xFF00FF, 0xFF0000, 0x0000FF, 0x000000)
BURST_MS = 33
FLASH_LUMINANCE = 0.10   # WCAG 2.3.1's general flash: a change of 10 % of the maximum relative luminance
PATCH_SIDE_480 = 51      # 8 mm at 160 dpi, rounded up
ROUND_DPI, ROUND_TARGET, ROUND_GAP = 188, 52, 15   # a 1.28" round glass: TOUCH.md's 7 mm and 2 mm
FORBIDDEN_SYMBOL = re.compile(r"nvs|panel_config|panel_settings|panel_pref|screen_confirm")
MUTANTS = (
    ("red and blue bars exchanged", '"ff0000", "0000ff", "000000"}', '"0000ff", "ff0000", "000000"}'),
    ("the fastest bar slower", "{60, 180, 540}", "{60, 180, 360}"),
    ("the frame inside the edge", '\\"class\\":\\"frame\\",\\"width\\":\\"100%%\\"', '\\"class\\":\\"frame\\",\\"width\\":\\"98%%\\"'),
    ("the grid every 33 px", "#define GRID_STEP 32", "#define GRID_STEP 33"),
    ("no circle on a round glass", "    if (round) {\n        int side", "    if (0) {\n        int side"),
    ("the F one row low", "letter[part].x, letter[part].y,", "letter[part].x, letter[part].y + 1,"),
    ("the strip never hides", "(int32_t) (now_ms - s_strip_until) >= 0", "0"),
    ("dim and off allowed", "wake->seen_ms = now_ms;", "(void) wake;"),
    ("no cap", "now_ms - s_started_at >= DISPLAY_TEST_CAP_MS", "now_ms - s_started_at >= 100 * DISPLAY_TEST_CAP_MS"),
    ("a refused mode said to be up", "        return false;\n    }\n    if (!was_up)", "        return true;\n    }\n    if (!was_up)"),
    ("act leaves where back exists", "if (!can_back) {\n            display_test_stop();", "if (can_back) {\n            display_test_stop();"),
    ("next goes backwards", "display_test_request(mode_after(s_mode, 1));\n        break;\n    case KR_PREV",
     "display_test_request(mode_after(s_mode, -1));\n        break;\n    case KR_PREV"),
    ("the strip's next ignored", '!strcmp(action, "next")', '!strcmp(action, "nxt")'),
    ("burst tones far apart", '{"181818", "303030"}', '{"181818", "ffffff"}'),
    ("burst never changes tone", 'wrap(g.uptime, %d) < %d', 'wrap(g.uptime, %d) < 2 * %d'),
    ("the checker two pixels wide", "(x + y) % 2 == 0", "(x / 2 + y / 2) % 2 == 0"),
    ("the checker never inverted", "patch(out, PATTERN_CHECKER, s_phase == 3,", "patch(out, PATTERN_CHECKER, false,"),
    ("base64 padding one character early", "bool padding = first + (size_t) character > bytes;", "bool padding = first + (size_t) character >= bytes;"),
    ("ghost's box a ninth", "box(out, \"white\", out->width / 4, out->height / 4, out->width / 2, out->height / 2);",
     "box(out, \"white\", out->width / 3, out->height / 3, out->width / 3, out->height / 3);"),
    ("a grey step off", "int level = step * 255 / (STEP_COUNT - 1);", "int level = step * 16;"),
    ("light's half grey too dark", '"808080"}', '"707070"}'),
    ("phases never step", "PHASE_COUNTS[s_mode] > 1 && now_ms", "PHASE_COUNTS[s_mode] > 9 && now_ms"),
    ("a round glass keeps three controls", "if (out->round) {   /* one glyph each", "if (0) {   /* one glyph each"),
    ("round controls under 7 mm", "#define ROUND_TARGET_MILLIMETRES 7", "#define ROUND_TARGET_MILLIMETRES 6"),
)


class Failures:
    def __init__(self, quiet=False):
        self.count, self.quiet = 0, quiet

    def expect(self, ok, what):
        if not self.quiet:
            print(("ok    " if ok else "FAIL  ") + what)
        self.count += not ok


def build(display_test_source, name):
    """The behaviour test around `display_test_source`; the sources a mutant leaves alone compile once, under the test's own name."""
    executable = harness.BUILD / name
    flags = ([harness.OPT, "-std=gnu17", "-g", f"-I{MAIN}", f"-I{ROOT / 'components' / 'board_io' / 'include'}",
              f"-I{harness.HOST / 'shim'}"] + [f"-I{path}" for path in harness.ENGINE_INCS] + harness.lv_flags())
    fixed = [ROOT / "panel" / "test" / "test_display_test.c", ROOT / "components" / "board_io" / "board_io_letter.c", MAIN / "gesture.c",
             MAIN / "wake_source.c"]
    objects, _ = harness.compile_all([(path, "test_display_test__" + path.stem) for path in fixed], flags,
                                     harness.BUILD / "object_file-test_display_test", "test_display_test")
    own, _ = harness.compile_all([(display_test_source, name + "__display_test")], flags, harness.BUILD / ("object_file-" + name), name)
    harness.link(objects + own, executable)
    return executable, own


def run(executable, *args):
    return subprocess.run([str(executable), *map(str, args)], capture_output=True, text=True)


def undefined_symbols(object_file):
    result = subprocess.run(["nm", "-u", str(object_file)], capture_output=True, text=True)
    if result.returncode:
        sys.exit(f"test_display_test: nm could not read {object_file}: {result.stderr}")
    return [line.split()[-1] for line in result.stdout.splitlines()]


def rgb565(rgb):
    return ((rgb >> 19) & 0x1F) << 11 | ((rgb >> 10) & 0x3F) << 5 | (rgb >> 3) & 0x1F


class Picture:
    """One render: its RGB565 pixels, and the pool lines the renderer printed."""

    def __init__(self, path, stdout):
        self.width, self.height, self.rows = read_png(path)
        self.planted = {}
        self.pool = {line["tag"]: line for line in (json.loads(text[6:]) for text in stdout.splitlines() if text.startswith("@@MEM "))}

    def __call__(self, x, y):
        if (x, y) in self.planted:
            return self.planted[x, y]
        row = self.rows[y]
        return (round(row[3 * x] * 31 / 255) << 11) | (round(row[3 * x + 1] * 63 / 255) << 5) | round(row[3 * x + 2] * 31 / 255)

    def row(self, y):
        return [self(x, y) for x in range(self.width)] if any(planted_y == y for _, planted_y in self.planted) else [
            (round(red * 31 / 255) << 11) | (round(green * 63 / 255) << 5) | round(blue * 31 / 255)
            for red, green, blue in zip(self.rows[y][0::3], self.rows[y][1::3], self.rows[y][2::3])]

    def plant(self, x, y):
        """One wrong pixel, to show a check can fail."""
        self.planted[x, y] = self(x, y) ^ 0xFFFF


class Renders:
    def __init__(self, executable, scratch, out):
        self.executable, self.scratch, self.out = executable, Path(scratch), out
        self.draw = harness.renderer(CARRIER, "--size", "480x480", "--dpi", "160")

    def picture(self, mode, side, shape="rect", strip=False, tick=1000, phase=0, dpi=160):
        document = run(self.executable, "--document", mode, side, side, shape, *(["strip"] if strip else []), f"phase={phase}",
                       f"dpi={dpi}")
        if document.returncode:
            return None
        name = f"{mode}{phase}-{side}{'-round' if shape == 'round' else ''}{'-strip' if strip else ''}-{dpi}-{tick}"
        source = self.scratch / f"{name}.json"
        source.write_text(document.stdout)
        result = self.draw("--doc", str(source), "--size", f"{side}x{side}", "--shape", shape, "--tick", str(tick),
                           "--dpi", str(dpi), "--png", str(self.scratch / name))
        png = self.scratch / f"{name}-{side}x{side}.png"
        if result.returncode or not png.exists():
            print(result.stdout[-600:] + result.stderr[-600:])
            return None
        if self.out:
            self.out.mkdir(parents=True, exist_ok=True)
            shutil.copy(png, self.out / f"{name}.png")
        return Picture(png, result.stdout)

    def letter(self, side):
        lines = run(self.executable, "--letter", side, side).stdout.split("\n")
        return [tuple(map(int, line.split())) for line in lines if line.strip()]


def covered(rectangles, x, y):
    return any(left <= x < left + width and top <= y < top + height for left, top, width, height in rectangles)


def align_misses(picture, letter):
    """Every pixel of a rectangular align picture, from the register's rules alone."""
    width, height, misses = picture.width, picture.height, 0
    for y in range(height):
        want = [GREY] * width if y % 32 == 0 else [GREY if x % 32 == 0 else 0 for x in range(width)]
        want[0] = want[-1] = WHITE
        if y in (0, height - 1):
            want = [WHITE] * width
        if y < 8 or y >= height - 8:
            want[:8] = want[-8:] = [WHITE] * 8
        for left, top, part_width, part_height in letter:
            if top <= y < top + part_height:
                want[left:left + part_width] = [WHITE] * part_width
        misses += sum(seen != wanted for seen, wanted in zip(picture.row(y), want))
    return misses


def check_align(renders, check):
    picture = renders.picture("align", 480)
    if not picture:
        return check.expect(False, "align 480x480 renders")
    misses = align_misses(picture, renders.letter(480))
    check.expect(misses == 0, f"align 480x480: frame, ticks, 32 px grid and the F on every pixel the register names ({misses} missed)")
    picture.plant(100, 100)
    check.expect(align_misses(picture, renders.letter(480)) == misses + 1, "align: the pixel check can fail: one wrong pixel is one miss")
    picture = renders.picture("align", 240, "round")
    if not picture:
        return check.expect(False, "align 240 round renders")
    edge = all(picture(index, 0) == WHITE and picture(index, 239) == WHITE and picture(0, index) == WHITE and picture(239, index) == WHITE
               for index in range(240))
    check.expect(edge, "align 240 round: the frame is on the edge pixels")
    letter = renders.letter(240)
    check.expect(all(picture(x, y) == WHITE for y in range(240) for x in range(240) if covered(letter, x, y)),
                 "align 240 round: the F is white where board_io_letter_rects puts it")
    check.expect(any(picture(120 + 83 + step, 120 + 83 + step) > 0x4000 for step in range(6)), "align 240 round: a circle crosses the diagonal")
    check.expect(picture(117, 2) == WHITE and picture(2, 117) == WHITE and picture(2, 2) != WHITE,
                 "align 240 round: ticks at the middle of the edges, none in the corner")


def motion_misses(picture, tick, row=300):
    """Row `row` against the frame and the three bars where speed x uptime puts them; a bar's edge pixel may round either way."""
    bars = [speed * tick / 1000 % (picture.width + BAR_WIDTH) - BAR_WIDTH for speed in SPEEDS]
    misses = 0
    for x in range(picture.width):
        if any(abs(x - left) < 1 or abs(x - (left + BAR_WIDTH)) < 1 for left in bars):
            continue
        white = x in (0, picture.width - 1) or any(left <= x < left + BAR_WIDTH for left in bars)
        misses += (picture(x, row) == WHITE) != white
    return misses


def check_motion(renders, check):
    misses = 0
    for tick in (250, 500, 800, 61_000):
        picture = renders.picture("motion", 480, tick=tick)
        if not picture:
            return check.expect(False, f"motion renders at {tick} ms")
        misses += motion_misses(picture, tick)
    check.expect(misses == 0, "motion: three 12 px bars where 60, 180 and 540 px a second put them at 250, 500, 800 and 61000 ms"
                 f" of uptime, over the still frame ({misses} pixels missed)")
    before = motion_misses(picture, 61_000)
    picture.plant(240, 300)
    check.expect(motion_misses(picture, 61_000) == before + 1, "motion: the row check can fail: one wrong pixel is one miss")


def swap_red_blue(colour):
    return ((colour & 0x1F) << 11) | (colour & 0x07E0) | (colour >> 11)


def check_colour(renders, check):
    picture = renders.picture("colour", 480)
    if not picture:
        return check.expect(False, "colour renders")
    seen = [picture(bar * 60 + 30, 100) for bar in range(8)]
    misses = sum(colour != rgb565(want) for colour, want in zip(seen, COLOUR_BARS))
    check.expect(misses == 0, "colour: eight bars read white, yellow, cyan, green, magenta, red, blue, black")
    swapped = sum(swap_red_blue(colour) != rgb565(want) for colour, want in zip(seen, COLOUR_BARS))
    check.expect(swapped == 4, "colour: a planted red/blue swap fails the check (yellow, cyan, magenta, red and blue move: 4 differ)")
    shifts = ((11, 0x1F), (5, 0x3F), (0, 0x1F), (0, 0x1F))
    for ramp, (shift, mask) in enumerate(shifts):
        y = 288 + ramp * 48 + 24
        channel = [(picture(x, y) >> shift) & mask for x in range(2, 478)]
        ordered = all(right >= left for left, right in zip(channel, channel[1:]))
        check.expect(ordered and channel[0] <= 1 and channel[-1] >= mask - 2,
                     f"colour: ramp {ramp} rises from dark to full across the glass ({channel[0]} to {channel[-1]})")


def luminance(colour):
    """WCAG relative luminance of an RGB565 pixel."""
    def linear(channel):
        return channel / 12.92 if channel <= 0.03928 else ((channel + 0.055) / 1.055) ** 2.4
    red, green, blue = (colour >> 11) / 31, (colour >> 5 & 0x3F) / 63, (colour & 0x1F) / 31
    return 0.2126 * linear(red) + 0.7152 * linear(green) + 0.0722 * linear(blue)


def check_burst(renders, check):
    tones = []
    for tick in (1000, 1000 + BURST_MS):
        picture = renders.picture("burst", 480, tick=tick)
        if not picture:
            return check.expect(False, f"burst renders at {tick} ms")
        bars = [speed * tick / 1000 % (480 + BAR_WIDTH) - BAR_WIDTH for speed in SPEEDS]
        x = next(x for x in range(100, 480, 50) if all(x < left - 2 or x > left + BAR_WIDTH + 2 for left in bars))
        tones.append(picture(x, 300))
        misses = motion_misses(picture, tick)
        check.expect(misses == 0, f"burst at {tick} ms: motion's bars where their speeds put them ({misses} pixels missed)")
    step = abs(luminance(tones[0]) - luminance(tones[1]))
    check.expect(tones[0] != tones[1] and tones[0] != 0 and step < FLASH_LUMINANCE,
                 f"burst: the field changes tone {BURST_MS} ms later, by {step:.3f} of luminance, under a flash ({FLASH_LUMINANCE})")


def pattern_misses(picture, lit, rows):
    """Pixels in `rows` that are not white where `lit(x, y)` and black elsewhere."""
    return sum((picture(x, y) == WHITE) != lit(x, y) or picture(x, y) not in (0, WHITE) for y in rows for x in range(picture.width))


def check_ghost(renders, check):
    picture = renders.picture("ghost", 480, strip=True)
    if not picture:
        return check.expect(False, "ghost renders")
    misses = pattern_misses(picture, lambda x, y: 120 <= x < 360 and 120 <= y < 360, range(400))
    check.expect(misses == 0, f"ghost first: a white box of a quarter of the area in the middle, black around it ({misses} missed)")
    picture = renders.picture("ghost", 480, phase=1)
    misses = pattern_misses(picture, lambda x, y: False, range(480)) if picture else -1
    check.expect(misses == 0, f"ghost at 4 s: the whole glass black ({misses} missed)")
    side, top = PATCH_SIDE_480, (480 - PATCH_SIDE_480) // 2
    checker, pairs = 240 - side - side // 4, 240 + side // 4

    def lit(x, y, inverse):
        if top <= y < top + side and checker <= x < checker + side:
            return ((x - checker + y - top) % 2 == 0) != inverse
        if top <= y < top + side and pairs <= x < pairs + side:
            return ((y - top) // 2 % 2 == 0) != inverse
        return False
    for phase, inverse in ((2, False), (3, True)):
        picture = renders.picture("ghost", 480, phase=phase)
        if not picture:
            return check.expect(False, f"ghost phase {phase} renders")
        misses = pattern_misses(picture, lambda x, y, inverse=inverse: lit(x, y, inverse), range(480))
        check.expect(misses == 0, f"ghost at {phase * 4} s: a {side} px 1 px checker beside row pairs"
                     f"{', inverted' if inverse else ''}, every pixel ({misses} missed)")
    picture.plant(checker, top)
    check.expect(pattern_misses(picture, lambda x, y: lit(x, y, True), range(480)) == misses + 1,
                 "ghost: the patch check can fail: one wrong pixel is one miss")


def check_light(renders, check):
    picture = renders.picture("light", 480, strip=True)
    if not picture:
        return check.expect(False, "light renders")
    misses = sum(picture(step * 30 + 15, 200) != rgb565(step * 17 * 0x010101) for step in range(16))
    check.expect(misses == 0, f"light first: sixteen grey steps from black to white ({misses} wrong)")
    for phase, colour in ((1, 0x000000), (2, 0xFFFFFF), (3, 0x808080)):
        picture = renders.picture("light", 480, phase=phase)
        misses = sum(picture(x, y) != rgb565(colour) for y in range(0, 480, 7) for x in range(480)) if picture else -1
        check.expect(misses == 0, f"light at {phase * 4} s: the whole glass #{colour:06x} ({misses} missed)")


def runs_of(row):
    """(start, length) of each run of True in `row`."""
    runs, start = [], None
    for x, on in enumerate(row + [False]):
        if on and start is None:
            start = x
        elif not on and start is not None:
            runs.append((start, x - start))
            start = None
    return runs


def controls(picture, top):
    """The strip's controls found along row `top + 2`: their colour and each one's (left, width, height)."""
    key = picture(120 - ROUND_GAP // 2 - ROUND_TARGET // 2, top + 2)
    runs = runs_of([picture(x, top + 2) == key for x in range(picture.width)])
    return key, [(left, width, next((y for y in range(top, picture.height) if picture(left + 2, y) != key), picture.height) - top)
                 for left, width in runs]


def check_round_strip(renders, check):
    """The two controls on a 1.28" round glass: their size, their gap, and every pixel of them on the glass."""
    picture = renders.picture("align", 240, "round", strip=True, dpi=ROUND_DPI)
    if not picture:
        return check.expect(False, "the round strip renders")
    top = 205 - (ROUND_TARGET + 8) + 4    # the inscribed square's bottom, less the strip, plus its padding
    key, found = controls(picture, top)
    corners = [(x, y) for left, width, _ in found for x in (left, left + width - 1) for y in (top, top + ROUND_TARGET - 1)]
    inside = all((x - 119.5) ** 2 + (y - 119.5) ** 2 <= 120 ** 2 for x, y in corners)
    gap = found[1][0] - found[0][0] - found[0][1] if len(found) == 2 else 0
    sized = all(min(width, height) >= ROUND_TARGET for _, width, height in found)
    check.expect(len(found) == 2 and sized and gap >= ROUND_GAP and inside and key not in (0, WHITE, GREY),
                 f"round strip: two controls of at least 7 mm ({ROUND_TARGET} px), {ROUND_GAP} px apart, on the glass "
                 f"(left, width, height: {found}; gap {gap})")


def check_strip(renders, check):
    picture = renders.picture("align", 480, strip=True)
    if not picture:
        return check.expect(False, "the strip renders")
    left, top = 4, 480 - 4 - 63   # the previous control's corner: the strip's padding in from its bottom left
    key = picture(left + 2, top + 2)
    width = next((x for x in range(left + 2, 480) if picture(x, top + 2) != key), 480) - left
    height = next((y for y in range(top + 2, 480) if picture(left + 2, y) != key), 480) - top
    check.expect(key not in (0, WHITE, GREY) and width >= 63 and height >= 63,
                 f"strip: its controls are at least 10 mm, 63 px at 160 dpi ({width}x{height})")


def check_pool(renders, check):
    for (mode, phase), (side, shape) in ((mode, size) for mode in (("align", 0), ("motion", 0), ("colour", 0), ("burst", 0),
                                                                     ("ghost", 0), ("ghost", 2), ("light", 0), ("light", 3))
                                         for size in ((480, "rect"), (240, "round"))):
        picture = renders.picture(mode, side, shape, strip=True, phase=phase, dpi=ROUND_DPI if shape == "round" else 160)
        pool = picture.pool if picture else {}
        if "boot" not in pool or "drawn" not in pool:
            check.expect(False, f"pool {mode} {side} {shape}: the renderer printed no pool lines")
            continue
        peak = pool["drawn"]["max_used"] - pool["boot"]["used"]
        held = pool["drawn"]["used"] - pool["boot"]["used"]
        check.expect(peak <= POOL_CAP_BYTES, f"pool {mode} phase {phase} {side}x{side} {shape}: peak {peak} B, held {held} B above"
                     f" the boot (cap {POOL_CAP_BYTES})")


def check_density_size(check):
    """The size the test writes its picture for is the document's: on a 2x panel (Android) the display's halved."""
    code = lumilang_cc.run("test_display_size", __doc__, records=True, cflags=harness.DENSITY_FLAGS,
                           extra=[(face, []) for face in harness.hidpi_sources()])   # LUMILANG_DENSITY links the 2x faces
    check.expect(code == 0, "lumilang_display_size: document pixels at density 1 and 2 (test_display_size.c)")


def behaviour(executable, check):
    result = run(executable)
    if not check.quiet:
        print(result.stdout + result.stderr, end="")
    check.expect(result.returncode == 0, "the behaviour test passes")


def pictures(renders, check):
    check_align(renders, check)
    check_motion(renders, check)
    check_colour(renders, check)
    check_burst(renders, check)
    check_ghost(renders, check)
    check_light(renders, check)
    check_strip(renders, check)
    check_round_strip(renders, check)


def mutant_check(scratch, renders):
    fails = 0
    source = (MAIN / "display_test.c").read_text()
    for index, (what, old, new) in enumerate(MUTANTS):
        if old not in source:
            print(f"FAIL  mutant '{what}': its line is not in display_test.c any more")
            fails += 1
            continue
        copy = Path(scratch) / "display_test.c"
        copy.write_text(source.replace(old, new, 1))
        try:
            executable, _ = build(copy, f"display_test_mutant{index}")
        except harness.Refused as refusal:
            print(f"FAIL  mutant '{what}' does not build: {refusal}")
            fails += 1
            continue
        check = Failures(quiet=True)
        behaviour(executable, check)
        if not check.count:   # a slip the behaviour test already caught needs no render
            renders.executable = executable
            pictures(renders, check)
        print(("ok    " if check.count else "FAIL  ") + f"mutant '{what}': the test goes " + ("red" if check.count else "GREEN"))
        fails += not check.count
    return fails


def main():
    args = sys.argv[1:]
    if "--help" in args or "-h" in args:
        print(__doc__)
        return 0
    out = Path(args[args.index("--out") + 1]) if "--out" in args else None
    try:
        executable, objects = build(MAIN / "display_test.c", "test_display_test")
    except harness.Refused as refusal:
        print(f"test_display_test: could not build: {refusal}", file=sys.stderr)
        return 2
    check = Failures()
    behaviour(executable, check)
    check_density_size(check)
    object_file = objects[0]
    bad = [symbol for symbol in undefined_symbols(object_file) if FORBIDDEN_SYMBOL.search(symbol)]
    check.expect(not bad, f"display_test.o reaches no NVS, config or settings symbol{': ' + ', '.join(bad) if bad else ''}")
    with tempfile.TemporaryDirectory() as scratch:
        renders = Renders(executable, scratch, out)
        pictures(renders, check)
        if "--no-pool" not in args:
            check_pool(renders, check)
        fails = check.count
        if "--mutants" in args:
            fails += mutant_check(scratch, renders)
    print(f"{'FAIL' if fails else 'ok   '} test_display_test: UI-118, {fails} failure(s)")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
