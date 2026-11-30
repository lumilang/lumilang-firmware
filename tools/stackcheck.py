#!/usr/bin/env python3
"""stackcheck - a task whose stack is in PSRAM reaches no flash. @req DEV-35

A flash access (NVS, partition, OTA, esp_flash) disables the cache, and ESP-IDF asserts in
`spi_flash_disable_interrupts_caches_and_other_cpu` when the calling task's stack is in PSRAM:
the board resets. A host test and QEMU never see it. The Tab5 reset every 2.1 minutes on it.

    stackcheck.py check      every PSRAM-stack task is allowed here and its file has no flash call
    stackcheck.py selftest   fixtures: a creation, an unlisted task and a flash call each fail

A creation is any `xTaskCreate*WithCaps`, `xTaskCreateStatic` or `stack_caps` setting. Each must be in ALLOWED with its
reason, and the file creating it holds no FLASH call at all (the approximation of "its call graph":
a flash call anywhere in the file is refused, so a helper added later cannot slip in).
A flash call in another file, reached through a call, is not seen: the reason in ALLOWED is the claim.
Prefer a plain xTaskCreate (internal stack, 4 KB) and keep PSRAM for queues and buffers.
"""
import os
import re
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from csource import blank_c_comments_and_strings

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SCANNED = ("panel", "components", "plugin")
SKIPPED = re.compile(r"(^|/)(test|tests|host|managed_components|sets|build[^/]*)/")

# file -> why its PSRAM-stack task never reaches flash. A new line needs a reader's agreement.
ALLOWED = {
    "panel/main/panel_input.c": "the touch sampler; tools/stackbound.json's `touch` is a psram task, so CI's stackbound check "
                                "fails when its call graph reaches flash or the cache-off entry (DEV-54)",
    "plugin/caps/cap_python/cap_python.c": "runs the interpreter and host callbacks into plugin state; no file, NVS or partition access",
    "plugin/caps/cap_python/python_dev_session.c": "the dev session's worker (the interpreter) and its http task "
                                                   "(cap_https_request_stream, esp_http_client and TLS); no file, NVS or "
                                                   "partition access, and cap_https.c holds no flash call (DEV-49, dev images only)",
}

# spi_flash_cache_enabled() only reads whether the cache is on, so it reaches no flash.
FLASH = re.compile(r"\b(nvs_\w+|esp_partition_\w+|esp_ota_\w+|spi_flash_(?!cache_enabled\b)\w+|esp_flash_\w+|esp_vfs_\w+|"
                   r"fopen|fread|fwrite|cap_ident_\w+)\s*\(")
CREATION = re.compile(r"\b(xTaskCreate\w*WithCaps|xTaskCreateStatic\w*|stack_alloc_caps|stack_caps)\b")


def creations(text):
    """Line numbers of each PSRAM-stack creation in already-blanked C text."""
    return [text.count("\n", 0, hit.start()) + 1 for hit in CREATION.finditer(text)]


def findings(path, source):
    """The refusals for one file's text."""
    text = blank_c_comments_and_strings(source)
    made = creations(text)
    if not made:
        return []
    out = []
    if path not in ALLOWED:
        out += [f"{path}:{line}: a task stack in PSRAM; use xTaskCreate, or list the file in stackcheck.ALLOWED with its reason" for line in made]
    for flash in FLASH.finditer(text):
        out.append(f"{path}:{text.count(chr(10), 0, flash.start()) + 1}: {flash.group(1)}() in a file that makes a PSRAM-stack task "
                   f"(line {made[0]}); a flash access there asserts")
    return out


def tracked():
    names = subprocess.run(["git", "-C", ROOT, "ls-files", "*.c"], capture_output=True, text=True, check=True).stdout.split()
    return [name for name in names if name.split("/")[0] in SCANNED and not SKIPPED.search(name)]


def check():
    problems = []
    for name in tracked():
        with open(os.path.join(ROOT, name), encoding="utf-8", errors="replace") as handle:
            problems += findings(name, handle.read())
    stale = [name for name in ALLOWED if not creations(blank_c_comments_and_strings(open(os.path.join(ROOT, name)).read()))]
    problems += [f"{name}: listed in ALLOWED but makes no PSRAM-stack task; remove the line" for name in stale]
    print("\n".join(problems) or f"stackcheck: {len(tracked())} files, no PSRAM-stack task reaches flash")
    return 1 if problems else 0


def selftest():
    safe = "static void work(void) { nvs_open(0); }\nvoid start(void) { xTaskCreate(work, \"w\", 4096, 0, 1, 0); }\n"
    psram = "void start(void) { xTaskCreateWithCaps(work, \"w\", 4096, 0, 1, &h, MALLOC_CAP_SPIRAM); }\n"
    quoted = "void start(void) { puts(\"xTaskCreateWithCaps nvs_open(\"); } // xTaskCreateStatic\n"
    cases = [
        ("a plain xTaskCreate may reach NVS", findings("panel/x.c", safe), False),
        ("a PSRAM stack in an unlisted file", findings("panel/x.c", psram), True),
        ("a flash call beside a PSRAM stack", findings("plugin/caps/cap_python/cap_python.c", psram + "void f(void) { nvs_open(0); }\n"), True),
        ("a listed PSRAM stack without flash", findings("plugin/caps/cap_python/cap_python.c", psram), False),
        ("reading the cache's state reaches no flash",
         findings("plugin/caps/cap_python/cap_python.c", psram + "int f(void) { return spi_flash_cache_enabled(); }\n"), False),
        ("a spi_flash read beside a PSRAM stack",
         findings("plugin/caps/cap_python/cap_python.c", psram + "void f(void) { spi_flash_read(0, 0, 0); }\n"), True),
        ("a string or comment is not code", findings("panel/x.c", quoted), False),
        ("a static stack is refused", findings("panel/x.c", "void s(void) { xTaskCreateStatic(a, b, c, d, e, f, g); }"), True),
    ]
    bad = [name for name, got, refused in cases if bool(got) != refused]
    print("\n".join(f"stackcheck selftest: {name}: wrong verdict" for name in bad) or f"stackcheck selftest: {len(cases)} cases")
    return 1 if bad else 0


if __name__ == "__main__":
    verb = sys.argv[1] if len(sys.argv) == 2 else ""
    if verb in ("-h", "--help"):
        sys.exit(print(__doc__))
    if verb not in ("check", "selftest"):
        sys.exit(__doc__)
    sys.exit({"check": check, "selftest": selftest}[verb]())
