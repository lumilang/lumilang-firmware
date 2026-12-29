#!/usr/bin/env python3
"""test_wifi_picker - the network picker lists every network a scan hears (PROV-3), and its pages and the server join's screens draw.

    python3 panel/test/test_wifi_picker.py [--sources DIR] [--no-render] [--out DIR]

1. Builds test_wifi_picker.c with panel/main's ui_wifi.c and panel_wifi.c over the Wi-Fi, NVS and httpd doubles, lumilang
   faked, and runs it: 1, 8, 9, 30, 63, 64 and 80 networks, one row per name, names with JSON's bytes and of 32 bytes,
   Other network.
2. Renders the picker with 3 and 30 networks and the password page, asking for a name or the password, with harness.py's
   tier-2 renderer (real LVGL and lumilang) at 320x240 and 480x480: the state is JSON with every row, and lumilang takes
   all of it. Renders every state of the server join, English and German, as ui_server.c writes it, at every
   shipped board's size and density (JOIN_SIZES): lumilang takes all of it, nothing
   above the buttons is cut, and no text is as tall as a digit of the code. On the round sizes every field, button and
   line of the password page lies inside the circle.
--sources DIR builds against another checkout's panel/main (main's, to show the test red there). --no-render skips
step 2 where no host LVGL is built; --out keeps the PNGs. Exit 0 passed, 1 failed, 2 could not build.

@req PROV-3 @req PROV-2 @req UI-212
"""
import argparse
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

from test_display_options import CARRIER, ROOT, UNTAKEN, harness, report

sys.path.append(str(ROOT / "panel" / "main" / "screens"))
import screenpack  # noqa: E402

TEST = ROOT / "panel" / "test"
HOST = ROOT / "plugin" / "host"
SIZES = ((320, 240, 120), (480, 480, 160))   # width, height, dpi
# Every shipped board's screen (boards/*.yml) at its density, and 320x240 and 480x480 at the densities tried before.
JOIN_SIZES = ((320, 240, 167, "rect"), (320, 240, 143, "rect"), (240, 320, 167, "rect"), (480, 320, 165, "rect"),
              (400, 300, 119, "rect"), (480, 480, 170, "rect"), (800, 480, 133, "rect"), (800, 480, 124, "rect"),
              (1024, 600, 170, "rect"), (720, 1280, 294, "rect"), (1280, 720, 294, "rect"),
              (240, 240, 265, "round"), (240, 240, 188, "round"))      # and the shape
# Round panels: 240x240 with its 32.4 mm glass stated and at 150 where the setup states no size, and two larger ones.
ROUND_SIZES = ((240, 240, 188, "round"), (240, 240, 150, "round"), (360, 360, 267, "round"), (480, 480, 229, "round"))


def build(main, directory):
    """The test binary against `main` (a panel/main), or None with the compiler's words."""
    binary = Path(directory) / "test_wifi_picker"
    flags = (["-std=gnu17", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", "-g", "-pthread",
              "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined", f"-I{main}",
              f"-I{ROOT / 'components' / 'board_io' / 'include'}", f"-I{ROOT / 'panel' / 'components' / 'plug' / 'include'}",
              f"-I{ROOT / 'panel' / 'components' / 'hex_text' / 'include'}"]
             + [f"-I{HOST / part}" for part in ("shim", "core", "platform")]
             + [f"-I{path}" for path in harness.ENGINE_INCS] + harness.lv_flags())
    sources = [TEST / "test_wifi_picker.c", Path(main) / "ui_wifi.c", Path(main) / "ui_server.c", Path(main) / "panel_wifi.c",
               ROOT / "panel" / "components" / "hex_text" / "hex_text.c"]
    sources += [HOST / "platform" / f"{fake}.c" for fake in ("fake_wifi", "fake_nvs", "fake_httpd")]
    sources += [HOST / "core" / f"{part}.c" for part in ("host_shim", "host_tasks")]
    result = subprocess.run(["cc", *flags, "-o", str(binary), *map(str, sources)], capture_output=True, text=True, check=False)
    if result.returncode:
        print(result.stderr[-3000:])
        return None
    return binary


def nodes(output):
    """The renderer's report of every node drawn."""
    return [json.loads(line[4:]) for line in output.splitlines() if line.startswith("@@W ")]


def join_shortened(drawn_nodes):
    """Which line of a join screen ends in an ellipsis, or nothing."""
    for node in drawn_nodes:
        if (not node["hidden"] and node["name"] in ("pair_brief", "pair_title", "pair_text")
                and node["text"].endswith(("...", "\u2026"))):
            return f"{node['name']} is shortened: {node['text']}"
    return None


def join_misplaced(drawn_nodes):
    """What of a join screen is cut by the part above its buttons, or as tall as the code."""
    at = {node["name"]: node for node in drawn_nodes if not node["hidden"]}
    body = at["pair_body"]
    for name in ("pair_mark", "pair_title", "pair_brief", "pair_code", "pair_text", "pair_address"):
        node = at.get(name)
        if node and (node["y"] < body["y"] or node["y"] + node["h"] > body["y"] + body["h"] + 1
                     or node["x"] < body["x"] or node["x"] + node["w"] > body["x"] + body["w"] + 1):
            return f"{name} is cut: {node['y']}..{node['y'] + node['h']} in {body['y']}..{body['y'] + body['h']}"
    if "pair_code" in at:
        code = at["pair_code"]
        digit = code["h"] if code["w"] >= 3 * code["h"] else code["h"] / 2.12   # two lines of three, 6 % apart
        taller = [name for name, node in at.items() if node["type"] == "label" and node["h"] >= digit]
        if taller:
            return f"the code's digits are {digit:.0f} px tall, {taller[0]} is taller"
    return None


def off_disc(drawn_nodes, side):
    """Which field, button or line of text of a page leaves a round panel's circle, or nothing."""
    for node in drawn_nodes:
        if node["hidden"] or node["type"] not in ("label", "button", "input"):
            continue
        for x in (node["x"], node["x"] + node["w"]):
            for y in (node["y"], node["y"] + node["h"]):
                if (2 * x - side) ** 2 + (2 * y - side) ** 2 > side ** 2:
                    return f"{node['name']} leaves the circle at {x},{y}"
    return None


def drawn(draw, name, state, stem, size, out, misplaced=None):
    """Whether lumilang drew screen `name` with `state` at `size` and took all of it; the PNG kept in `out`.
    `misplaced(nodes)` names what stands wrong among the nodes drawn, or nothing."""
    width, height, dpi = size
    document = stem.with_suffix(".doc.json")
    document.write_text(screenpack.substituted((ROOT / "panel" / "main" / "screens" / f"{name}.lumi.json").read_text()))
    result = draw("--doc", str(document), "--state", state, "--size", f"{width}x{height}", "--dpi", str(dpi), "--png", str(stem))
    said = report(result.stdout)
    ok = result.returncode == 0 and said.get("ok") is True and not any(said.get(key) for key in UNTAKEN)
    fault = misplaced(nodes(result.stdout)) if ok and misplaced else None
    if fault:
        print(f"      {fault}")
    png = stem.parent / f"{stem.name}-{width}x{height}.png"
    if not ok:
        print((result.stdout + result.stderr)[-800:])
    elif out and png.exists():
        out.mkdir(parents=True, exist_ok=True)
        shutil.copy(png, out / png.name)
    return ok and not fault


def join_renders(binary, scratch, out):
    """Every state of the server join at each panel size; the number that failed."""
    states = Path(scratch) / "join"
    states.mkdir()
    if subprocess.run([str(binary), "--join", str(states)], check=False).returncode:
        print("FAIL  the test could not write the join's states")
        return 1
    failed = 0
    for width, height, dpi, shape in JOIN_SIZES:
        draw = harness.renderer(CARRIER, "--size", f"{width}x{height}", "--dpi", str(dpi), "--shape", shape)
        for state in sorted(states.glob("*.json")):
            name, language, document = state.name.removesuffix(".json").split(".")
            ok = drawn(draw, document, str(state), Path(scratch) / f"join-{name}.{language}", (width, height, dpi), out,
                       lambda drawn_nodes: join_shortened(drawn_nodes) or join_misplaced(drawn_nodes))
            print(f"{'ok  ' if ok else 'FAIL'}  the server join, {name} ({language}), draws at {width}x{height} {shape}")
            failed += not ok
    return failed


def round_renders(scratch, out):
    """The password page on round glass: every field, button and line inside the circle; the number that failed."""
    failed = 0
    for width, height, dpi, shape in ROUND_SIZES:
        disc = harness.renderer(CARRIER, "--size", f"{width}x{height}", "--dpi", str(dpi), "--shape", shape)
        for stem, naming, status in (("password", 0, ""), ("open", 0, "Leave it empty if it is open."), ("name", 1, "Type its name.")):
            page_state = json.dumps({"naming": naming, "status": status, "ssid": "" if naming else "Flat 01"})
            ok = drawn(disc, "wifi_password", page_state, Path(scratch) / f"wifi_{stem}-round-{dpi}", (width, height, dpi), out,
                       lambda drawn_nodes, side=width: off_disc(drawn_nodes, side))
            print(f"{'ok  ' if ok else 'FAIL'}  the password page ({stem}) lies inside the circle of a {width}x{height} round "
                  f"panel at {dpi} dpi")
            failed += not ok
    return failed


def renders(binary, scratch, out):
    """The picker with 3 and 30 networks and the password page, asking for a name or the password, at both sizes."""
    failed = 0
    draw = harness.renderer(CARRIER, "--size", "480x480", "--dpi", "160")
    for count in (3, 30):
        state = Path(scratch) / f"networks-{count}.json"
        if subprocess.run([str(binary), "--state", str(count), str(state)], check=False).returncode:
            print(f"FAIL  the test could not write the picker's state for {count} networks")
            failed += 1
            continue
        try:
            rows = json.loads(state.read_text())["rows"]
        except (ValueError, KeyError) as error:
            rows = []
            print(f"FAIL  the picker's state is not JSON with its rows ({error})")
        ok = len(rows) == count + 1 and rows[-1].get("verb") == "sys.wifi.other"
        print(f"{'ok  ' if ok else 'FAIL'}  the state of {count} networks is JSON with {len(rows)} rows, Other network last")
        failed += not ok
        for size in SIZES:
            ok = drawn(draw, "picker", str(state), Path(scratch) / f"wifi-{count}", size, out)
            print(f"{'ok  ' if ok else 'FAIL'}  the picker with {count} networks draws at {size[0]}x{size[1]}, lumilang took all of it")
            failed += not ok
    failed += join_renders(binary, scratch, out)
    for size in SIZES:
        for naming in (1, 0):
            page_state = json.dumps({"naming": naming, "status": "Type its name." if naming else "", "ssid": "" if naming else "Flat 01"})
            ok = drawn(draw, "wifi_password", page_state, Path(scratch) / f"wifi_password-{naming}", size, out)
            print(f"{'ok  ' if ok else 'FAIL'}  the password page asking for {'a name' if naming else 'the password'} draws at "
                  f"{size[0]}x{size[1]}, lumilang took all of it")
            failed += not ok
    failed += round_renders(scratch, out)
    return failed


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--sources", type=Path, default=ROOT / "panel" / "main", help="the panel/main to build against")
    parser.add_argument("--no-render", action="store_true", help="skip the renders (no host LVGL here)")
    parser.add_argument("--out", type=Path, help="keep the PNGs here")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="wifi-picker-") as scratch:
        binary = build(args.sources.resolve(), scratch)
        if not binary:
            return 2
        result = subprocess.run([str(binary)], capture_output=True, text=True, check=False)
        print(result.stdout, end="")
        failed = result.returncode != 0
        if not args.no_render:
            failed += renders(binary, scratch, args.out)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
