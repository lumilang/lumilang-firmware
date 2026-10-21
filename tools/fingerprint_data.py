#!/usr/bin/env python3
# @req HW-146 @req CI-42
"""lumilang-tools' board-fingerprint corpus.json, library.json, model/corpus-pins.json and vectors/*.json, generated from this tree's boards when something reads them.

    tools/fingerprint_data.py generate   write them now (lumilang-tools/scripts/generate-board-data.sh on this tree)
    tools/fingerprint_data.py ensure     write them when missing or older than the boards and generators they come from; what a reader calls first
    tools/fingerprint_data.py --help

The files are git-ignored in lumilang-tools; the generator needs PyYAML and writes only into the package.
"""
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import derived_cache  # noqa: E402

PACKAGE = ROOT / "lumilang-tools" / "packages" / "board-fingerprint"
GENERATED = ("corpus.json", "library.json", "firmware-drives.json", "model/corpus-pins.json", "vectors/rank.json")
SOURCES = [*sorted((ROOT / "boards").glob("*.yml")), ROOT / "boards" / "reference" / "boards", ROOT / "tools" / "boardview.py", PACKAGE / "corpus-maps.json", PACKAGE / "library", PACKAGE / "python", PACKAGE / "vectors" / "inputs"]


def generate():
    script = ROOT / "lumilang-tools" / "scripts" / "generate-board-data.sh"
    if not script.is_file():
        raise SystemExit("fingerprint_data: lumilang-tools is not checked out at a commit with scripts/generate-board-data.sh: git submodule update --init lumilang-tools")
    subprocess.run(["bash", str(script), str(ROOT)], check=True, stdout=subprocess.DEVNULL)


def ensure():
    """Generate once per state of the sources; a missing output always regenerates."""
    sources = [path for path in SOURCES if path.exists()]
    if any(not (PACKAGE / name).is_file() for name in GENERATED):
        generate()
        derived_cache.cached("fingerprint_data", sources, lambda: True)   # record the state these outputs are for
        return
    derived_cache.cached("fingerprint_data", sources, lambda: (generate(), True)[1])


if __name__ == "__main__":
    command = sys.argv[1] if len(sys.argv) == 2 else ""
    if command not in ("generate", "ensure"):
        print(__doc__)
        sys.exit(0 if "--help" in sys.argv else 2)
    {"generate": generate, "ensure": ensure}[command]()
