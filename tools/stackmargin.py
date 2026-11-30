#!/usr/bin/env python3
"""stackmargin - every watched task stack keeps DEV-21's 25 % margin on the path that was run. @req DEV-54 @req DEV-21

    stackmargin.py check LOG... --need plug,setup   fail when a task used more than 75 % of its stack, or a needed one is absent
    stackmargin.py selftest                          fixtures: a pass, an overflowing margin and a missing task each behave

LOG is anything holding up/input lines: a QEMU console log, a board-log mirror .jsonl, a session log. Every `"stk":{...}`
object in it counts; a task's figure is its largest `used` over the whole log, so run the heaviest path first.
"""
import argparse
import json
import re
import sys

MARGIN = 0.75
STACK_FIELD = re.compile(r'\\?"stk\\?":(\{[^{}]*\})')


def worst(texts):
    """{label: (used, size)}: the largest used seen per label, over every stk object in the texts."""
    best = {}
    for text in texts:
        for found in STACK_FIELD.finditer(text):
            for label, (used, size) in json.loads(found.group(1).replace('\\"', '"')).items():
                if label not in best or used > best[label][0]:
                    best[label] = (used, size)
    return best


def verdict(best, need):
    """Lines to print and whether it passed."""
    lines, ok = [], True
    for label in need:
        if label not in best:
            lines.append(f"FAIL {label}: never reported, so nothing was measured")
            ok = False
    for label, (used, size) in sorted(best.items()):
        share = used / size if size else 1.0
        bad = share > MARGIN
        ok = ok and not bad
        lines.append(f"{'FAIL' if bad else 'ok  '} {label}: {used} of {size} B ({100 * share:.1f} %, limit {100 * MARGIN:.0f} %)")
    if not best:
        lines.append("FAIL no stk field in the input")
        ok = False
    return lines, ok


def selftest():
    good = '{"stk_ui":1,"stk":{"plug":[5408,8192],"setup":[1488,6144]}}'
    over = 'I (1) ctrl: input: {"stk":{"plug":[6200,8192]}}'
    cases = [([good], ["plug"], True), ([good, over], ["plug"], False), ([good], ["link"], False), (["nothing"], [], False),
             (['{"payload":"{\\"stk\\":{\\"wasm\\":[2416,12288]}}"}'], ["wasm"], True)]
    for texts, need, want in cases:
        got = verdict(worst(texts), need)[1]
        if got != want:
            print(f"selftest FAIL: {texts} need {need}: {got}, want {want}")
            return 1
    print(f"selftest ok - {len(cases)} cases")
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0], formatter_class=argparse.RawDescriptionHelpFormatter, epilog=__doc__)
    sub = parser.add_subparsers(dest="cmd", required=True)
    check = sub.add_parser("check", help="fail above 75 %% of a stack, or when a needed task is absent")
    check.add_argument("logs", nargs="+")
    check.add_argument("--need", default="", help="comma-separated labels that must appear")
    sub.add_parser("selftest", help="prove the check can fail")
    args = parser.parse_args()
    if args.cmd == "selftest":
        return selftest()
    texts = [open(path, errors="replace").read() for path in args.logs]
    lines, ok = verdict(worst(texts), [x for x in args.need.split(",") if x])
    print("\n".join(lines))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
