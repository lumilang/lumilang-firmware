#!/usr/bin/env python3
"""test_event_handlers - no esp_event handler, and nothing it calls, verifies a firmware image.

The default event loop runs every handler on the system event task, whose stack is a few KB. Looking up the slot an update
rolled back verifies the whole image and its signature blocks, which overflowed that stack on a board and crashed it on every boot.
Roots are each function registered with esp_event_handler_register / _instance_register and the callback given to
panel_wifi_start (the handler's own caller); a call through a function pointer or into another file's task is not followed,
which is the point: a task a handler creates is another context. Fails when a root reaches one of VERIFYING.

    python3 tools/test_event_handlers.py            selftest, then check panel/main
    python3 tools/test_event_handlers.py check      the tree only
    python3 tools/test_event_handlers.py selftest   a planted call is found, a task's call and a comment are not

@req OTA-22
"""
import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DIRECTORY = "panel/main"
VERIFYING = ("esp_ota_get_last_invalid_partition", "esp_ota_get_state_partition", "esp_image_verify", "esp_image_verify_bootloader",
             "esp_secure_boot_verify_sbv2_signature_block")
ROOT_REGISTRATION = re.compile(r"\besp_event_handler(?:_instance)?_register\(\s*[^,()]+,\s*[^,()]+,\s*(\w+)")
ROOT_CALLBACK = re.compile(r"\bpanel_wifi_start\(\s*(\w+)\s*\)")
DEFINITION = re.compile(r"^(?:static\s+)?(?:[\w]+[\s\*]+)+?(\w+)\s*\([^;{}]*\)\s*\{", re.MULTILINE)
CALL = re.compile(r"\b(\w+)\s*\(")
NOISE = re.compile(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'', re.DOTALL)
KEYWORDS = {"if", "for", "while", "switch", "return", "sizeof"}


def code_only(text):
    return NOISE.sub(lambda match: re.sub(r"[^\n]", " ", match.group(0)), text)


def functions(code):
    """{name: body} for each function defined at the left margin of `code`."""
    found = {}
    for match in DEFINITION.finditer(code):
        depth, end = 1, match.end()
        while depth and end < len(code):
            depth += (code[end] == "{") - (code[end] == "}")
            end += 1
        found[match.group(1)] = code[match.end():end]
    return found


def findings(sources):
    """['root -> ... -> verifying call'] for the {path: text} given."""
    code = "\n".join(code_only(text) for text in sources.values())
    table = functions(code)
    roots = set(ROOT_REGISTRATION.findall(code)) | set(ROOT_CALLBACK.findall(code))
    found = []
    for root in sorted(roots & set(table)):
        seen, queue = {root}, [(root, [root])]
        while queue:
            name, path = queue.pop(0)
            for callee in CALL.findall(table[name]):
                if callee in VERIFYING:
                    found.append(" -> ".join(path + [callee]))
                elif callee in table and callee not in seen and callee not in KEYWORDS:
                    seen.add(callee)
                    queue.append((callee, path + [callee]))
    return found, len(roots & set(table))


def check():
    sources = {path: path.read_text(errors="replace") for path in sorted((ROOT / DIRECTORY).glob("*.c"))}
    if not sources:
        sys.exit(f"test_event_handlers: no sources in {DIRECTORY}; nothing was checked")
    found, roots = findings(sources)
    if not roots:
        sys.exit("test_event_handlers: no event handler found; the registration pattern no longer matches")
    for chain in found:
        print(f"event handler reaches an image verify: {chain}")
    print(f"test_event_handlers: {len(sources)} sources, {roots} handler roots, {len(found)} findings")
    return 1 if found else 0


PLANT = """
static void note(void)
{
    const void *left = esp_ota_get_last_invalid_partition();
}
static void on_wifi(bool connected)
{
    note();
}
void start(void)
{
    panel_wifi_start(on_wifi);
}
"""
GOOD = PLANT.replace("    note();", "    xTaskCreate(note_task, \"note\", 8192, NULL, 3, NULL);   /* note() runs there */") \
            .replace("static void note(void)", "static void note_task(void *argument)")
REGISTERED = PLANT.replace("panel_wifi_start(on_wifi);", "esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi, NULL);")


def selftest():
    failed = 0
    for name, text, want in (("a callback that reaches the lookup", PLANT, 1), ("a registered handler that does", REGISTERED, 1),
                             ("a task the handler starts", GOOD, 0)):
        found, _ = findings({"plant.c": text})
        if len(found) != want:
            print(f"selftest: {name} gave {found}, want {want}")
            failed += 1
    print(f"test_event_handlers selftest: {3 - failed}/3 ok")
    return 1 if failed else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("command", nargs="?", choices=("selftest", "check"), help="one step alone; without it, the selftest and then the check")
    steps = {"check": (check,), "selftest": (selftest,), None: (selftest, check)}[parser.parse_args().command]
    return next((code for code in map(lambda step: step(), steps) if code), 0)


if __name__ == "__main__":
    sys.exit(main())
