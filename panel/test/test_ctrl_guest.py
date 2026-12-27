#!/usr/bin/env python3
"""Build and run test_ctrl_guest.c: an AI agent's lines reach its own screen, and none while anything of the panel lies over it.

    python3 panel/test/test_ctrl_guest.py            build and run
    python3 panel/test/test_ctrl_guest.py --where    the cc and sources it found
    python3 panel/test/test_ctrl_guest.py --help     this text

The engine's layers are the real ones and the names are main.c's own list, so a layer added there is tried here too. The linker
flags are read from mcp-link's CMakeLists.txt: a call an image would not lead through ctrl_guest.c is not led here either.

@req SEC-29
"""

import re
import sys

from lumilang_cc import MAIN, ROOT, run

LISTED = re.compile(r"s_layer_names\[\]\s*=\s*\{(.*?)\}", re.S)


def main():
    names = re.findall(r'"(\w+)"', LISTED.search((MAIN / "main.c").read_text())[1])
    wraps = re.findall(r"-Wl,--wrap=\w+", (ROOT / "plugin" / "plugins" / "mcp-link" / "CMakeLists.txt").read_text())
    guest = ["-DPANEL_HAND_PRESS=1", f"-I{ROOT / 'plugin' / 'caps' / 'cap_control' / 'include'}"]
    return run("test_ctrl_guest", __doc__, cflags=[*guest, *wraps, "-Wl,--wrap=esp_log_level_set"], records=True, arguments=names,
               extra=[(MAIN / "ctrl_guest.c", []), (MAIN / "ctrl_stroke.c", [])])


if __name__ == "__main__":
    sys.exit(main())
