#!/usr/bin/env python3
"""vendorcheck - no third-party source committed without a recorded decision.

    vendorcheck check      the tracked tree against REG-7
    vendorcheck selftest   scratch repositories broken each way, each caught

Fails on a tracked file in a vendor-named directory, a licence file below the
root, or third-party licence grant wording in a source file, unless the path
is under an entry in tools/vendor-allowlist.yml whose `decision` is a
requirements/ or research/ document naming that path. What it cannot see:
requirements/REG-7.md, `## note`. A regex over five grant phrases rather than
`reuse lint` (wants a header on every project file, cannot tell third-party
from ours) or scancode (heavy, and neither knows the allowlist).

Exit 0 clean, 1 findings, 2 could not ask (no git, unreadable allowlist).

@req REG-7
"""
import argparse
import re
import subprocess
import sys
import tempfile
from pathlib import Path

import yaml

ROOT = Path(__file__).resolve().parent.parent
ALLOWLIST = "tools/vendor-allowlist.yml"

VENDOR_DIRS = {"third_party", "third-party", "thirdparty", "3rdparty",
               "3rd_party", "vendor", "vendored", "external"}
LICENSE_FILE = re.compile(r"^(licen[cs]e|copying|notice)([.-].*)?$", re.I)
GRANT = (r"Permission is hereby granted, free of charge"
         r"|Redistribution and use in source and binary forms"
         r"|Licensed under the Apache License"
         r"|GNU (Lesser |Library )?General Public License"
         r"|Mozilla Public License")
SOURCES = ["*.c", "*.h", "*.inc", "*.cc", "*.cpp", "*.hpp", "*.py", "*.js",
           "*.ts", "*.java", "*.kt", "*.cmake", "*.sh", "*.go", "*.rs"]
NOT_SCANNED = [":!requirements/", ":!research/", ":!lessons/",
               ":!tools/vendorcheck.py"]   # prose quotes; this file names GRANT


class Unaskable(Exception):
    pass


def _git(root, *args, ok=(0,)):
    r = subprocess.run(["git", *args], cwd=root, capture_output=True, text=True)
    if r.returncode not in ok:
        raise Unaskable(f"git {args[0]}: {r.stderr.strip()}")
    return [p for p in r.stdout.split("\0") if p]


def under(path, prefix):
    return path == prefix or path.startswith(prefix + "/")


def names(doc_text, path):
    """Whether `doc_text` names `path` itself, not a longer path containing it."""
    return re.search(r"(?<![\w./-])" + re.escape(path) + r"(?![\w-]|\.\w)",
                     doc_text) is not None


def vendored(root):
    """{path: reason} for every tracked file with a committed-copy shape."""
    out = {}
    for f in _git(root, "ls-files", "-z"):
        parts = f.split("/")
        hit = VENDOR_DIRS.intersection(p.lower() for p in parts[:-1])
        if hit:
            out[f] = f"inside a '{sorted(hit)[0]}' directory"
        elif len(parts) > 1 and LICENSE_FILE.match(parts[-1]):
            out[f] = "a licence file below the repository root"
    # git grep exits 1 when nothing matches, which here is the good outcome.
    for f in _git(root, "grep", "-z", "-l", "-I", "-i", "-E", GRANT, "--",
                  *SOURCES, *NOT_SCANNED, ok=(0, 1)):
        out.setdefault(f, "third-party licence grant wording")
    return out


def allowlist(root):
    f = root / ALLOWLIST
    try:
        entries = (yaml.safe_load(f.read_text()) or {}).get("allow") if f.exists() else []
    except (yaml.YAMLError, AttributeError) as e:
        raise Unaskable(f"{ALLOWLIST}: {e}") from None
    entries = entries or []
    if not isinstance(entries, list) or not all(isinstance(e, dict) for e in entries):
        raise Unaskable(f"{ALLOWLIST}: `allow` must be a list of "
                        "{path, decision} mappings")
    return entries


def findings(root):
    files = _git(root, "ls-files", "-z")
    out, allowed = [], []
    for e in allowlist(root):
        path, decision = str(e.get("path", "")).rstrip("/"), str(e.get("decision", ""))
        if not path or not decision:
            out.append(f"{ALLOWLIST}: an entry needs `path` and `decision`: {e!r}")
            continue
        allowed.append(path)
        doc = root / decision
        if not decision.startswith(("requirements/", "research/")) or not doc.is_file():
            out.append(f"{ALLOWLIST}: {path}: decision {decision!r} is not a "
                       "requirements/ or research/ document in the tree")
        elif not names(doc.read_text(errors="replace"), path):
            out.append(f"{ALLOWLIST}: {path}: {decision} does not name this path")
        if not any(under(f, path) for f in files):
            out.append(f"{ALLOWLIST}: {path}: no tracked file is there any more "
                       "- remove the entry")
    out += [f"{f}: {why}" for f, why in sorted(vendored(root).items())
            if not any(under(f, a) for a in allowed)]
    return out


def cmd_check(_a):
    try:
        out = findings(ROOT)
    except Unaskable as e:
        print(f"vendorcheck: {e}", file=sys.stderr)
        return 2
    for line in out:
        print(line)
    if out:
        print(f"\n{len(out)} finding(s). Third-party source is fetched at a pin "
              f"(tools/fetchdep.py, REG-7); a copy that has to be committed needs "
              f"an entry in {ALLOWLIST} naming its decision record.")
        return 1
    print("ok - no committed third-party source outside the allowlist")
    return 0


MIT = "/* Permission is hereby granted, free of charge, to any person */\n"
WHY = "v/third_party/lib cannot be fetched at a pin because ...\n"
ALLOW = "allow:\n  - path: v/third_party/lib\n    decision: {}\n"
CASES = [  # (what, files, expected: "clean" | "finding" | "unaskable")
    ("a clean tree, with the project's own top-level LICENSE",
     {"src/a.c": "int a;\n", "LICENSE": "ours\n"}, "clean"),
    ("a third_party directory", {"x/third_party/lib/lib.c": "int b;\n"}, "finding"),
    ("a licence file below the root", {"lib/COPYING": "theirs\n"}, "finding"),
    ("a single header carrying a grant", {"main/jsmn.h": MIT}, "finding"),
    ("a patch hunk quoting a grant", {"c/patches/0001-x.patch": "+" + MIT}, "clean"),
    ("an allowlisted copy whose decision names it",
     {"v/third_party/lib/l.c": MIT, "research/why.md": WHY,
      ALLOWLIST: ALLOW.format("research/why.md")}, "clean"),
    ("an allowlist decision that is not in the tree",
     {"v/third_party/lib/l.c": "", ALLOWLIST: ALLOW.format("research/gone.md")}, "finding"),
    ("an allowlist decision naming only a longer path",
     {"v/third_party/lib/l.c": "", "research/why.md": "v/third_party/libfoo is ...\n",
      ALLOWLIST: ALLOW.format("research/why.md")}, "finding"),
    ("an allowlist entry with no copy left", {"research/why.md": WHY,
      ALLOWLIST: ALLOW.format("research/why.md")}, "finding"),
    ("an allowlist entry that is a bare string",
     {ALLOWLIST: 'allow:\n  - "v/third_party/lib"\n'}, "unaskable"),
]


def judge_cases(cases, judge, prefix, refusal=Unaskable, refused="unaskable"):
    """Each (what, {path: text or None}, want) case judged in a scratch repository staging its files: "finding"
    when `judge(root)` returns any, "clean" when none, `refused` when it raises `refusal`. 0 when all are as wanted."""
    wrong = 0
    for what, files, want in cases:
        with tempfile.TemporaryDirectory(prefix=prefix) as scratch:
            root = Path(scratch)
            subprocess.run(["git", "init", "-q"], cwd=root, check=True)
            for relative, text in files.items():
                if text is not None:
                    (root / relative).parent.mkdir(parents=True, exist_ok=True)
                    (root / relative).write_text(text)
            subprocess.run(["git", "add", "-A"], cwd=root, check=True)
            try:
                got = "finding" if judge(root) else "clean"
            except refusal:
                got = refused
        wrong += got != want
        print(f"  {'ok    ' if got == want else 'FAILED'} {want}: {what}")
    print(f"\n{'ok' if not wrong else 'FAILED'} -- {len(cases)} cases, {wrong} wrong")
    return 1 if wrong else 0


def cmd_selftest(_a):
    return judge_cases(CASES, findings, "vendorcheck-")


def main():
    ap = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("check", help="the tree against REG-7").set_defaults(fn=cmd_check)
    sub.add_parser("selftest", help="show each case caught").set_defaults(fn=cmd_selftest)
    a = ap.parse_args()
    return a.fn(a)


if __name__ == "__main__":
    sys.exit(main())
