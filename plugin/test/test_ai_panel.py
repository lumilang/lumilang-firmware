#!/usr/bin/env python3
"""test_ai_panel - ai-panel's parts without a network on the host (SEC-43, SEC-44, SEC-45, SEC-71).

Builds test_ai_panel.c with the plugin's design check and its record of a right that ends, under ASan+UBSan, and gives it the shared cases of
lumilang-interfaces/vectors/mcp-design.json, which the service reads too. Compares the lists in design_gate.c with mcp-panel/values.json.
Then runs session.c, linked with the ESP-IDF tree's PSA crypto (test_plug_verify.py's crypto_library(), IDF_PATH), on vectors/mcp-panel.json.

    python3 plugin/test/test_ai_panel.py [--interfaces DIRECTORY]
"""
import json
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(ROOT / "panel" / "test"))
sys.path.insert(0, str(ROOT / "tools"))

import fetchdep  # noqa: E402
import test_plug_verify  # noqa: E402  - crypto_library()

PLUGIN = ROOT / "plugin" / "plugins" / "ai-panel"
LINK = ROOT / "plugin" / "plugins" / "mqtt-link"
JSON_STREAM = ROOT / "panel" / "components" / "json_stream"


def words(text):
    return [word.split("=")[0] for word in text.split()]


def lists(source):
    """The lists as design_gate.c spells them, joined where a string goes over two lines."""
    source = re.sub(r'"\s*\n\s*"', "", source)
    rules = {name: words(text) for name, text in re.findall(r"\[(\w+) - ANY\] = \{\"([^\"]*)\"", source)}
    named = {name: words(text) for name, text in re.findall(r"static const char (\w+)\[\] = \"([^\"]*)\";", source)}
    refused = re.findall(r"([\w-]+)=!", re.search(r"\[ANY - ANY\] = \{\"([^\"]*)\"", source).group(1))
    verbs = re.findall(r'begins\(text, "(\w+\.)"\)', source) + words(re.search(r'listed\("(home[^"]*)"', source).group(1))
    return {"top": rules["DOCUMENT"], "kinds": named["KINDS"], "input_kinds": named["INPUT_KINDS"], "members_refused": refused, "verbs_refused": verbs,
            "actions": [word for word in rules["ACTION"] if word in ("emit", "set")], "action_looks": [word for word in rules["ACTION"] if word not in ("emit", "set")]}


COMPILE = [os.environ.get("CC", "cc"), "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-O1", "-g", f"-I{PLUGIN / 'include'}"]


def session_question(case):
    """A vector as test_ai_session.c reads it, and the answer it must print; None for the service's half."""
    ends = " ".join(case.get(name) or "-" for name in ("prologue", "link", "mcp_public", "once"))
    if case["do"] == "hello_make":
        return f"hello {ends} {case['payload']}", case["out"]
    if case["do"] == "welcome_take":
        out = case["out"]
        return f"welcome {ends} {case['hello_payload']} {case['noise']}", " ".join((out["payload"], out["up"], out["down"])) if out else "null"
    if case["do"] == "welcome_judge":
        return f"judge {ends} {case['hello_payload']} {case['message'] or '-'}", case["out"] or "null"
    if case["do"] == "parts_take":
        came = " ".join(f"{now} {part or '-'}" for now, part in case["arrivals"])
        return (f"parts {case['key']} {case['max']} {len(case['arrivals'])} {came}",
                " ".join(f"{one['number']} {one['kind']} {one['payload']}" for one in case["out"]))
    return None


def session_check(interfaces, scratch, lwjson):
    cases = json.loads((interfaces / "vectors" / "mcp-panel.json").read_text())["cases"]
    asked = [(case["shows"], *question) for case in cases if (question := session_question(case))]
    shown = {case["shows"]: case for case in cases}
    good, no = shown["the welcome, and the same keys on the panel"], shown["a welcome that says no"]
    own = "own " + " ".join((good["prologue"], good["link"], good["mcp_public"], good["once"], good["hello_payload"], good["noise"], no["out"]["noise"]))
    library, includes = test_plug_verify.crypto_library()
    binary = scratch / "test_ai_session"
    subprocess.run([*COMPILE, "-o", str(binary), f"-I{LINK / 'include'}", f"-I{JSON_STREAM / 'include'}", f"-I{lwjson / 'include'}", *includes, str(HERE / "test_ai_session.c"), str(PLUGIN / "session.c"),
                    str(LINK / "mqtt_link_pair.c"), str(LINK / "mqtt_link_mac.c"),
                    str(JSON_STREAM / "json_stream.c"), str(lwjson / "lwjson" / "lwjson_stream.c"), str(library)], check=True)
    ran = subprocess.run([str(binary)], input="\n".join([question for _, question, _ in asked] + [own]), text=True, stdout=subprocess.PIPE)
    given = ran.stdout.splitlines()
    wrong = [shows for (shows, _, out), line in zip(asked, given) if line.strip() != out]
    print(f"test_ai_session: {len(asked)} vectors, wrong: {wrong or 'none'}")
    return ran.returncode or bool(wrong) or len(given) != len(asked)


def main():
    if "-h" in sys.argv or "--help" in sys.argv:
        print(__doc__)
        return 0
    interfaces = Path(sys.argv[sys.argv.index("--interfaces") + 1]) if "--interfaces" in sys.argv else ROOT / "lumilang-interfaces"
    design = json.loads((interfaces / "mcp-panel" / "values.json").read_text())["design"]
    for name, mine in lists((PLUGIN / "design_gate.c").read_text()).items():
        if sorted(mine) != sorted(design[name]):
            sys.exit(f"test_ai_panel: design_gate.c's {name} is not values.json's: {sorted(set(mine) ^ set(design[name]))}")
    cases = json.loads((interfaces / "vectors" / "mcp-design.json").read_text())["cases"]
    text = "".join(f"{int(case['ok'])} {json.dumps(case['document'], ensure_ascii=False)}\n" for case in cases)
    lwjson = Path(fetchdep.source_dir(ROOT / "lumilang" / "engine" / "deps" / "lwjson.json")) / "lwjson" / "src"
    with tempfile.TemporaryDirectory(prefix="ai-panel-") as scratch:
        binary = Path(scratch) / "test_ai_panel"
        subprocess.run([*COMPILE, "-o", str(binary), f"-I{JSON_STREAM / 'include'}", f"-I{lwjson / 'include'}",
                        str(HERE / "test_ai_panel.c"), str(PLUGIN / "design_gate.c"), str(PLUGIN / "grant.c"),
                        str(JSON_STREAM / "json_stream.c"), str(lwjson / "lwjson" / "lwjson_stream.c")], check=True)
        return subprocess.run([str(binary)], input=text, text=True).returncode or session_check(interfaces, Path(scratch), lwjson)


if __name__ == "__main__":
    sys.exit(main())
