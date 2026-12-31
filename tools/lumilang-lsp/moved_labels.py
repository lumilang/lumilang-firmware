#!/usr/bin/env python3
"""moved_labels - the moved examples' labels, held to the engine's own rule on the engine's own baseline.  (DES-4 of lumilang-engine)

    python3 tools/lumilang-lsp/moved_labels.py check       draw the moved examples (moved_examples.py) and judge them
    python3 tools/lumilang-lsp/moved_labels.py selftest    the three ways the rule must go red, on planted cases

A moved example is judged by its pixels (labelcheck.py, every size, state and theme, 4.5:1) as the engine's own required test
`lumilang/test_example_labels.py` judges every example: the pinned engine's `lumilang/examples/label-baseline.json` lists the
documents that had findings when the check began, with their number and their digest. A document whose digest equals the
baseline's may have the findings recorded there; one finding more, an edited document that still has a finding, and an example
with no entry that has one are red. The rule and the baseline are read from the PINNED ENGINE (`lumilang/`), never copied here:
this file adds no rule of its own and loosens nothing the engine does not accept (the engine's CI runs the same file on its own
tree: lumilang-engine's `tests 1/4` job).
"""
import json
import sys
from pathlib import Path

HERE = Path(__file__).absolute().parent
ROOT = HERE.parent.parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(ROOT / "lumilang"))
import moved_examples  # noqa: E402
import test_example_labels as engine  # noqa: E402  the pinned engine's own check


def judge(moved, counts, digests, baseline):
    """The engine's `problems` for the moved examples alone: [(example, what is wrong)]."""
    return engine.problems({name: counts[name] for name in moved}, digests, {name: listed for name, listed in baseline.items() if name in moved})


def check():
    names = moved_examples.moved()
    if not names:
        print("moved_labels: no example moved since the LSP pin")
        return 0
    paths = {f"{name}/{name}.lumi.json": engine.EXAMPLES / name / f"{name}.lumi.json" for name in names}
    found = engine.drawn(list(paths.values()))
    counts = {key: len(found[path]) for key, path in paths.items()}
    digests = {key: engine.digest(path) for key, path in paths.items()}
    baseline = json.loads(engine.BASELINE.read_text())
    wrong = judge(list(paths), counts, digests, baseline)
    for key, what in wrong:
        print(f"FAIL: lumilang/examples/{key} {what}")
        print("".join(f"    {line}\n" for line in found.get(paths[key], [])), end="")
    known = sum(baseline[key]["findings"] for key in paths if key in baseline)
    print(f"moved_labels: {len(paths)} moved examples, {known} labels known to be hard to read (the engine's baseline), {len(wrong)} wrong")
    return 1 if wrong else 0


def selftest():
    listed = {"t": {"findings": 2, "digest": "1"}}
    cases = (("a moved example at its baseline passes", {"t": 2}, {"t": "1"}, False),
             ("one finding more in a baselined example is red", {"t": 3}, {"t": "1"}, True),
             ("a changed digest that still has findings is red", {"t": 2}, {"t": "2"}, True),
             ("an example with no entry that has a finding is red", {"t": 2, "n": 1}, {"t": "1", "n": "9"}, True),
             ("an example with no entry and no finding passes", {"t": 2, "n": 0}, {"t": "1", "n": "9"}, False))
    for case, counts, digests, red in cases:
        if bool(judge(list(counts), counts, digests, listed)) != red:
            sys.exit(f"FAIL: {case}: {'passed' if red else 'refused'}")
    # Only the moved ones are judged: an unmoved example's finding is the LSP assertion's business, not this step's.
    if judge(["t"], {"t": 2, "n": 5}, {"t": "1", "n": "9"}, listed):
        sys.exit("FAIL: an example that did not move was judged")
    print("moved_labels selftest: ok")
    return 0


if __name__ == "__main__":
    sys.exit(check() if sys.argv[1:] == ["check"] else selftest() if sys.argv[1:] == ["selftest"] else sys.exit(__doc__))
