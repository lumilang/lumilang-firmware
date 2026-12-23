#!/usr/bin/env python3
"""moved_examples - the examples whose document changed since the engine the LSP's contrast assertion was last green on.

    python3 tools/lumilang-lsp/moved_examples.py names           the moved examples, one a line
    python3 tools/lumilang-lsp/moved_examples.py paths           their <name>/<name>.lumi.json paths, for labelcheck.py
    python3 tools/lumilang-lsp/moved_examples.py record ENGINE REF   rewrite the digests from the engine checkout ENGINE at REF

A moved example (new, or its parsed document differs from its digest) is judged by its pixels (labelcheck.py --variants
--floor 4.5 in os-e2e) instead of the LSP's contrast estimate (test_lsp.mjs); every other example keeps that assertion.
The digests come from the engine's history, not from a hand-written list; lumilang/lumilang-engine#145 removes this file.
"""
import hashlib
import json
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).absolute().parent
ROOT = HERE.parent.parent
EXAMPLES = ROOT / "lumilang" / "examples"
DIGESTS = HERE / "examples-at-pin.json"


def digest(text):
    """The parsed document's digest: a reformat or a reordered key does not move an example."""
    return hashlib.sha256(json.dumps(json.loads(text), sort_keys=True, ensure_ascii=False).encode()).hexdigest()


def moved():
    pinned = json.loads(DIGESTS.read_text())["digests"]
    documents = sorted(EXAMPLES.glob("*/*.lumi.json"))
    names = [path.parent.name for path in documents if path.name == f"{path.parent.name}.lumi.json"]
    if not names:
        raise SystemExit(f"moved_examples: no example under {EXAMPLES}")
    return [name for name in names if pinned.get(name) != digest((EXAMPLES / name / f"{name}.lumi.json").read_text())]


def record(engine, ref):
    def git(*args):
        return subprocess.run(["git", "-C", engine, *args], check=True, capture_output=True, text=True).stdout
    commit = git("rev-parse", ref).strip()
    digests = {}
    for path in git("ls-tree", "-r", "--name-only", commit, "lumilang/examples").splitlines():
        parts = Path(path).parts
        if len(parts) == 4 and parts[3] == f"{parts[2]}.lumi.json":
            digests[parts[2]] = digest(git("show", f"{commit}:{path}"))
    DIGESTS.write_text(json.dumps({"engine": commit, "digests": dict(sorted(digests.items()))}, indent=1) + "\n")
    print(f"moved_examples: {len(digests)} digests at engine {commit[:8]}")


def main(arguments):
    if arguments[:1] == ["record"] and len(arguments) == 3:
        return record(arguments[1], arguments[2])
    if arguments == ["names"]:
        print("\n".join(moved()))
    elif arguments == ["paths"]:
        print("\n".join(f"lumilang/examples/{name}/{name}.lumi.json" for name in moved()))
    else:
        raise SystemExit(__doc__)


if __name__ == "__main__":
    main(sys.argv[1:])
