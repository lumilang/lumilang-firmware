#!/usr/bin/env python3
"""stored_documents_check.py hands the specs repository's checker the boards' links, and refuses a checkout that is not one. @req HW-156"""
import json
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import board_documents
import stored_documents_check

FAILED = []


def check(ok, what):
    print(("ok   " if ok else "FAIL ") + what)
    if not ok:
        FAILED.append(what)


def main():
    with tempfile.TemporaryDirectory() as scratch:
        check(stored_documents_check.main(["--specs", scratch]) == 2, "a directory without tools/check_links.py is refused, not passed")
        Path(scratch, "tools").mkdir()
        # The stub records its arguments and the link list it was given, and exits with the code in its first line.
        Path(scratch, "tools", "check_links.py").write_text(
            "import sys, pathlib\nargs = sys.argv[1:]\n"
            "pathlib.Path(args[1], 'seen.json').write_text(pathlib.Path(args[3]).read_text())\nsys.exit(3)\n")
        original = board_documents.stored_links
        board_documents.stored_links = lambda: {"acme-one": [{"path": "boards/acme/acme-one/docs/n.md"}]}
        try:
            code = stored_documents_check.main(["--specs", scratch])
        finally:
            board_documents.stored_links = original
        check(code == 3, "the checker's exit code is the check's")
        seen = json.loads(Path(scratch, "seen.json").read_text()) if Path(scratch, "seen.json").exists() else None
        check(seen == {"acme-one": [{"path": "boards/acme/acme-one/docs/n.md"}]}, "the checker receives the links of boards/documents.yaml")
    return 1 if FAILED else 0


if __name__ == "__main__":
    sys.exit(main())
