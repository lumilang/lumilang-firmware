#!/usr/bin/env python3
"""micropythoncheck - MicroPython is built as upstream releases it (PLG-135).

    python3 tools/micropythoncheck.py check      the tracked tree, and the pin's tag asked of upstream
    python3 tools/micropythoncheck.py selftest   scratch repositories broken each way, each caught

Fails on a `micropython.json` pin that lists a patch, names another url than upstream's, a `source` that is not
upstream's release page for a vX.Y.Z tag, or a commit that is not the one that tag points at (`git ls-remote`);
on a tracked file under a MicroPython tree (py/, extmod/, genhdr/, ports/embed/) or carrying MicroPython's file
header; on an `mpconfigport.h` that defines or undefines a name outside MICROPY_*/MP_* and ALLOWED. LumiLang's own
ports/ directories are not MicroPython's. What it cannot see: requirements/PLG-135.md, `## note`.

Exit 0 clean, 1 findings, 2 could not ask (no git, no pin or port config in the tree, upstream unreachable).

@req PLG-135
"""
import argparse
import json
import os
import re
import subprocess
import sys
from pathlib import PurePosixPath

from vendorcheck import ROOT, Unaskable, _git, judge_cases

PIN = "micropython.json"
CONFIG = "mpconfigport.h"
REPOSITORY = "https://github.com/micropython/micropython"
UPSTREAM = re.compile(re.escape(REPOSITORY) + r"(\.git)?")
RELEASE = re.compile(re.escape(REPOSITORY) + r"/releases/tag/(v\d+\.\d+\.\d+)")
TREES = ("py", "extmod", "genhdr", "ports/embed")
HEADER = "This file is part of the MicroPython project"
# Prose quotes the header, and so does this file.
NOT_SCANNED = [":!requirements/", ":!research/", ":!lessons/", ":!tools/micropythoncheck.py"]
OPTION_NAME = re.compile(r"(MICROPY|MP)_\w+")
DIRECTIVE = re.compile(r"\s*#\s*(define|undef)\s+(\w+)")
# A name outside MICROPY_*/MP_* the port defines, with why it changes nothing MicroPython or libc reads.
ALLOWED = {
    "CAP_PYTHON_SESSION": "our own flag for an image that runs the app session's worker; MicroPython never reads it",
    "mp_builtin___import__": "py/builtin.h's own hook: it names its default only when a port named none",
}


def upstream_tag_commit(url, tag):
    """The commit `tag` points at upstream, None when upstream has no such tag."""
    try:
        answer = subprocess.run(["git", "ls-remote", url, f"refs/tags/{tag}", f"refs/tags/{tag}^{{}}"],
                                capture_output=True, text=True, timeout=60,
                                env={**os.environ, "GIT_TERMINAL_PROMPT": "0"})
    except subprocess.TimeoutExpired:
        raise Unaskable(f"git ls-remote {url}: no answer in 60 s") from None
    if answer.returncode:
        raise Unaskable(f"git ls-remote {url}: {answer.stderr.strip()}")
    commits = {reference: commit for commit, reference in (line.split("\t") for line in answer.stdout.splitlines())}
    return commits.get(f"refs/tags/{tag}^{{}}") or commits.get(f"refs/tags/{tag}")


def pin_findings(path, text, resolve):
    try:
        pin = json.loads(text)
        url, source, commit, patches = pin.get("url"), pin.get("source"), pin.get("commit"), pin.get("patches", [])
    except (ValueError, AttributeError):
        return [f"{path}: not a JSON object"]
    out = []
    if patches:
        out.append(f"{path}: lists patches {patches}; MicroPython's sources are never patched")
    if not UPSTREAM.fullmatch(str(url)):
        out.append(f"{path}: url {url!r} is not upstream's, {REPOSITORY}")
    release = RELEASE.fullmatch(str(source))
    if not release:
        out.append(f"{path}: source {source!r} is not upstream's release page for a vX.Y.Z tag")
    if out:
        return out
    tag = release.group(1)
    tagged = resolve(url, tag)
    if tagged is None:
        return [f"{path}: upstream has no tag {tag}"]
    if tagged != commit:
        return [f"{path}: commit {commit} is not {tag}'s, {tagged}"]
    return []


def config_findings(path, text):
    out, continued = [], False
    for number, line in enumerate(text.splitlines(), 1):
        directive = None if continued else DIRECTIVE.match(line)
        continued = line.endswith("\\")
        if directive and not OPTION_NAME.fullmatch(directive.group(2)) and directive.group(2) not in ALLOWED:
            out.append(f"{path}:{number}: #{directive.group(1)} {directive.group(2)}: a port configures MicroPython "
                       "only through MICROPY_*/MP_* options, never by redefining its or libc's macros")
    return out


def copy_findings(root, files):
    out = [f"{path}: inside MicroPython's {tree}/ tree" for path in files
           for tree in TREES if f"/{tree}/" in f"/{PurePosixPath(path).parent}/"]
    # git grep exits 1 when nothing matches, which here is the good outcome.
    return out + [f"{path}: carries MicroPython's file header" for path in
                  _git(root, "grep", "-z", "-l", "-I", "-F", HEADER, "--", ".", *NOT_SCANNED, ok=(0, 1))]


def findings(root, resolve=upstream_tag_commit):
    files = _git(root, "ls-files", "-z")
    pins = [path for path in files if PurePosixPath(path).name == PIN]
    configs = [path for path in files if PurePosixPath(path).name == CONFIG]
    if not pins or not configs:
        raise Unaskable(f"no tracked {PIN if not pins else CONFIG}: this check cannot mean anything")
    out = [finding for path in pins for finding in pin_findings(path, (root / path).read_text(), resolve)]
    out += [finding for path in configs for finding in config_findings(path, (root / path).read_text())]
    return out + copy_findings(root, files)


def run_check(_arguments):
    try:
        out = findings(ROOT)
    except (Unaskable, OSError) as error:
        print(f"micropythoncheck: {error}", file=sys.stderr)
        return 2
    for line in out:
        print(line)
    if out:
        print(f"\n{len(out)} finding(s). MicroPython is fetched at an upstream release, unpatched, and configured only "
              "through its own options (plugin/CLAUDE.md, PLG-135); an upgrade changes the pin's commit and source.")
        return 1
    print("ok - MicroPython is fetched at an upstream release tag, unpatched, configured only by its own options")
    return 0


COMMIT = "78ff170de9e32c79db6e64d3e33d2bd60002bdcd"
GOOD_PIN = {"url": f"{REPOSITORY}.git", "commit": COMMIT, "patches": [], "source": f"{REPOSITORY}/releases/tag/v1.27.0"}
GOOD_CONFIG = ("#include <port/mpconfigport_common.h>\n#define MICROPY_ENABLE_GC (1)\n"
               "#define MICROPY_VM_HOOK_POLL if (1) { \\\n#define nothing \\\n}\n"
               "#define MP_PLAT_PRINT_STRN(s, n) p(s, n)\n#define CAP_PYTHON_SESSION 1\n")
CLEAN = {"cap/micropython.json": json.dumps(GOOD_PIN), "cap/port/mpconfigport.h": GOOD_CONFIG,
         "lumilang/ports/host/lumilang_port.c": "int x;\n"}


def pin(**change):
    return {"cap/micropython.json": json.dumps({**GOOD_PIN, **change})}


def config(text):
    return {"cap/port/mpconfigport.h": GOOD_CONFIG + text}


CASES = [  # (what, files over CLEAN (None removes one), expected: "clean" | "finding" | "unaskable")
    ("a clean tree: LumiLang's own ports/, a continued MICROPY_ define, an allowed name", {}, "clean"),
    ("a pin with a patch", pin(patches=["0001-fix.patch"]), "finding"),
    ("a pin at a fork", pin(url="https://github.com/someone/micropython.git"), "finding"),
    ("a pin at a commit page, not a release", pin(source=f"{REPOSITORY}/commit/{COMMIT}"), "finding"),
    ("a pin whose commit is not its tag's", pin(commit="0" * 40), "finding"),
    ("a pin at a tag upstream does not have", pin(source=f"{REPOSITORY}/releases/tag/v9.9.9"), "finding"),
    ("an upstream that cannot be asked", pin(source=f"{REPOSITORY}/releases/tag/v0.0.1"), "unaskable"),
    ("MicroPython's core tree", {"cap/micropython/py/obj.h": "int x;\n"}, "finding"),
    ("the embed package's generated headers", {"cap/genhdr/qstrdefs.generated.h": "int x;\n"}, "finding"),
    ("the embed port", {"cap/ports/embed/embed.mk": "x\n"}, "finding"),
    ("a file carrying MicroPython's header", {"cap/objstr.c": f"/*\n * {HEADER}, http://micropython.org/\n */\n"},
     "finding"),
    ("a port config redefining libc's assert", config("#undef assert\n#define assert(e) ((void) 0)\n"), "finding"),
    ("a port config defining NDEBUG", config("# define NDEBUG 1\n"), "finding"),
    ("a tree with no pin", {"cap/micropython.json": None}, "unaskable"),
    ("a tree with no port config", {"cap/port/mpconfigport.h": None}, "unaskable"),
]


def fake_upstream(_url, tag):
    if tag == "v1.27.0":
        return COMMIT
    if tag == "v9.9.9":
        return None
    raise Unaskable(f"no canned answer for {tag}")


def run_selftest(_arguments):
    cases = [(what, {**CLEAN, **change}, want) for what, change, want in CASES]
    return judge_cases(cases, lambda root: findings(root, fake_upstream), "micropythoncheck-")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("check", help="the tree against PLG-135").set_defaults(run=run_check)
    commands.add_parser("selftest", help="show each case caught").set_defaults(run=run_selftest)
    arguments = parser.parse_args()
    return arguments.run(arguments)


if __name__ == "__main__":
    sys.exit(main())
