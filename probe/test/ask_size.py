#!/usr/bin/env python3
"""The longest ask line each draw question makes, against console.c's 704-byte buffer (HW-111): a longer one falls back to values only.

Reads the option lists and questions out of probe/main/lamp.c; the escape option every list under PL_ASK_MAX_OPTIONS gains is counted.
"""
import argparse
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BUFFER = 704
TAIL_ROOM = 32          # console.c stops adding options 32 bytes short of the end
HEADER = '{"t":"ask","id":"%s","seq":999,"run":99,"stage":99,"q":"%s","ui":"buttons","opts":['
ESCAPE = ("none_of_these", "None of these - let me describe it")


def options(source, name):
    body = re.search(r"static const probe_option_t %s\[\] = \{(.*?)\n\};" % name, source, re.S).group(1)
    return re.findall(r'\{"([^"]*)", "([^"]*)"\}', body)


def questions(source):
    found = dict(re.findall(r'\{"[a-z]+", "(draw\.[a-z]+)", "([^"]*)", (\w+), \d+, \w+\}', source) and
                 [(row[0], (row[1], row[2])) for row in re.findall(r'\{"[a-z]+", "(draw\.[a-z]+)", "([^"]*)", (\w+), \d+, \w+\}', source)])
    for identifier, question, array in re.findall(r'probe_ask\("(draw\.[a-z.]+)", "([^"]*)", PROBE_UI_BUTTONS, (\w+), \d+', source):
        found[identifier] = (question, array)
    return found


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", default=str(ROOT / "probe/main/lamp.c"))
    arguments = parser.parse_args()
    source = Path(arguments.source).read_text()
    cap = int(re.search(r"PL_ASK_MAX_OPTIONS\s+(\d+)", (ROOT / "probe/main/logic.h").read_text()).group(1))
    worst, failed = 0, False
    for identifier, (question, array) in sorted(questions(source).items()):
        listed = options(source, array)
        if len(listed) < cap:
            listed = listed + [ESCAPE]
        line = HEADER % (identifier, question) + ",".join(json.dumps({"v": v, "l": l}, separators=(",", ":")) for v, l in listed)
        worst = max(worst, len(line))
        if len(line) >= BUFFER - TAIL_ROOM:
            failed = True
            print("%s: %d bytes, over the %d bytes an ask line holds before its tail" % (identifier, len(line), BUFFER - TAIL_ROOM))
    print("ask_size: longest draw question %d bytes of %d%s" % (worst, BUFFER - TAIL_ROOM, " - FAIL" if failed else ""))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
