#!/usr/bin/env python3
"""test_ai_panel - ai-panel's parts without a network on the host (SEC-43, SEC-44, SEC-45, SEC-71).

Builds test_ai_panel.c with the plugin's design check and its record of a right that ends, under ASan+UBSan, and gives it the shared cases of
lumilang-interfaces/vectors/mcp-design.json, which the service reads too. Compares the lists in design_gate.c with mcp-panel/values.json.
Then runs session.c, linked with the ESP-IDF tree's PSA crypto (test_plug_verify.py's crypto_library(), IDF_PATH), on vectors/mcp-panel.json,
and link.c on vectors/mcp-session.json (test_ai_link.py).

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
for folder in ("panel/test", "tools"):
    sys.path.insert(0, str(ROOT / folder))

import fetchdep  # noqa: E402
import test_ai_link  # noqa: E402
import test_plug_verify  # noqa: E402  - crypto_library()

PLUGIN = ROOT / "plugin" / "plugins" / "ai-panel"
LINK = ROOT / "plugin" / "plugins" / "mqtt-link"
ENGINE = ROOT / "lumilang" / "engine"
LUMINODE = [ENGINE / "luminode.c", ENGINE / "luminode_merge.c", ENGINE / "generated" / "lumilang_words.c", ENGINE / "generated" / "lumilang_value.c",
            ROOT / "lumilang" / "ports" / "host" / "lumilang_port_host.c"]


def lists(source):
    """The lists as design_gate.c spells them, by the engine's names for its ids."""
    ids = (ENGINE / "generated" / "lumilang_ids.h").read_text()
    spelled = {name: word for name, word in re.findall(r'(LUMI(?:K|VV)_\w+)\s*= \d+,\s*/\* "([^"]+)"', ids)}
    rows = [[]]
    for name, value in re.findall(r"\{(0|LUMIK_\w+), (\w+)\}", re.search(r"RULES\[\] = \{(.*?)\n\};", source, re.S).group(1)):
        rows.append([]) if name == "0" else rows[-1].append((spelled[name], value))
    anywhere, document, action = rows[1], rows[2], rows[8]
    kinds, input_kinds = ([spelled[name] for name in re.findall(r"LUMIVV_\w+", re.search(rf"\b{array}\[\] = \{{(.*?)\}};", source, re.S).group(1))] for array in ("KINDS", "INPUT_KINDS"))
    verbs = re.findall(r'begins\(text, "(\w+\.)"\)', source.split("static bool verb")[1].split("}")[0]) + re.findall(r'strcmp\(text, "(\w+)"\)', source)
    return {"top": [name for name, _ in document] + ["_"], "kinds": kinds, "input_kinds": input_kinds, "verbs_refused": verbs,
            "members_refused": [name for name, value in anywhere if value == "REFUSED"] + ["script"],
            "actions": [name for name, value in action if value in ("EMIT", "SET")], "action_looks": [name for name, value in action if value not in ("EMIT", "SET")]}


def noted(value):
    """Whether a member `_`, a note for people, holds more than text."""
    if isinstance(value, list):
        return any(map(noted, value))
    return isinstance(value, dict) and any(isinstance(inner, (dict, list)) if name == "_" else noted(inner) for name, inner in value.items())


COMPILE = [os.environ.get("CC", "cc"), "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-O1", "-g", f"-I{PLUGIN / 'include'}"]


EITHER = 8   # designs mcp-design.json refuses for a note that holds more than text; the panel may take them
SERVICE_ONLY = 65   # cases of mcp-panel.json with no question for the panel's session: the service's half, and pairing until the panel has it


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


def session_check(interfaces, scratch):
    cases = json.loads((interfaces / "vectors" / "mcp-panel.json").read_text())["cases"]
    asked = [(case["shows"], *question) for case in cases if (question := session_question(case))]
    print(f"test_ai_session: {len(cases) - len(asked)} of {len(cases)} cases are not the panel's session")
    if len(cases) - len(asked) != SERVICE_ONLY:
        return 1
    shown = {case["shows"]: case for case in cases}
    good, no = shown["the welcome, and the same keys on the panel"], shown["a welcome that says no"]
    own = "own " + " ".join((good["prologue"], good["link"], good["mcp_public"], good["once"], good["hello_payload"], good["noise"], no["out"]["noise"]))
    library, includes = test_plug_verify.crypto_library()
    binary = scratch / "test_ai_session"
    subprocess.run([*COMPILE, "-o", str(binary), f"-I{LINK / 'include'}", *includes, str(HERE / "test_ai_session.c"), str(PLUGIN / "session.c"),
                    str(LINK / "mqtt_link_pair.c"), str(LINK / "mqtt_link_mac.c"),
                    str(library)], check=True)
    ran = subprocess.run([str(binary)], input="\n".join([question for _, question, _ in asked] + [own]), text=True, stdout=subprocess.PIPE)
    given = ran.stdout.splitlines()
    wrong = [shows for (shows, _, out), line in zip(asked, given) if line.strip() != out]
    print(f"test_ai_session: {len(asked)} vectors, wrong: {wrong or 'none'}")
    if ran.returncode or wrong or len(given) != len(asked):
        return 1
    binary = scratch / "test_ai_link"
    subprocess.run([*COMPILE, "-o", str(binary), f"-I{LINK / 'include'}", *includes, str(HERE / "test_ai_link.c"), str(PLUGIN / "link.c"), str(PLUGIN / "session.c"),
                    str(LINK / "mqtt_link_pair.c"), str(LINK / "mqtt_link_mac.c"), str(library)], check=True)
    return test_ai_link.check(interfaces, binary)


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
    either = sum(not case["ok"] and noted(case["document"]) for case in cases)
    print(f"test_ai_panel: {either} of {len(cases)} designs may be taken or refused")
    if either != EITHER:
        return 1
    text = "".join(f"{'-' if not case['ok'] and noted(case['document']) else int(case['ok'])} {json.dumps(case['document'], ensure_ascii=False)}\n" for case in cases)
    lwjson = Path(fetchdep.source_dir(ROOT / "lumilang" / "engine" / "deps" / "lwjson.json")) / "lwjson" / "src"
    with tempfile.TemporaryDirectory(prefix="ai-panel-") as scratch:
        binary = Path(scratch) / "test_ai_panel"
        subprocess.run([*COMPILE, "-o", str(binary), f"-I{ENGINE}", f"-I{ENGINE / 'generated'}", f"-I{ENGINE.parent / 'include'}", f"-I{ROOT / 'plugin' / 'host' / 'shim'}", f"-I{lwjson / 'include'}",
                        str(HERE / "test_ai_panel.c"), str(PLUGIN / "design_gate.c"), str(PLUGIN / "grant.c"), *map(str, LUMINODE),
                        str(lwjson / "lwjson" / "lwjson_stream.c")], check=True)
        return subprocess.run([str(binary)], input=text, text=True).returncode or session_check(interfaces, Path(scratch))


if __name__ == "__main__":
    sys.exit(main())
