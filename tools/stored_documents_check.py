#!/usr/bin/env python3
"""stored_documents_check.py - the board links of boards/documents.yaml held against a checkout of the specs repository. @req HW-156

    python3 tools/stored_documents_check.py --specs specs        the checkout from tools/specs_fetch.sh (LFS pointers are enough)

Fails on a stored file no board links, a link to a missing file or a wrong sha256, a file outside the repository's
structure, a big file not in LFS, and a manifest entry without a source URL or date. The link list is made here on
every run, never committed; the rules are the checkout's own `tools/check_links.py`. Not part of CI, which never
fetches the private repository.
"""
import argparse
import json
import subprocess
import sys
import tempfile
from pathlib import Path

import board_documents


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.strip().split("\n\n")[0],
                                     formatter_class=argparse.RawDescriptionHelpFormatter, epilog=__doc__)
    parser.add_argument("--specs", required=True, help="a checkout of display-fleet-display-specs")
    arguments = parser.parse_args(argv)
    checker = Path(arguments.specs, "tools", "check_links.py")
    if not checker.is_file():
        print(f"stored_documents_check: no specs checkout at {arguments.specs} (tools/specs_fetch.sh <board_id> makes one)", file=sys.stderr)
        return 2
    problems = board_documents.problems()
    for problem in problems:
        print(problem)
    if problems:
        return 1
    with tempfile.TemporaryDirectory() as scratch:
        links = Path(scratch, "links.json")
        links.write_text(json.dumps(board_documents.stored_links()))
        return subprocess.run([sys.executable, str(checker), "--root", arguments.specs, "--links", str(links)]).returncode


if __name__ == "__main__":
    sys.exit(main())
