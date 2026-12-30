#!/usr/bin/env python3
"""The network question's two answers are on the glass, and tappable, on the screens a panel can have (PLG-150).

    python3 plugin/plugins/python-host/test_consent_fit.py     (needs lumilang/render_harness built: lumilang/render_harness/build.py)

Renders the panel's screen consent_ask (panel/main/screens) with lumilang/render_harness at 240x240 round 265 dpi, 320x170 191 dpi, 320x240 167 dpi
and 480x320 165 dpi, and requires `python_host_deny` and `python_host_allow` to lie inside the screen (and their centres
inside a round one) and, when all of it fits, centred, at least 7 mm wide and 7 mm high (lumilang/TOUCH.md), and not on top of each other;
and the question's line to stand at least a fifth taller than the explanation's, so it reads as the heading. With six stored secrets of the longest name and address, each is shown whole (SEC-67).

@req PLG-150
"""
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
HARNESS = ROOT / "lumilang" / "render_harness" / "build" / "render_harness"
SCREENS = [("240x240", 265, "round"), ("320x170", 191, "rect"), ("320x240", 167, "rect"), ("480x320", 165, "rect")]
TOUCH_MILLIMETRES = 7


HEADING_RATIO = 1.2


LONGEST = "a-secret-name15 to https://" + "a-long-host-name." * 5 + "io"   # 15 characters and 95 with the scheme: cap_secret.h's room


def nodes_of(node: dict):
    yield node
    for child in node.get("children", []):
        yield from nodes_of(child)


def question(kept: tuple = ()) -> dict:
    """The question as python_host.c fills it in, for an app with the secrets `kept`. @req SEC-67"""
    source = (ROOT / "plugin" / "plugins" / "python-host" / "python_host.c").read_text()
    label = json.loads('"' + "".join(re.findall(r'"((?:[^"\\]|\\.)*)"', source.split("snprintf(said, sizeof said, ")[1].split(", kept);")[0])) + '"')
    text = (ROOT / "panel" / "main" / "screens" / "consent_ask.lumi.json").read_text()
    text = text.replace("$ ", "", 1)   # the title without the app
    for secret in kept:
        text = text.replace("|| 1", "|| 0").replace("$", label.replace("%s", secret))
    return json.loads(text.replace("$", ""))


def secret_problems(scratch: Path, size: str, dpi: int, shape: str) -> list:
    """Six secrets with the longest names and addresses: every line whole, and both answers still there to scroll to. @req SEC-67"""
    asked = question((LONGEST,) * 6)
    for at, node in enumerate(node for node in nodes_of(asked["root"]) if node.get("text") == LONGEST):
        node["id"] = f"secret_{at}"
    alone = {**asked, "root": {"type": "col", "width": "fill", "children": [
        {"type": "label", "id": "whole", "class": "reach", "width": "fill", "text": LONGEST, "text-overflow": "wrap", "max-lines": 20}]}}
    document = scratch / "secrets.lumi.json"
    heights = []
    for shown in (alone, asked):
        document.write_text(json.dumps(shown))
        heights.append({node["name"]: node["h"] for node in render(document, scratch, size, dpi, shape)["nodes"]})
    whole = heights[0]["whole"]
    lines = [height for name, height in heights[1].items() if name.startswith("secret_")]
    problems = [] if len(lines) == 6 and min(lines) >= whole else [f"six secrets show as {lines} px, one whole line is {whole} px"]
    return problems + ([] if {"python_host_deny", "python_host_allow"} <= set(heights[1]) else ["six secrets push an answer out"])


def line_heights(document: dict) -> dict:
    """One line of the question's and of the explanation's classes, alone: the height each font gives a line."""
    by_id = {}
    def walk(node):
        by_id[node.get("id")] = node
        for child in node.get("children", []):
            walk(child)
    walk(document["root"])
    lines = [{"type": "label", "id": name, "class": by_id[name]["class"], "text": "Ag"}
             for name in ("python_host_ask_title", "python_host_ask_reach")]
    return {**document, "root": {"type": "col", "children": lines}}


def heading_problems(panel: dict) -> list:
    heights = {node["name"]: node["h"] for node in panel["nodes"] if node["name"].startswith("python_host_ask_")}
    title, reach = heights.get("python_host_ask_title", 0), heights.get("python_host_ask_reach", 0)
    if not reach or title < HEADING_RATIO * reach:
        return [f"the question's line is {title} px, the explanation's {reach} px: not a heading"]
    return []


def render(document: Path, scratch: Path, size: str, dpi: int, shape: str) -> dict:
    dump = scratch / "dump.json"
    ran = subprocess.run([str(HARNESS), "--doc", str(document), "--size", size, "--dpi", str(dpi), "--shape", shape,
                          "--out", str(scratch / "out.png"), "--dump", str(dump)], capture_output=True, text=True)
    if ran.returncode:
        raise RuntimeError(ran.stderr[-300:])
    return json.loads(dump.read_text())


def answer_problems(found: dict, panel: dict, dpi: int, shape: str) -> list:
    """Each answer inside the screen (and a round one), big enough to touch, and the two apart."""
    width, height = panel["panel"]["w"], panel["panel"]["h"]
    problems = ["an answer is missing"] if len(found) != 2 else []
    for name, node in found.items():
        x, y, node_width, node_height = node["x"], node["y"], node["w"], node["h"]
        if x < 0 or y < 0 or x + node_width > width or y + node_height > height:
            problems.append(f"{name} leaves the screen ({x},{y} {node_width}x{node_height})")
        if shape == "round" and (node["cx"] - width / 2) ** 2 + (node["cy"] - height / 2) ** 2 > (width / 2) ** 2:
            problems.append(f"{name}'s centre is outside the round glass")
        if min(node_width, node_height) * 25.4 / dpi < TOUCH_MILLIMETRES:
            problems.append(f"{name} is under {TOUCH_MILLIMETRES} mm")
    if len(found) == 2:
        first, second = found["python_host_deny"], found["python_host_allow"]
        if first["x"] < second["x"] + second["w"] and second["x"] < first["x"] + first["w"] \
                and first["y"] < second["y"] + second["h"] and second["y"] < first["y"] + first["h"]:
            problems.append("the answers overlap")
    return problems


def centring_problems(panel: dict) -> list:
    """The answers are centred beside the scrollbar's lane, and what fits is centred between top and bottom."""
    width, height = panel["panel"]["w"], panel["panel"]["h"]
    content = [node for node in panel["nodes"] if node["name"] in ("python_host_ask_title", "python_host_ask_reach",
                                                                   "python_host_deny", "python_host_allow")]
    if len(content) != 4:
        return []
    left, right = min(node["x"] for node in content), width - max(node["x"] + node["w"] for node in content)
    if abs(left - right) > 0.02 * width:
        return [f"the question sits {left} px from the left and {right} px from the right"]
    if any(node.get("scroll_y_max", 0) > 0 for node in panel["nodes"]):
        return []
    above = min(node["y"] for node in content)
    below = height - max(node["y"] + node["h"] for node in content)
    return [f"the question sits {above} px from the top and {below} px from the bottom"] if abs(above - below) > 0.1 * height else []


def main() -> int:
    if not HARNESS.exists():
        print(f"FAIL  {HARNESS} is not built: python3 lumilang/render_harness/build.py")
        return 1
    failures = 0
    with tempfile.TemporaryDirectory() as directory:
        scratch = Path(directory)
        document = scratch / "question.lumi.json"
        document.write_text(json.dumps(question()))
        lines = scratch / "heading_probe.lumi.json"
        lines.write_text(json.dumps(line_heights(question())))
        for size, dpi, shape in SCREENS:
            heading = heading_problems(render(lines, scratch, size, dpi, shape))
            panel = render(document, scratch, size, dpi, shape)
            found = {node["name"]: node for node in panel["nodes"] if node["name"] in ("python_host_deny", "python_host_allow")}
            problems = answer_problems(found, panel, dpi, shape) + centring_problems(panel) + heading + secret_problems(scratch, size, dpi, shape)
            print(f"  {'ok  ' if not problems else 'FAIL'}  {size} at {dpi} dpi, {shape}: {'; '.join(problems) or 'both answers on the glass'}")
            failures += bool(problems)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
