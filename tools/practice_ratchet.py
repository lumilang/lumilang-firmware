#!/usr/bin/env python3
"""The best-practice ratchet over this repository: the engine's baseline for its examples, ours for the plugin documents. (FMT-20, the engine's register)

    python3 tools/practice_ratchet.py check [--all | --changed REF]     the gate (CI: validate)

The engine's practicecheck.py judges the plugin documents too when plugin/ sits beside it, but its baseline holds the
engine's own examples alone: its `shrink`, run where no plugin document exists, drops their entries. Theirs are in
tools/practice-plugin-baseline.json; this hands practicecheck both as one file. Lower or raise an entry there by hand, with its issue.
"""
import json
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
EXAMPLES = ROOT / "lumilang" / "examples"
PLUGIN_BASELINE = ROOT / "tools" / "practice-plugin-baseline.json"


def merged(engine, plugins):
    """Both baselines as one; a document in both, or one of ours outside plugin/, is refused."""
    twice = sorted(set(engine["documents"]) & set(plugins["documents"]))
    if twice:
        sys.exit(f"practice_ratchet: in both baselines: {', '.join(twice)}")
    strays = sorted(document for document in plugins["documents"] if not document.startswith("plugin/"))
    if strays:
        sys.exit(f"practice_ratchet: {PLUGIN_BASELINE.name} holds plugin documents only: {', '.join(strays)}")
    return {**engine, "documents": {**engine["documents"], **plugins["documents"]}}


def main():
    if sys.argv[1:2] != ["check"]:
        sys.exit(__doc__)
    baseline = merged(json.loads((EXAMPLES / "practice-baseline.json").read_text()), json.loads(PLUGIN_BASELINE.read_text()))
    with tempfile.NamedTemporaryFile("w", suffix=".json") as both:
        json.dump(baseline, both)
        both.flush()
        return subprocess.run([sys.executable, str(EXAMPLES / "practicecheck.py"), *sys.argv[1:], "--baseline", both.name], check=False).returncode


if __name__ == "__main__":
    sys.exit(main())
