#!/usr/bin/env python3
"""packdocument - one LumiLang document as the bundle a panel reads (FMT-34): minified, deflated in a 4 KB window, one entry.

    python3 tools/lumilangpack/packdocument.py <document.lumi.json> <bundle>

Exit 0 wrote it, 2 could not (a file that is not JSON is named).
"""
import json
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from lumibundle import Entry, pack  # noqa: E402
from lumilangpack import minified  # noqa: E402


CALLS = re.compile(r"^\s*plug_documents\(([^)$]*)\)", re.M)


def named(cmake: str) -> list[str]:
    """The documents a component's CMakeLists.txt packs with plug_documents(), whichever chip each is for."""
    return re.findall(r'"([^"]+)"', " ".join(CALLS.findall(cmake)))


def packed(document: Path) -> bytes:
    return pack([Entry("view", "document", minified(json.loads(document.read_text(encoding="utf-8"))), "deflate4k")])


def main(argv: list[str]) -> int:
    if len(argv) != 3:
        print(__doc__, file=sys.stderr)
        return 2
    try:
        Path(argv[2]).write_bytes(packed(Path(argv[1])))
    except (OSError, ValueError) as error:
        print(f"packdocument: {argv[1]}: {error}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
