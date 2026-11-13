#!/usr/bin/env python3
"""The tree dump reads a records-only panel image whole (UI-157): tier 2's `render` with tools/lumilangdump, built as the
object build and as the records-only build, gives the same rows with the top layer up, the keyboard up, a virtualised
list and a nested scroll.

    python3 plugin/host/render/test_records_dump.py [--keep DIR]

The pages: pages_sheet with its sheet open (a layer over a list), choice-fields after a tap on its first field (the
keyboard), and a nested scroll with a list realised as it scrolls; the object build must show each (PROOF). The
screen's rows are compared in order, the top plane's by name and box (records draw a layer and the keyboard in the
screen's own draw), and the `@@TEMPLATE` blocks whole. A row on one side only, a field that differs, or a uicheck
finding on one build only fails; DIFFERENCES lists each that stands with its cause, and fails when one no longer
differs. A control proves the compare sees a moved row. @req UI-157 @req UI-65 @req UI-106 @req UI-15
"""
import argparse
import importlib.util
import json
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
spec = importlib.util.spec_from_file_location("host_harness", ROOT / "plugin" / "host" / "harness.py")
harness = importlib.util.module_from_spec(spec)
sys.modules["host_harness"] = harness
spec.loader.exec_module(harness)
sys.path.insert(0, str(ROOT / "lumilang"))
import libdoc  # noqa: E402  a `use` inlined as the product sends it (FMT-5)
import uicheck  # noqa: E402

EXAMPLES = ROOT / "lumilang" / "examples"
NESTED = {"lumilang": 1, "id": "nested", "root": {"type": "col", "width": "fill", "height": "fill", "padding": "2mm", "gap": "2mm", "children": [
    {"type": "label", "id": "title", "text": "Rooms"},
    {"type": "col", "id": "outer", "scroll": "y", "width": "fill", "height": "fill", "gap": "2mm", "children": [
        {"type": "row", "id": "inner", "scroll": "x", "width": "fill", "gap": "2mm", "children": [
            {"type": "button", "id": f"chip_{index}", "text": f"Chip {index}", "width": "24mm", "on": {"tap": {"emit": f"chip.{index}"}}}
            for index in range(8)]},
        {"type": "col", "id": "rooms", "scroll": "y", "width": "fill", "height": "30mm", "gap": "1mm",
         "each": {"$": "rooms"},
         "children": [{"type": "button", "id": "room", "text": "{.name}", "width": "fill", "height": "8mm",
                       "on": {"tap": {"emit": "room.open"}}}]},
        {"type": "label", "id": "foot", "text": "past the fold", "height": "40mm"}]}]}}
NESTED_STATE = {"rooms": [{"name": f"Room {index}"} for index in range(40)]}
# What each page must show on the object build to prove anything.
PROOF = {
    "pages_sheet": ("layer up", lambda planes: any(row["name"].endswith(".sheet") for row in planes["top"])),
    "choice-fields": ("keyboard up", lambda planes: any(row["type"] == "key" for row in planes["top"])),
    "nested": ("list realised as it scrolls in a nested scroll",
               lambda planes: any(row.get("virt") for row in planes["screen"])
               and {row["name"]: row["scroll"] for row in planes["screen"] if row["name"] in ("outer", "inner")} == {"outer": "y", "inner": "x"}),
}
# What records do not dump yet: (page, plane, cause). A listed difference that is gone fails, so the list only shrinks.
DIFFERENCES = {
    ("pages_sheet", "top"): "the object build measures the sheet's list by an item-0 template it lays out on the top layer 0 px wide "
                            "in LVGL's default font, so its window holds 8 items where records hold 7 and its scroll range is "
                            "124 px, not 172: an object build defect (DEC-264)",
    ("pages_sheet", "template"): "that 0 px label in LVGL's default colours is the object build's template; records lay item 0 out "
                                 "as wide as the list (DEC-264)",
    ("choice-fields", "screen"): "records give the one screen object LVGL's focus for the field record holding it, and an input "
                                 "record a grab area (it takes a tap), where the field object takes no zone",
}


def build(records):
    """tier 2's `render` for clock-faces with tools/lumilangdump; `records`: -DLUMILANG_RECORDS=1 in its own build directory."""
    a = argparse.Namespace(plugin="clock-faces", with_=[], density=1, lumilangdump=True)
    if not records:
        return harness.build_render(a)[0]
    flags, named = harness.debug_flags, harness.lumilangdump_opt
    harness.debug_flags = lambda sources: flags(sources) + ["-DLUMILANG_RECORDS=1"]
    harness.lumilangdump_opt = lambda options, name: (lambda built: (built[0] + "-records1", built[1]))(named(options, name))
    try:
        return harness.build_render(a)[0]
    finally:
        harness.debug_flags, harness.lumilangdump_opt = flags, named


def dump(exe, doc, state, tap, out):
    """(rows by plane, template blocks) of one render at 480x320 under the gesture pill, after `tap` (X,Y) if given."""
    argv = [str(exe), "--size", "480x320", "--dpi", "150", "--shape", "rect", "--ticks", "2", "--nav", "gesture",
            "--tick", "1000", "--seed", "1", "--doc", str(harness.panelformat.emitted(libdoc.resolved_path(doc, out)))]
    if state is not None:
        path = out / f"{doc.stem}.state.json"
        path.write_text(json.dumps(state))
        argv += ["--state", path.read_text()]
    if tap:
        argv += ["--tap", f"{tap[0]},{tap[1]}"]
    ran = subprocess.run(argv, capture_output=True, text=True, timeout=120)
    if ran.returncode:
        sys.exit(f"render {doc.name}: exit {ran.returncode}\n{ran.stderr[-600:]}")
    planes, templates = {"screen": [], "top": []}, []
    lines = ran.stdout.splitlines()
    panel = next(json.loads(line[8:]) for line in lines if line.startswith("@@PANEL "))
    graded = {(finding.level, finding.rule, finding.where, finding.message) for finding in uicheck.run(uicheck.load_at_stream(lines, panel))}
    for line in lines:
        if line.startswith("@@W "):
            row = json.loads(line[4:])
            row.pop("record", None)
            planes[row["layer"]].append(row)
        elif line.startswith("@@TEMPLATE "):
            templates.append([json.loads(line[11:])])
        elif line.startswith("@@TW ") and templates:
            row = json.loads(line[5:])
            row.pop("record", None)
            templates[-1].append(row)
    return planes, templates, graded


def differences(shipped, records):
    """The rows that differ, per plane: the screen in order, the top plane by name and box."""
    found = {}
    for plane in ("screen", "top"):
        base, head = shipped[0][plane], records[0][plane]
        if plane == "top":
            def place(row):
                return (row["name"], row["x"], row["y"], row["w"], row["h"], row["depth"])
            base, head = sorted(base, key=place), sorted(head, key=place)
        moved = [(index, {key: (one.get(key), other.get(key)) for key in set(one) | set(other) if one.get(key) != other.get(key)})
                 for index, (one, other) in enumerate(zip(base, head)) if one != other]
        if moved or len(base) != len(head):
            found[plane] = f"{len(base)} rows against {len(head)}; first differing {moved[:3]}"
    if shipped[1] != records[1]:
        found["template"] = f"{len(shipped[1])} template blocks against {len(records[1])}"
    if shipped[2] != records[2]:
        found["uicheck"] = f"findings on one build only: {sorted(shipped[2] ^ records[2])[:3]}"
    return found


def field_tap(exe, doc, state, out):
    """The centre of `doc`'s first `input` row, from the object build's dump."""
    rows = dump(exe, doc, state, None, out)[0]["screen"]
    field = next(row for row in rows if row["type"] == "input")
    return field["cx"], field["cy"]


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--keep", help="write both sides' rows of every page here")
    options = parser.parse_args()
    shipped_exe, records_exe = build(False), build(True)
    fails = []
    with tempfile.TemporaryDirectory(prefix="recdump") as scratch:
        out = Path(options.keep or scratch)
        out.mkdir(parents=True, exist_ok=True)
        nested = out / "nested.lumi.json"
        nested.write_text(json.dumps(NESTED))
        sheet = EXAMPLES / "pages_sheet"
        choices = EXAMPLES / "choice-fields" / "choice-fields.lumi.json"
        choice_state = json.loads((EXAMPLES / "choice-fields" / "choice-fields.state.json").read_text())
        pages = [("pages_sheet", sheet / "pages_sheet.lumi.json", json.loads((sheet / "pages_sheet-open.state.json").read_text()), None),
                 ("choice-fields", choices, choice_state, field_tap(shipped_exe, choices, choice_state, out)),
                 ("nested", nested, NESTED_STATE, None)]
        for page, doc, state, tap in pages:
            shipped, records = dump(shipped_exe, doc, state, tap, out), dump(records_exe, doc, state, tap, out)
            if options.keep:
                (out / f"{page}.json").write_text(json.dumps({"shipped": shipped[:2], "records": records[:2],
                                                              "uicheck": sorted(map(list, shipped[2] ^ records[2]))}, indent=1))
            what, shows = PROOF[page]
            if not shows(shipped[0]):
                fails.append(f"{page}: the object build shows no {what}, so the page proves nothing")
            found = differences(shipped, records)
            for plane, detail in found.items():
                if (page, plane) not in DIFFERENCES:
                    fails.append(f"{page} {plane}: {detail}")
            for (listed_page, plane), cause in DIFFERENCES.items():
                if listed_page == page and plane not in found:
                    fails.append(f"{page} {plane}: listed as differing ({cause}) but the same now; take it off the list")
            print(f"{'ok  ' if not set(found) - {plane for listed_page, plane in DIFFERENCES if listed_page == page} else 'FAIL'} "
                  f"{page}: screen {len(records[0]['screen'])} rows, top {len(records[0]['top'])} rows"
                  + "".join(f"; listed {plane}: {DIFFERENCES[(page, plane)]}" for plane in found if (page, plane) in DIFFERENCES))
            if page == "nested":
                control = (json.loads(json.dumps(records[0])), records[1], records[2])
                control[0]["screen"][1]["y"] += 1
                if "screen" not in differences(shipped, control):
                    fails.append("control: a row moved by 1 px is not seen")
    for fail in fails:
        print(f"FAIL {fail}")
    print(f"records dump: {len(fails)} failure(s)")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
