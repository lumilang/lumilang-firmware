#!/usr/bin/env python3
"""pixel_meter_fit - what the pixel meter's counts cost in instructions, fitted on the broad corpus, and how well. @req MEA-8

    pixel_meter_fit.py gen DIR                   the stress corpus as files (the examples need lumilanglib: npm ci), for a lab without it
    pixel_meter_fit.py collect OUT.json [--exe RENDER] [--only RE] [--corpus DIR] [--docs DIR] [-j 4]
    pixel_meter_fit.py fit OUT.json [--write]    prices from two thirds of the documents, the error on the other third
    pixel_meter_fit.py chips OUT.json            host Ir against the QEMU -icount rows on record: C3 and S3 per host instruction
    pixel_meter_fit.py pair OUT.json NAME-@-WxH...  the estimate's change from NAME-before to NAME-after against the measured one
    pixel_meter_fit.py sync                      the engine's prices block from tools/pixel-meter-prices.json

`collect` runs every document of tools/stresscorpus.py (the examples, the patbench patterns, the stress documents; or --corpus DIR, what
`gen` wrote) and every
NAME-WxH.lumi.json of --docs (its own board, `NAME.state.json` beside it) under callgrind, once, at 480x320 in the board's 40-line
bands: the instructions of the first draw (ph_draw) and of the frames after it, with the meter's counts of the same run
(@@PHASES `pixel_meter`). Host x86-64 Ir, not a board's: `chips` carries them to the C3 and the S3 with the QEMU rows on record.
`fit` writes tools/pixel-meter-prices.json and the prices block of lumilang/engine/lumilang_pixel_meter.inc (`--write`); a test holds the two.
Labs only (valgrind); needs a harness tier-2 render or --exe. No instruction count is new except by `collect`.
"""
import argparse
import csv
import hashlib
import json
import os
import re
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import patsweep  # noqa: E402

PRICES = ROOT / "tools" / "pixel-meter-prices.json"
ENGINE = ROOT / "lumilang" / "engine" / "lumilang_pixel_meter.inc"
HISTORY = ROOT / "benchmarks" / "render-cost-history.csv"
BEGIN, END = "/* pixel_meter_fit.py: prices begin */", "/* pixel_meter_fit.py: prices end */"
PHASE_SYMBOLS = ("ph_draw", "ph_intro", "ph_settle", "ph_steady")
KINDS = ("flat", "blend", "masked", "kernel", "poly", "image", "text", "other")
CALLS = {"lvgl": ("flat", "blend", "masked", "image", "text", "other"), "poly": ("poly",), "kernel": ("kernel",)}
# Kinds priced together: the data does not tell a flat pixel from a blended, masked, glyph or composited one apart.
GROUPS = {"kernel": ("kernel",), "poly": ("poly",), "image": ("image",), "blend": ("flat", "blend", "masked", "text", "other")}
FRAME_INSTRUCTIONS = 2_500_000   # a C3 frame at 30 fps: 160 MHz, a conservative IPC (MEASURING.md)
# Functions whose inclusive instructions inside the first draw are kept beside the counts: what the meter does not price.
FUNCTIONS = ("lv_draw_sw_transform", "lv_draw_sw_blend", "lv_draw_label", "lv_draw_rect", "lv_draw_image", "lv_obj_update_layout",
             "refr_obj_and_children", "lv_draw_dispatch", "rast_fill", "paint_draw_callback", "shadow_rows", "shapes_flush_pending",
             "line_frame_cb", "cache_refresh_start", "surf_redraw", "cache_draw", "text_event", "lv_draw_sw_mask_apply", "lv_draw_sw_border",
             "lv_draw_sw_fill", "lv_draw_sw_letter")
SIZE = "480x320"
QEMU_COMMIT = "3da112500cb1"
SKIP_QEMU = {"ha_concepts", "torture_home:kitchen"}   # drawn in a theme message or at a state the corpus does not have


def executable_default():
    found = sorted((ROOT / "plugin" / "host" / "build" / "t2").glob("*/render"))
    if not found:
        sys.exit("pixel_meter_fit: no tier-2 render: python3 plugin/host/harness.py render clock-faces --size 480x320 --no-tree, or --exe")
    return found[0]


# ------------------------------------------------------------------------------------------------ collect

BOARDS = {"320x240": (167, "rect"), "480x320": (165, "rect"), "240x240": (188, "round")}   # dpi and shape, as the MCP server's boards.json has them


def board_args(board):
    dpi, shape = BOARDS.get(board, (150, "rect"))
    return ["--size", board, "--dpi", str(dpi), "--shape", shape, "--partial", "--no-tree"]


def items(scratch, only, corpus, docs):
    """(name, argv) for the stress corpus (or the files `generate` wrote) and for every NAME-WxH.lumi.json under `docs`."""
    out = []
    if corpus:
        for document in sorted(Path(corpus).glob("*.lumi.json")):
            name = document.name[:-len(".lumi.json")]
            if only and not re.search(only, name):
                continue
            state, patch = (json.loads(document.with_name(name + suffix).read_text()) for suffix in (".state.json", ".patch.json"))
            out.append((name, patsweep.argv_for("build", document, state, patch)))
    else:
        import stresscorpus
        out = [(name, patsweep.argv_for("build", document, state, patch)) for name, document, state, patch, _ in stresscorpus.corpus(scratch, only)]
    for document in sorted(Path(docs).glob("*.lumi.json")) if docs else []:
        name = document.name[:-len(".lumi.json")]
        board = re.search(r"(\d+x\d+)$", name)
        if not board or (only and not re.search(only, name)):
            continue
        state_path = document.with_name(name + ".state.json")
        state = json.loads(state_path.read_text()) if state_path.exists() else {}
        out.append((f"doc:{name}", [*board_args(board.group(1)), "--doc", str(document), "--state", json.dumps(state),
                                    "--again-state", json.dumps(state), "--phases", str(patsweep.FRAMES)]))
    return out


def command_generate(options):
    import shutil
    import stresscorpus
    out = Path(options.dir)
    out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="pixel-meter-docs-") as scratch:
        for name, document, state, patch, _ in stresscorpus.corpus(scratch, None):
            stem = re.sub(r"\W+", "-", name)
            shutil.copy(document, out / f"{stem}.lumi.json")
            (out / f"{stem}.state.json").write_text(json.dumps(state))
            (out / f"{stem}.patch.json").write_text(json.dumps(patch))
    print(f"pixel_meter_fit: {len(list(out.glob('*.lumi.json')))} documents in {out}")
    return 0


def measure(executable, name, argv):
    with tempfile.TemporaryDirectory(prefix="pixel-meter-") as scratch:
        profile = Path(scratch) / "cg.out"
        run = subprocess.run(["valgrind", "--tool=callgrind", *(f"--toggle-collect={symbol}*" for symbol in PHASE_SYMBOLS),
                              f"--callgrind-out-file={profile}", str(executable), *argv],
                             capture_output=True, text=True, env={**os.environ, "LUMILANG_THEME": "hearth-dark"})
        phases = re.search(r"^@@PHASES (\{.*\})$", run.stdout, re.M)
        if patsweep.was_refused(run.stdout + run.stderr) or run.returncode or not phases or not profile.exists():
            return None
        inclusive, _, _ = patsweep.parse(profile.read_text())
    phases = json.loads(phases.group(1))
    meter = phases.get("pixel_meter")
    if not meter:
        sys.exit("pixel_meter_fit: the renderer was built without the pixel meter")
    cost = {symbol: max((value for function, value in inclusive.items() if patsweep.short(function) == symbol), default=0)
            for symbol in PHASE_SYMBOLS + FUNCTIONS}
    return {"name": name, "ir_draw": cost["ph_draw"], "ir_frames": cost["ph_intro"] + cost["ph_settle"] + cost["ph_steady"],
            "screen_px": meter["screen_px"], "draws": meter["draws"], "first": meter["first"], "total": meter["total"],
            "nodes": phases.get("nodes", 0), "records": phases.get("records", 0),
            "fns": {function: cost[function] for function in FUNCTIONS if cost[function]}}


def command_collect(options):
    executable = Path(options.exe) if options.exe else executable_default()
    with tempfile.TemporaryDirectory(prefix="pixel-meter-docs-") as scratch:
        todo = items(scratch, options.only, options.corpus, options.docs)
        print(f"pixel_meter_fit: {len(todo)} documents, -j {options.jobs}, {executable}", file=sys.stderr)
        with ThreadPoolExecutor(options.jobs) as pool:
            got = list(pool.map(lambda item: measure(executable, *item), todo))
    rows = [row for row in got if row]
    Path(options.out).write_text(json.dumps(rows))
    print(f"pixel_meter_fit: {len(rows)} measured, {len(todo) - len(rows)} refused or failed")
    return 0


# ------------------------------------------------------------------------------------------------ the model

FEATURES = [f"px_{group}" for group in GROUPS] + [f"call_{kind_class}" for kind_class in CALLS] + ["draw"]


def features(draw, draws):
    """What a draw (or a run of `draws` draws) is made of, as the model sees it: pixels by kind, calls by class, refreshes."""
    out = {f"px_{group}": sum(draw[kind] for kind in kinds) for group, kinds in GROUPS.items()}
    for kind_class, kinds in CALLS.items():
        out[f"call_{kind_class}"] = sum(draw[f"{kind}_calls"] for kind in kinds)
    out["draw"] = draws
    return out


def sample(row, part):
    """(features, instructions) of a document's first draw (`part` "draw"), or of its frames after it."""
    if part == "draw":
        return features(row["first"], 1), row["ir_draw"]
    rest = {key: value - row["first"][key] for key, value in row["total"].items() if isinstance(value, (int, float))}
    return features(rest, max(row["draws"] - 1, 0)), row["ir_frames"]


def split(row):
    """Every third document, by name: held out of the fit."""
    return int(hashlib.sha1(row["name"].encode()).hexdigest(), 16) % 3 == 0


def solve_normal_equations(matrix, targets):
    size = len(matrix[0])
    system = [[sum(row[left] * row[right] for row in matrix) for right in range(size)]
              + [sum(row[left] * target for row, target in zip(matrix, targets))] for left in range(size)]
    for diagonal in range(size):
        system[diagonal][diagonal] *= 1 + 1e-12   # a ridge a hair wide: a column of zeros must not stop the solve
    for column in range(size):
        pivot = max(range(column, size), key=lambda row: abs(system[row][column]))
        system[column], system[pivot] = system[pivot], system[column]
        for row in range(size):
            if row != column and system[column][column]:
                factor = system[row][column] / system[column][column]
                system[row] = [value - factor * other for value, other in zip(system[row], system[column])]
    return [system[row][size] / system[row][row] if system[row][row] else 0.0 for row in range(size)]


def least_squares(live, samples, targets, weights):
    """Weighted least squares on the `live` columns, each scaled to order 1 so the normal equations are: {column: price}."""
    scale = {column: max(abs(point[column]) for point in samples) for column in live}
    matrix = [[point[column] / scale[column] * weight for column in live] for point, weight in zip(samples, weights)]
    solution = solve_normal_equations(matrix, [target * weight for target, weight in zip(targets, weights)])
    return {column: value / scale[column] for column, value in zip(live, solution)}


def fit_prices(columns, samples, targets):
    """Non-negative least squares on relative error (each row over its own instructions): refit without the most negative price."""
    middle = value_at_fraction(list(targets), .5)
    weights = [middle / max(target, 1.0) for target in targets]
    live = [column for column in columns if any(point[column] for point in samples)]
    while live:
        price = least_squares(live, samples, targets, weights)
        negative = [column for column in live if price[column] < 0]
        if not negative:
            return {column: price.get(column, 0.0) for column in columns}
        live.remove(min(negative, key=lambda column: price[column]))
    return dict.fromkeys(columns, 0.0)


def estimate(price, counts, drop=()):
    return sum(price[column] * counts[column] for column in price if column not in drop)


def value_at_fraction(values, fraction):
    """The value `fraction` of the way up the sorted `values`: .5 the median, .9 the 90th percentile; nan with none."""
    ordered = sorted(values)
    return ordered[min(len(ordered) - 1, int(fraction * len(ordered)))] if ordered else float("nan")


def errors(price, rows, part="draw"):
    out = []
    for row in rows:
        counts, instructions = sample(row, part)
        if instructions:
            out.append((estimate(price, counts) - instructions) / instructions)
    return out


def describe(label, deviations):
    magnitudes = sorted(abs(deviation) for deviation in deviations)
    if not magnitudes:
        return f"{label}: none"
    return (f"{label}: n={len(magnitudes)} median {value_at_fraction(magnitudes, .5) * 100:.0f} %, "
            f"p90 {value_at_fraction(magnitudes, .9) * 100:.0f} %, worst {magnitudes[-1] * 100:.0f} %, "
            f"bias {sum(deviations) / len(deviations) * 100:+.0f} %")


def dominant(price, row):
    """The kind that most of a document's priced draw cost is in (kernel, poly, image, or the LVGL blends), or 'mixed' when none is 40 %."""
    counts, _ = sample(row, "draw")
    part = {"kernel": price["px_kernel"] * counts["px_kernel"] + price["call_kernel"] * counts["call_kernel"],
            "poly": price["px_poly"] * counts["px_poly"] + price["call_poly"] * counts["call_poly"],
            "image": price["px_image"] * counts["px_image"],
            "lvgl": price["px_blend"] * counts["px_blend"] + price["call_lvgl"] * counts["call_lvgl"]}
    top = max(part, key=part.get)
    return top if part[top] >= 0.4 * max(sum(part.values()), 1.0) else "mixed"


def report_errors(price, train, test):
    for label, rows in (("fitted", train), ("HELD OUT", test)):
        print(describe(f"{label}, first draw", errors(price, rows)))
    for dominant_kind in ("kernel", "poly", "image", "lvgl", "mixed"):
        rows = [row for row in test if dominant(price, row) == dominant_kind]
        if rows:
            print(describe(f"  held out, {dominant_kind}-dominated", errors(price, rows)))
    print(describe("HELD OUT, the frames after the draw (not fitted)", errors(price, test, "frames")))


def report_share(price, rows):
    """Print how much of all first draws' instructions the model explains; return (pixels and calls share, refresh share)."""
    everyone = [sample(row, "draw") for row in rows]
    total = sum(instructions for _, instructions in everyone)
    parts = {column: sum(price[column] * counts[column] for counts, _ in everyone) / total for column in FEATURES}
    explained = sum(value for column, value in parts.items() if column != "draw")
    print(f"\nexplained, of the instructions of all {len(rows)} first draws: pixels and calls {explained * 100:.0f} %, + the fixed part of a "
          f"refresh {parts['draw'] * 100:.0f} %, so {(1 - explained - parts['draw']) * 100:.0f} % is not in the model")
    per_document = sorted(estimate(price, counts, ("draw",)) / instructions for counts, instructions in everyone if instructions)
    print(f"  per document, pixels and calls alone explain: median {value_at_fraction(per_document, .5) * 100:.0f} %, "
          f"p10 {value_at_fraction(per_document, .1) * 100:.0f} %, p90 {value_at_fraction(per_document, .9) * 100:.0f} %")
    return explained, parts["draw"]


def fit_json(price, rows, train, test, share):
    held_out = [abs(deviation) for deviation in errors(price, test)]
    return {"unit": "host x86-64 instructions (callgrind Ir) of a first draw at 480x320 in 40-line bands; a pixel, a call, a refresh",
            "price": {column: round(price[column], 3) for column in FEATURES},
            "fit": {"documents": len(rows), "fitted": len(train), "held_out": len(test),
                    "split": "every third document by the sha1 of its name",
                    "held_out_median": round(value_at_fraction(held_out, .5), 3), "held_out_p90": round(value_at_fraction(held_out, .9), 3),
                    "held_out_worst": round(max(held_out), 3), "explained": round(share[0], 3), "fixed_share": round(share[1], 3)},
            "frame_instr": FRAME_INSTRUCTIONS}


def command_fit(options):
    rows = json.loads(Path(options.data).read_text())
    train, test = [row for row in rows if not split(row)], [row for row in rows if split(row)]
    samples, targets = zip(*(sample(row, "draw") for row in train))
    price = fit_prices(FEATURES, list(samples), list(targets))
    print(f"{len(rows)} documents: {len(train)} fitted, {len(test)} held out\n")
    report_errors(price, train, test)
    print("\nprices (host Ir; a pixel, a call, a refresh), and the documents that use each:")
    for column in FEATURES:
        print(f"  {column:14s} {price[column]:10.2f}   {sum(1 for row in rows if sample(row, 'draw')[0][column])} documents")
    out = fit_json(price, rows, train, test, report_share(price, rows))
    if options.write:
        old = json.loads(PRICES.read_text()) if PRICES.exists() else {}
        PRICES.write_text(json.dumps({**out, "chip": old.get("chip", {})}, indent=1) + "\n")
        sync()
        print(f"wrote {PRICES.relative_to(ROOT)} and the prices block of {ENGINE.relative_to(ROOT)}")
    return 0


# ------------------------------------------------------------------------------------------------ the engine's block

def block(prices):
    """The engine's prices block: C3-class instructions in 1/256, the host prices times the C3 ratio (1.0 until `chips` has one)."""
    ratio = prices.get("chip", {}).get("esp32c3", {}).get("per_host_ir", 1.0)
    table = prices["price"]

    def scaled(value):
        return int(round(value * ratio * 256))

    pixel = [scaled(table[f"px_{next(group for group, kinds in GROUPS.items() if kind in kinds)}"]) for kind in KINDS]
    call = [scaled(table[f"call_{next(kind_class for kind_class, kinds in CALLS.items() if kind in kinds)}"]) for kind in KINDS]
    return "\n".join([
        BEGIN,
        "/* C3-class instructions, 1/256 each, a pixel and a call of each kind; PIXEL_METER_REFRESH_INSTRUCTIONS a refresh's own. [I] */",
        f"static const uint32_t PIXEL_METER_PIXEL_PRICE[LUMILANG_PX_KINDS] = {{ {', '.join(map(str, pixel))} }};",
        f"static const uint32_t PIXEL_METER_CALL_PRICE[LUMILANG_PX_KINDS] = {{ {', '.join(map(str, call))} }};",
        f"#define PIXEL_METER_REFRESH_INSTRUCTIONS {int(round(table['draw'] * ratio))}u",
        f"#define PIXEL_METER_FRAME_INSTRUCTIONS {prices['frame_instr']}u",
        END])


def sync(check=False):
    """Rewrite the engine's prices block from the prices file; with `check`, say whether it already is that."""
    text = ENGINE.read_text()
    start, stop = text.index(BEGIN), text.index(END) + len(END)
    want = block(json.loads(PRICES.read_text()))
    if check:
        return text[start:stop] == want
    ENGINE.write_text(text[:start] + want + text[stop:])
    return True


def host_estimate(row, part="draw"):
    prices = json.loads(PRICES.read_text())
    counts, _ = sample(row, part)
    return estimate(prices["price"], counts)


def qemu_rows():
    """{chip: {document: first-draw instructions}} of the QEMU -icount rows of QEMU_COMMIT in benchmarks/render-cost-history.csv, at 480x320."""
    out = {"esp32c3": {}, "esp32s3": {}}
    for row in csv.DictReader(HISTORY.open()):
        if row["commit"] == QEMU_COMMIT and row["size"] == SIZE and row["tier"] in ("qemu-c3", "qemu-s3") and row["doc"] not in SKIP_QEMU:
            out["esp32c3" if row["tier"] == "qemu-c3" else "esp32s3"][row["doc"]] = int(row["draw"])
    return out


def command_chips(options):
    """Host Ir against the C3 and S3 instructions QEMU counted for the same first draws: one ratio a chip, its spread, and how
    well the estimate (host prices times that ratio, the ratio left out of the document it predicts) lands on the QEMU count."""
    rows = {row["name"]: row for row in json.loads(Path(options.data).read_text())}
    chips = {}
    for chip, documents in qemu_rows().items():
        got = {document: (rows[f"ex-{document}"], count) for document, count in documents.items() if f"ex-{document}" in rows}
        ratio = {document: count / row["ir_draw"] for document, (row, count) in got.items() if row["ir_draw"]}
        middle = value_at_fraction(list(ratio.values()), .5)
        deviations = []
        for document, (row, count) in got.items():
            without = value_at_fraction([value for other, value in ratio.items() if other != document], .5)
            deviations.append(host_estimate(row) * without / count - 1)
        chips[chip] = {"per_host_ir": round(middle, 3), "documents": len(ratio), "p10": round(value_at_fraction(list(ratio.values()), .1), 3),
                       "p90": round(value_at_fraction(list(ratio.values()), .9), 3),
                       "estimate_median_error": round(value_at_fraction([abs(deviation) for deviation in deviations], .5), 3),
                       "estimate_worst_error": round(max(abs(deviation) for deviation in deviations), 3)}
        print(f"{chip}: {len(ratio)} documents, {middle:.2f} chip instructions per host Ir (p10 {chips[chip]['p10']}, p90 {chips[chip]['p90']}); "
              f"the estimate against QEMU, one document left out of the ratio: median {chips[chip]['estimate_median_error'] * 100:.0f} %, "
              f"worst {chips[chip]['estimate_worst_error'] * 100:.0f} %")
        for document in sorted(ratio, key=ratio.get):
            print(f"   {document:22s} host {got[document][0]['ir_draw']:>10,}  qemu {got[document][1]:>11,}  x{ratio[document]:.2f}  "
                  f"estimate {host_estimate(got[document][0]) * middle / got[document][1] - 1:+.0%}")
    if options.write:
        prices = json.loads(PRICES.read_text())
        prices["chip"] = chips
        PRICES.write_text(json.dumps(prices, indent=1) + "\n")
        sync()
        print(f"wrote the chip ratios into {PRICES.relative_to(ROOT)} and the engine block")
    return 0


def command_pair(options):
    """The estimate's change from document BEFORE to document AFTER against the instructions callgrind counted for each."""
    rows = {row["name"]: row for row in json.loads(Path(options.data).read_text())}
    prices = json.loads(PRICES.read_text())
    chip_ratio = prices.get("chip", {}).get("esp32c3", {}).get("per_host_ir", 1.0)
    for name in options.names:
        before, after = rows[f"doc:{name.replace('@', 'before')}"], rows[f"doc:{name.replace('@', 'after')}"]
        measured_before, measured_after = before["ir_draw"], after["ir_draw"]
        estimated_before, estimated_after = host_estimate(before), host_estimate(after)
        print(f"{name}: measured {measured_before / 1e6:.2f} -> {measured_after / 1e6:.2f} M host Ir "
              f"({(measured_after / measured_before - 1) * 100:+.1f} %, {(measured_after - measured_before) / 1e6:+.2f} M); "
              f"estimated {estimated_before / 1e6:.2f} -> {estimated_after / 1e6:.2f} M "
              f"({(estimated_after / estimated_before - 1) * 100:+.1f} %, {(estimated_after - estimated_before) / 1e6:+.2f} M); "
              f"on a C3 {(measured_after - measured_before) * chip_ratio / FRAME_INSTRUCTIONS:+.2f} frames measured, "
              f"{(estimated_after - estimated_before) * chip_ratio / FRAME_INSTRUCTIONS:+.2f} estimated; "
              f"the estimate explains {estimated_after / measured_after * 100:.0f} % of the draw after, "
              f"{estimated_before / measured_before * 100:.0f} % before")
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    subparsers = parser.add_subparsers(dest="command", required=True)
    collect_parser = subparsers.add_parser("collect")
    collect_parser.add_argument("out")
    collect_parser.add_argument("--exe")
    collect_parser.add_argument("--only")
    collect_parser.add_argument("--corpus")
    collect_parser.add_argument("--docs")
    collect_parser.add_argument("-j", "--jobs", type=int, default=4)
    generate_parser = subparsers.add_parser("gen")
    generate_parser.add_argument("dir")
    fit_parser = subparsers.add_parser("fit")
    fit_parser.add_argument("data")
    fit_parser.add_argument("--write", action="store_true")
    chips_parser = subparsers.add_parser("chips")
    chips_parser.add_argument("data")
    chips_parser.add_argument("--write", action="store_true")
    pair_parser = subparsers.add_parser("pair")
    pair_parser.add_argument("data")
    pair_parser.add_argument("names", nargs="+", help="documents with @ where before/after goes: ridges-@-320x240")
    subparsers.add_parser("sync")
    options = parser.parse_args(argv)
    commands = {"gen": command_generate, "collect": command_collect, "fit": command_fit, "chips": command_chips, "pair": command_pair,
                "sync": lambda _: not sync()}
    return commands[options.command](options)


if __name__ == "__main__":
    sys.exit(main())
