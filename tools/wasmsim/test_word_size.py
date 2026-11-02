#!/usr/bin/env python3
"""wasmsim.py check compares a render's host and wasm32 logs less only what word size moves by design.

    python3 tools/wasmsim/test_word_size.py

The page refusal is pages_sonos as both builds logged it on a pull request (#3206): one verdict, two pool
figures, because LUMILANG_BYTES charges the board column on wasm32 and the host column on x86-64 (CAP-1).
A verdict that differs by word size is held only where WORD_SIZE_VERDICTS records it, and on the side it names (#3235).

@req CI-3
"""
import subprocess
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


def ran(code, stderr=""):
    return subprocess.CompletedProcess([], code, "", stderr)


HOST_REFUSES = ran(3, PAGE_REFUSED.replace("'page'", "'h_t1'").format(204, 120000) + "\nlumilang_load: ESP_ERR_NO_MEM\n")
WASM_REFUSES = ran(3, PAGE_REFUSED.replace("'page'", "'h_t1'").format(204, 98000) + "\nlumilang_load: ESP_ERR_NO_MEM\n")
# (what has to hold, host render, wasm32 render, the build recorded as refusing page h_t1, whether the recorded verdict holds)
VERDICTS = [
    ("the host refusing the recorded page and wasm32 building is the recorded verdict", HOST_REFUSES, ran(0), "host", True),
    ("wasm32 refusing the recorded page and the host building is the recorded verdict", ran(0), WASM_REFUSES, "wasm32", True),
    ("both builds building is an entry to remove", ran(0), ran(0), "host", False),
    ("both builds building is an entry to remove, whichever refuses", ran(0), ran(0), "wasm32", False),
    ("both builds refusing is an entry to remove", HOST_REFUSES, HOST_REFUSES, "host", False),
    ("the host refusing another page is a difference",
     ran(3, PAGE_REFUSED.replace("'page'", "'h_t2'").format(204, 120000)), ran(0), "host", False),
    ("wasm32 failing otherwise is a difference", HOST_REFUSES, ran(1, "trap"), "host", False),
    ("wasm32 refusing another page is a difference",
     ran(0), ran(3, PAGE_REFUSED.replace("'page'", "'h_t2'").format(204, 98000)), "wasm32", False),
    ("the host failing otherwise is a difference", ran(1, "trap"), WASM_REFUSES, "wasm32", False),
    ("the side that refuses is the one recorded", ran(0), WASM_REFUSES, "host", False),
    ("the other side's refusal is not the recorded one", HOST_REFUSES, ran(0), "wasm32", False),
]


def main():
    failures = [name for name, host, wasm, same in CASES
                if (wasmsim._norm_log(host) == wasmsim._norm_log(wasm)) != same]
    failures += [name for name, host, wasm, refusing_build, holds in VERDICTS
                 if (wasmsim._word_size_verdict(host, wasm, refusing_build, "h_t1") is None) != holds]
    for name in failures:
        print(f"FAIL {name}")
    print(f"test_word_size: {len(CASES) + len(VERDICTS) - len(failures)} of {len(CASES) + len(VERDICTS)} hold")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
