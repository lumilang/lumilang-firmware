#!/usr/bin/env python3
"""The network question's two answers are on the glass, and tappable, on the screens a panel can have (PLG-150).

    python3 plugin/plugins/python-host/test_consent_fit.py     (needs lumilang/render_harness built: lumilang/render_harness/build.py)

Renders the panel's screen consent_ask (panel/main/screens) with lumilang/render_harness on the screens in SCREENS, for an app
with the longest id and no secret, one, and six of the longest name and address (SEC-67). `python_host_deny` and
`python_host_allow` must lie inside the screen without scrolling (and their centres inside a round one), at least 7 mm wide and
high (lumilang/TOUCH.md) and not on top of each other; no text is cut; without a secret nothing scrolls, and all of it is centred;
and the question's line stands at least a fifth taller than the explanation's, so it reads as the heading.
Local editing's screen says its texts whole, and its sheet (sys_agent) each of its questions, in both languages: a value past the engine's bounds is
shown as written, or cut.

@req PLG-150 @req PLG-198
"""
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "lumilang"))
from pngread import decode_png  # noqa: E402

HARNESS = ROOT / "lumilang" / "render_harness" / "build" / "render_harness"
SCREENS = [("240x240", 265, "round"), ("320x170", 191, "rect"), ("170x320", 191, "rect"), ("320x240", 167, "rect"), ("240x320", 167, "rect"),
           ("480x320", 165, "rect"), ("480x480", 170, "rect"), ("800x480", 133, "rect")]
TOUCH_MILLIMETRES = 7


HEADING_RATIO = 1.2


LONGEST = "a-secret-name15 to https://" + "a-long-host-name." * 5 + "io"   # 15 characters and 95 with the scheme: cap_secret.h's room


SHORT = "token to https://api.example.com"
LONGEST_APP = "fifteen-letters"   # cap_secret.h's CAP_SECRET_ID_BYTES, PluginFS's bound of an app's id


TEXTS = 3   # the title, the reach and the line above the secrets
CUE_MILLIMETRES = 0.5   # of the first secret's line: enough to see that the text goes on
LETTER = 200   # the least of a pixel's three colours in a letter; the scrollbar and the answers are darker


def nodes_of(node: dict):
    yield node
    for child in node.get("children", []):
        yield from nodes_of(child)


def question(kept: tuple = ()) -> dict:
    """The question as python_host.c fills it in, for an app with the secrets `kept`. @req SEC-67"""
    source = (ROOT / "plugin" / "plugins" / "python-host" / "python_host.c").read_text()
    label = json.loads('"' + "".join(re.findall(r'"((?:[^"\\]|\\.)*)"', source.split("snprintf(said, sizeof said, ")[1].split(", kept);")[0])) + '"')
    text = (ROOT / "panel" / "main" / "screens" / "consent_ask.lumi.json").read_text()
    text = text.replace("$", LONGEST_APP, 1)
    for secret in kept:
        text = text.replace("|| 1", "|| 0").replace("$", label.replace("%s", secret))
    return json.loads(text.replace("$", "").replace("#", str(len(kept))))


def texts_of(asked: dict) -> list:
    """The question's texts, each with an id to find it by in the dump."""
    labels = [node for node in nodes_of(asked["root"]) if node["type"] == "label" and "refused_title" not in node.get("id", "")]
    for at, node in enumerate(labels):
        node["id"] = f"text_{at}"
    return labels


def text_problems(scratch: Path, name: str, kept: tuple, screen: tuple) -> list:
    """Every line of the text whole, and both answers on the glass while it scrolls; the plain question scrolls nowhere. @req PLG-150 @req SEC-67"""
    asked = question(kept)
    labels = texts_of(asked)
    document, shown = scratch / "asked.lumi.json", []
    for lines in (None, 20):
        for node in labels:
            node["max-lines"] = lines or node["max-lines"]
        document.write_text(json.dumps(asked))
        shown.append(render(document, scratch, *screen))
        lost = rim_problems(scratch / "out.png", screen[2])
    heights = [{node["name"]: node["h"] for node in panel["nodes"] if node["name"].startswith("text_")} for panel in shown]
    problems = [] if heights[0] == heights[1] else [f"a text is cut: {heights[0]}, whole {heights[1]}"]
    if not kept and any(node.get("scroll_y_max", 0) > 0 for node in shown[0]["nodes"]):
        problems.append("the question scrolls")
    problems += lost + secret_problems(shown[0], len(heights[0]), len(kept))
    return [f"{name}: {problem}" for problem in problems + answer_problems(answers(shown[0]), shown[0], *screen[1:])]


def secret_problems(panel: dict, drawn: int, kept: int) -> list:
    """A line for every secret, and the first one begins in view, so a person sees there is more to scroll to."""
    texts = TEXTS + kept if kept else TEXTS - 1
    problems = [] if drawn == texts else [f"{drawn} texts are drawn, not {texts}"]
    nodes = {node["name"]: node for node in panel["nodes"]}
    text, secret = nodes["python_host_ask_box"], nodes.get(f"text_{TEXTS}")
    end = text["y"] + text["h"]
    if secret and secret["y"] + CUE_MILLIMETRES * panel["panel"]["dpi"] / 25.4 > end:
        problems.append(f"the first secret starts at {secret['y']} px and the text's area ends at {end}")
    return problems


def rim_problems(picture: Path, shape: str) -> list:
    """No letter outside a round glass."""
    if shape != "round":
        return []
    width, height, rows = decode_png(picture.read_bytes())
    lost = sum(min(row[x * 3:x * 3 + 3]) > LETTER for y, row in enumerate(rows) for x in range(width)
               if (x + 0.5 - width / 2) ** 2 + (y + 0.5 - height / 2) ** 2 > (width / 2) ** 2)
    return [f"{lost} pixels of letters lie outside the round glass"] if lost else []


def answers(panel: dict) -> dict:
    return {node["name"]: node for node in panel["nodes"] if node["name"] in ("python_host_deny", "python_host_allow")}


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


def screen_said(scratch: Path, name: str, state: dict) -> tuple:
    """What the panel's screen `name` says with `state`, and what is wrong with its values' bounds."""
    told, dump = scratch / "state.json", scratch / "sheet.json"
    told.write_text(json.dumps(state))
    ran = subprocess.run([str(HARNESS), "--doc", str(ROOT / "panel" / "main" / "screens" / f"{name}.lumi.json"), "--state", str(told),
                          "--size", "320x240", "--dpi", "167", "--out", str(scratch / "sheet.png"), "--dump", str(dump)],
                         capture_output=True, text=True)
    log = ran.stderr + ran.stdout
    if ran.returncode or "does not compile" in log or "text is cut" in log:
        return [], [f"{name} with {state}: {log[-200:]}"]
    texts = [node.get("text", "") for node in json.loads(dump.read_text())["nodes"]]
    return texts, [f"{name} shows a formula: {text}" for text in texts if "{" in text]


def sheet_problems(scratch: Path) -> list:
    """Every question local_edit_session.c asks with sys_agent, its button in the question's word, and local_edit.c's states. @req PLG-198"""
    problems, said = [], set()
    for german, ask in ((german, ask) for german in (0, 1) for ask in range(5)):
        texts, wrong = screen_said(scratch, "sys_agent", {"k": 2, "t": 1, "left": "4:59", "n": LONGEST_APP, "de": german, "ask": ask,
                                                         "app": " App" if ask > 2 else "", "said": ""})
        heading = next((text for text in texts if LONGEST_APP in text), "?")
        if heading.split()[0].rstrip(":") not in texts:
            wrong.append(f"no button says what '{heading}' asks: {texts}")
        said.add(tuple(texts))
        problems += wrong
    for on in range(5):
        problems += screen_said(scratch, "local_edit", {"on": on, "py": 1, "address": "192.168.100.100", "code": "123 456"})[1]
    return problems + ([] if len(said) == 10 else [f"{len(said)} different questions, not 10"])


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
        sheet = sheet_problems(scratch)
        print(f"  {'ok  ' if not sheet else 'FAIL'}  Local editing's questions: {'; '.join(sheet) or 'whole in both languages'}")
        failures += bool(sheet)
        for size, dpi, shape in SCREENS:
            heading = heading_problems(render(lines, scratch, size, dpi, shape))
            panel = render(document, scratch, size, dpi, shape)
            problems = centring_problems(panel) + heading
            for name, kept in (("no secret", ()), ("one", (SHORT,)), ("one, the longest", (LONGEST,)), ("six, the longest", (LONGEST,) * 6)):
                problems += text_problems(scratch, name, kept, (size, dpi, shape))
            print(f"  {'ok  ' if not problems else 'FAIL'}  {size} at {dpi} dpi, {shape}: {'; '.join(problems) or 'both answers on the glass'}")
            failures += bool(problems)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
