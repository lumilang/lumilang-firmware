#!/usr/bin/env python3
"""test_ai_panel - ai-panel's parts without a network on the host (SEC-43, SEC-44, SEC-71).

Builds test_ai_panel.c with the plugin's design check and its record of a right that ends, under ASan+UBSan, and gives it the shared cases of
lumilang-interfaces/vectors/mcp-design.json, which the service reads too. Compares the lists in design_gate.c with mcp-panel/values.json.

    python3 plugin/test/test_ai_panel.py [--interfaces DIRECTORY]
"""
# @req SEC-43 @req SEC-44 @req SEC-71
import json
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(ROOT / "tools"))

import fetchdep  # noqa: E402

PLUGIN = ROOT / "plugin" / "plugins" / "ai-panel"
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
        subprocess.run([os.environ.get("CC", "cc"), "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-O1", "-g",
                        "-o", str(binary), f"-I{PLUGIN / 'include'}", f"-I{JSON_STREAM / 'include'}", f"-I{lwjson / 'include'}",
                        str(HERE / "test_ai_panel.c"), str(PLUGIN / "design_gate.c"), str(PLUGIN / "grant.c"),
                        str(JSON_STREAM / "json_stream.c"), str(lwjson / "lwjson" / "lwjson_stream.c")], check=True)
        return subprocess.run([str(binary)], input=text, text=True).returncode


if __name__ == "__main__":
    sys.exit(main())
