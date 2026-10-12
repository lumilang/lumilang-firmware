#!/usr/bin/env python3
"""Build and run test_lumilang_action.c: what a built widget carries, LVGL faked.

    python3 panel/test/test_lumilang_action.py            build and run
    python3 panel/test/test_lumilang_action.py --keep     ...and keep the binary
    python3 panel/test/test_lumilang_action.py --where    the cc and the sources
    python3 panel/test/test_lumilang_action.py --help     this text

Exits non-zero if the build fails or any check does. `test_lumilang_action.c`'s
own header says what the suite is for and where every assertion in it came
from; `lvmock/lv_mock.h` says what the fake LVGL will and will not answer.

@req UI-5
@req FMT-1

The third of three plain-`cc` suites against panel/test/lvmock/, and the same
shape as the two beside it on purpose - one `cc`, one process, no pytest, no
fixtures, well under a second. test_lumilang_algo.py asks what lumilang.c decides,
test_lumilang_dev3.py whether a state change patches instead of rebuilding, and
this one what the widgets a render produced actually CARRY: the verbs, the
`note` and the names a document's ids become.

Those readers - lumilang_node_verbs(), lumilang_node_hold_verb(), lumilang_node_note()
- had no caller in any test in this tree before this file. Their only
consumers are a tree dump and the checkers a tier above it, so a renderer that
hung the wrong string on the wrong widget presented as uicheck.py being wrong
about a screen.

harness.py is imported for the compiler and nothing else, as next door: lumilang.c
has read its document through lumilang/engine/luminode.c since FMT-2, so there is no
cJSON to resolve and this builds anywhere `cc` does.
"""

import sys

from lumilang_cc import run

if __name__ == "__main__":
    sys.exit(run("test_lumilang_action", __doc__))
