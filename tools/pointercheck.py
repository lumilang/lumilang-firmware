#!/usr/bin/env python3
"""pointercheck - a path .gitattributes routes through Git LFS is committed as a pointer.

    pointercheck check      every tracked path with filter=lfs is a pointer blob
    pointercheck selftest   scratch repositories, a plain blob and a pointer

A plain blob under an LFS pattern shows modified in every checkout (the clean
filter rewrites it to a pointer that never matches). Fix: `git add --renormalize
<path>`. Needs no git-lfs binary: it reads the index blobs.

Exit 0 clean, 1 findings, 2 could not ask.

@req CI-36
"""
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
POINTER = b"version https://git-lfs.github.com/spec/v1\n"
SELFTEST_ATTRIBUTES = "*.png filter=lfs diff=lfs merge=lfs -text\n"


def _git(root, *args, feed=None):
    result = subprocess.run(["git", *args], cwd=root, input=feed, capture_output=True)
    if result.returncode:
        raise RuntimeError(f"git {args[0]}: {result.stderr.decode().strip()}")
    return result.stdout


def findings(root):
    entries = [line for line in _git(root, "ls-files", "-s", "-z").split(b"\0") if line]
    paths = [entry.split(b"\t", 1)[1] for entry in entries]
    attributes = _git(root, "check-attr", "--stdin", "-z", "filter",
                      feed=b"\0".join(paths) + b"\0").split(b"\0")
    routed = {attributes[index] for index in range(0, len(attributes) - 2, 3) if attributes[index + 2] == b"lfs"}
    out = []
    for entry in entries:
        meta, path = entry.split(b"\t", 1)
        if path not in routed:
            continue
        blob = _git(root, "cat-file", "blob", meta.split()[1].decode())
        if not blob.startswith(POINTER):
            out.append(f"{path.decode()}: LFS pattern but committed as a plain blob "
                       f"- run `git add --renormalize {path.decode()}`")
    return out


def run_check():
    try:
        out = findings(ROOT)
    except RuntimeError as error:
        print(f"pointercheck: {error}", file=sys.stderr)
        return 2
    print("\n".join(out) if out else "ok - every LFS-routed path is a pointer")
    return 1 if out else 0


def run_selftest():
    cases = [("a plain blob under *.png", {"a.png": b"\x89PNG"}, 1),
             ("a pointer under *.png", {"a.png": POINTER + b"oid sha256:0\nsize 1\n"}, 0),
             ("a plain blob outside the pattern", {"a.txt": b"x"}, 0)]
    bad = 0
    for what, files, want in cases:
        with tempfile.TemporaryDirectory(prefix="pointercheck-") as scratch:
            root = Path(scratch)
            _git(root, "init", "-q")
            (root / ".gitattributes").write_text(SELFTEST_ATTRIBUTES)
            for name, data in files.items():
                (root / name).write_bytes(data)
            # Plumbing add: no lfs binary needed, filter=lfs would otherwise rewrite the blob.
            for name in files:
                sha = _git(root, "hash-object", "-w", "--no-filters", name).decode().strip()
                _git(root, "update-index", "--add", "--cacheinfo", f"100644,{sha},{name}")
            got = len(findings(root))
        bad += bool(got) != bool(want)
        print(f"  {'ok    ' if bool(got) == bool(want) else 'FAILED'} {'finding' if want else 'clean'}: {what}")
    print(f"\n{'ok' if not bad else 'FAILED'} -- {len(cases)} cases, {bad} wrong")
    return 1 if bad else 0


if __name__ == "__main__":
    commands = {"check": run_check, "selftest": run_selftest}
    if len(sys.argv) != 2 or sys.argv[1] not in commands:
        print(__doc__)
        sys.exit(0 if sys.argv[1:] in (["-h"], ["--help"]) else 2)
    sys.exit(commands[sys.argv[1]]())
