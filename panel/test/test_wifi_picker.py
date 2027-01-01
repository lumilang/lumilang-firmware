#!/usr/bin/env python3
"""test_wifi_picker - the network picker lists every network a scan hears (PROV-3), and its pages and the server join's screens draw.

    python3 panel/test/test_wifi_picker.py [--sources DIR] [--no-render] [--out DIR]

1. Builds test_wifi_picker.c with panel/main's ui_wifi.c and panel_wifi.c over the Wi-Fi, NVS and httpd doubles, lumilang
   faked, and runs it: 1, 8, 9, 30, 63, 64 and 80 networks, one row per name, names with JSON's bytes and of 32 bytes,
   Other network.
2. Renders the picker with 3 and 30 networks and the password page, asking for a name or the password, with harness.py's
   tier-2 renderer (real LVGL and lumilang) at 320x240 and 480x480: the state is JSON with every row, and lumilang takes
   all of it. Renders every state of the server join, English and German, as ui_server.c writes it, at every
   shipped board's size and density (JOIN_SIZES): lumilang takes all of it, no button,
   field or text is cut by the screen or by what holds it, no label loses a line, and none is as tall as a digit of the code.
   On the round sizes every field, button and line of the password page lies inside the circle.
--sources DIR builds against another checkout's panel/main (main's, to show the test red there). --no-render skips
step 2 where no host LVGL is built; --out keeps the PNGs. Exit 0 passed, 1 failed, 2 could not build.

@req PROV-3 @req PROV-2 @req UI-212
"""
import argparse
import functools
import json
import math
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
# Every shipped board's screen (boards/*.yml) at its density, both ways up, and 320x240 at the densities tried before.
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


# The named parts of a join screen that are no button, field or text, and are cut like one.
PAIR_PARTS = ("pair_body", "pair_head", "pair_mark", "pair_code", "pair_code_small", "pair_time", "pair_buttons")


def join_shortened(drawn_nodes):
    """Which line of a join screen ends in an ellipsis, or nothing."""
    for node in drawn_nodes:
        if (not node["hidden"] and node["name"] in ("pair_brief", "pair_title", "pair_text")
                and node["text"].endswith("...")):
            return f"{node['name']} is shortened: {node['text']}"
    return None


def taller_than_code(at):
    """A label as tall as one digit of the code, in words, or nothing."""
    code = at.get("pair_code") or at.get("pair_code_small")
    if code:
        digit = code["h"] if code["w"] >= 2.5 * code["h"] else code["h"] / 2.17   # or two lines of three
        taller = [name for name, node in at.items() if node["type"] == "label" and not name.startswith("pair_help")
                  and not node["text"].startswith("In Home Assistant") and node["h"] >= digit]
        if taller:
            return f"the code's digits are {digit:.0f} px tall, {taller[0]} is taller"
    return None


def join_misplaced(drawn_nodes):
    """What of a join screen is cut by the part above its buttons, or as tall as the code."""
    at = {node["name"]: node for node in drawn_nodes if not node["hidden"]}
    body = at["pair_body"]
    for name in ("pair_head", "pair_title", "pair_brief", "pair_code", "pair_code_small", "pair_time", "pair_valid",
                 "pair_note", "pair_text", "pair_help", "pair_address"):
        node = at.get(name)
        if node and (node["y"] < body["y"] or node["y"] + node["h"] > body["y"] + body["h"] + 1
                     or node["x"] < body["x"] or node["x"] + node["w"] > body["x"] + body["w"] + 1):
            return f"{name} is cut: x {node['x']}+{node['w']} y {node['y']}+{node['h']} in x {body['x']}+{body['w']} y {body['y']}+{body['h']}"
    return taller_than_code(at)


def in_their_boxes(drawn_nodes):
    """Every node that is shown, with the box it stands in or None."""
    above, gone = {}, None   # the box at each depth; the depth of the hidden node whose children are passed over
    for node in drawn_nodes:
        depth = node["depth"]
        if gone is not None and depth > gone:
            continue
        gone = depth if node["hidden"] else None
        above[depth] = node
        if not node["hidden"]:
            yield node, above.get(depth - 1)


def join_clipped(drawn_nodes, width, height):
    """A button, field or text of a join screen that the screen, or the box it stands in, cuts off; or nothing."""
    screen = {"name": "the screen", "x": 0, "y": 0, "w": width, "h": height}
    for node, parent in in_their_boxes(drawn_nodes):
        if not (node["type"] in ("label", "button", "input") or node["name"] in PAIR_PARTS):
            continue
        x, y, w, h = node["x"], node["y"], node["w"], node["h"]
        for box in filter(None, (screen, parent)):
            left, top, across, down = box["x"], box["y"], box["w"], box["h"]
            if x < left - 1 or y < top - 1 or x + w > left + across + 1 or y + h > top + down + 1:
                return (f"{node['name'] or node['type']} {node['text']!r} is cut by {box['name'] or box['type']}: "
                        f"x {x}+{w} y {y}+{h} in x {left}+{across} y {top}+{down}")
    return None


def uncapped(document):
    """`document` with no label held to fewer than the schema's 16 lines."""
    if isinstance(document, dict):
        return {key: 16 if key == "max-lines" else uncapped(value) for key, value in document.items()}
    return [uncapped(value) for value in document] if isinstance(document, list) else document


def join_capped(drawn_nodes, whole_nodes):
    """A text that is cut after its last allowed line, being taller with more; or nothing."""
    for node, whole in zip(drawn_nodes, whole_nodes, strict=True):
        if node["type"] == "label" and not node["hidden"] and whole["h"] > node["h"] + 1:
            return f"{node['name'] or 'a label'} {node['text']!r} is cut after its lines: {node['h']} of {whole['h']} px"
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
    source = name if isinstance(name, Path) else ROOT / "panel" / "main" / "screens" / f"{name}.lumi.json"
    document.write_text(screenpack.substituted(source.read_text()))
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


def join_outside_round(drawn_nodes, diameter):
    """What of a round panel's screen the glass cuts off: a text, field or code by its corners, a round button by its rim."""
    middle = diameter / 2
    for node in drawn_nodes:
        if node["hidden"] or node["type"] not in ("label", "input", "button", "shapes") or not node["w"]:
            continue
        x, y, w, h = node["x"], node["y"], node["w"], node["h"]
        if node["type"] == "button":
            reach = math.hypot(x + w / 2 - middle, y + h / 2 - middle) + min(w, h) / 2
        else:
            reach = max(math.hypot(cx - middle, cy - middle) for cx in (x, x + w) for cy in (y, y + h))
        if reach > middle + 1:
            return f"{node['name'] or node['type']} reaches {reach - middle:.0f} px past the round edge"
    return None


def join_fault(draw, whole, state, size, shape, drawn_nodes):
    """What is wrong with a join screen drawn as `drawn_nodes`, in words, or nothing. `whole` is the document uncapped."""
    width, height, _ = size
    said = (join_shortened(drawn_nodes) or join_clipped(drawn_nodes, width, height)
            or join_misplaced(drawn_nodes) or (shape == "round" and join_outside_round(drawn_nodes, width)))
    if said:
        return said
    every = []
    drawn(draw, whole, str(state), whole.with_name("uncapped"), size, None, every.extend)
    return join_capped(drawn_nodes, every)


def join_renders(binary, scratch, out):
    """Every state of the server join at each panel size; the number that failed."""
    states = Path(scratch) / "join"
    states.mkdir()
    if subprocess.run([str(binary), "--join", str(states)], check=False).returncode:
        print("FAIL  the test could not write the join's states")
        return 1
    for state in sorted(states.glob("*.json")):   # the screens with a `?` once more, unfolded
        text = state.read_text()
        if '"info":0' in text:
            name, rest = state.name.split(".", 1)
            (states / f"{name}-help.{rest}").write_text(text.replace('"info":0', '"info":1'))
    failed = 0
    whole = Path(scratch) / "pair-uncapped.lumi.json"
    whole.write_text(json.dumps(uncapped(json.loads((ROOT / "panel" / "main" / "screens" / "pair.lumi.json").read_text()))))
    for width, height, dpi, shape in JOIN_SIZES:
        draw = harness.renderer(CARRIER, "--size", f"{width}x{height}", "--dpi", str(dpi), "--shape", shape)
        for state in sorted(states.glob("*.json")):
            name, language, document = state.name.removesuffix(".json").split(".")

            fault = functools.partial(join_fault, draw, whole, state, (width, height, dpi), shape)
            ok = drawn(draw, document, str(state), Path(scratch) / f"join-{name}.{language}", (width, height, dpi), out, fault)
            print(f"{'ok  ' if ok else 'FAIL'}  the server join, {name} ({language}), draws at {width}x{height} {shape}")
            failed += not ok
    return failed


WAITS = (("approval", "Waiting for approval", "In Home Assistant, open Settings > Devices & services and add this panel."),
         ("nothing", "Nothing to show yet", "Connected. In Home Assistant, open Designs and give this panel a screen."),
         ("own server's empty", "Noch kein MQTT-Server", "Tippe auf Einrichten und gib die Adresse des Servers ein.", "Einrichten"),
         ("own server's topic", "Wartet auf ein Design", "Sende es mit Retain an disp/f5747a74/dn/lumilang/doc (nicht verschlüsselt)"),
         ("own server's refusal", "Vom Server abgelehnt", "Benutzername oder Passwort falsch. Tippe auf Ändern.", "Ändern"),
         ("own server's silence", "Verbinde mit MQTT…", "Das Panel versucht es weiter: mqtt://192.168.100.200:1883", "Ändern"))


def past_the_screen(drawn_nodes, height):
    """What of the remote screen's waiting page is above or below the screen, or nothing."""
    for node in drawn_nodes:
        if not node["hidden"] and node["name"].startswith(("wait_", "try")) and (node["y"] < 0 or node["y"] + node["h"] > height):
            return f"{node['name']} is cut: {node['y']}..{node['y'] + node['h']} of {height}"
    return None


def remote_waits(scratch, out):
    """The remote screen's two waiting pages, with and without "Try the demo", at every board's size."""
    plugin = ROOT / "plugin" / "plugins" / "lumilang-remote"
    failed = 0
    for width, height, dpi, shape in JOIN_SIZES:
        draw = harness.renderer(CARRIER, "--size", f"{width}x{height}", "--dpi", str(dpi), "--shape", shape)
        for document in ("demo", "wait"):
            for name, title, detail, *key in WAITS:
                state = json.loads((plugin / "demo.state.json").read_text()) if document == "demo" else {}
                state |= {"page": 0} if document == "demo" else {}
                state |= {"sys_icon": "mdi:home-assistant", "sys_title": title, "sys_detail": detail, "sys_more": 1,
                          "sys_pair": len(key), "sys_key": key[0] if key else "", "sys_verb": "remote.server",
                          "sys_id": "f5747a745db7fa6e46b521a7b8b1e70e"}
                ok = drawn(draw, plugin / f"{document}.lumi.json", json.dumps(state), Path(scratch) / f"{document}-{name}",
                           (width, height, dpi), out, lambda drawn_nodes, tall=height: past_the_screen(drawn_nodes, tall))
                print(f"{'ok  ' if ok else 'FAIL'}  the remote screen's {name} page ({document}) fits {width}x{height} {shape}")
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
    failed += remote_waits(scratch, out)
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
