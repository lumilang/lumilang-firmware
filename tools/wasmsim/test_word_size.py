#!/usr/bin/env python3
"""wasmsim.py check compares a render's host and wasm32 logs less only what word size moves by design.

    python3 tools/wasmsim/test_word_size.py

The page refusal is pages_sonos as both builds logged it on a pull request (#3206): one verdict, two pool
figures, because LUMILANG_BYTES charges the board column on wasm32 and the host column on x86-64 (CAP-1).

@req CI-3
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import wasmsim  # noqa: E402

PAGE_REFUSED = ("E (lumilang) refusing the build: page 'page' shows with the others, {} widgets and about {} B of pool "
                "in all. The screen that was up comes back.")
DOCUMENT_REFUSED = ("E (lumilang) refusing a {}-node document: needs {} B of pool, {} B free ({}% used, largest block "
                    "{} B, {} B reserved). The screen stays; there is room for about {} more widgets.")

# (what has to hold, host log, wasm32 log, whether the check calls them the same)
CASES = [
    ("a page refusal both builds make differs only in its pool figure",
     PAGE_REFUSED.format(238, 117165), PAGE_REFUSED.format(238, 98605), True),
    ("a document refusal both builds make differs only in its pool figures",
     DOCUMENT_REFUSED.format(700, 345822, 63080, 12, 40000, 4096, 9),
     DOCUMENT_REFUSED.format(700, 296254, 64156, 11, 41000, 4096, 12), True),
    ("a refusal on one word size and a build on the other is a difference",
     PAGE_REFUSED.format(238, 117165), "", False),
    ("the widget count is the document's, so it still has to match",
     PAGE_REFUSED.format(238, 117165), PAGE_REFUSED.format(237, 98605), False),
    ("the node count is the document's, so it still has to match",
     DOCUMENT_REFUSED.format(700, 1, 1, 1, 1, 1, 1), DOCUMENT_REFUSED.format(701, 1, 1, 1, 1, 1, 1), False),
    ("a byte figure in a line that is not the pool budget's still has to match",
     "I (lumilang) image cache holds 4096 B", "I (lumilang) image cache holds 4097 B", False),
]


def main():
    failures = [name for name, host, wasm, same in CASES
                if (wasmsim._norm_log(host) == wasmsim._norm_log(wasm)) != same]
    for name in failures:
        print(f"FAIL {name}")
    print(f"test_word_size: {len(CASES) - len(failures)} of {len(CASES)} hold")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
