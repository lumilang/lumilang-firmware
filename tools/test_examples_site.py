#!/usr/bin/env python3
"""examples_site.py: the files a panel's Examples app reads are named by their bytes, complete, and never half-published.

@req WEB-95
"""
import json
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import examples_site  # noqa: E402

FAILS = []


def check(ok, what):
    print(("  ok    " if ok else "  FAIL  ") + what)
    if not ok:
        FAILS.append(what)


def why(function, *arguments):
    try:
        function(*arguments)
    except examples_site.Refused as refusal:
        return str(refusal)
    return ""


def example(root, name, document, renders, state=None, notes=None):
    folder = root / name
    folder.mkdir(parents=True)
    (folder / f"{name}.lumi.json").write_text(json.dumps(document))
    (folder / "renders.conf").write_text(renders)
    if state is not None:
        (folder / f"{name}.state.json").write_text(json.dumps(state))
    if notes:
        (folder / "NOTES.md").write_text(notes)
    return folder


def tree(scratch):
    root = Path(scratch) / "examples"
    example(root, "thermostat", {"lumilang": 1, "id": "thermostat", "root": {"type": "box"}},
            "# size 320x240\n320x240 colour 1000\n240x240r colour 1000 -r240\n240x240r colour 1000 -light - - lumen-light\n",
            {"target": 21.5}, "# Thermostat\n\nA ring.\n")
    example(root, "clock", {"lumilang": 1, "id": "clock", "root": {"type": "box"}}, "320x240 mono 1000\n480x320 grey 1000\n")
    return root


def built(scratch, root=None, commit="abc"):
    out = Path(scratch) / "out"
    examples_site.build(out, root or tree(scratch), commit, Path(scratch) / "lib")
    return out


def listed(out):
    index = json.loads((out / "index.json").read_text())
    return index, {key: json.loads((out / f"{entry['file']}.json").read_text()) for key, entry in index["classes"].items()}


def test_build(scratch):
    index, classes = listed(built(scratch))
    check(sorted(index["classes"]) == ["240x240r-colour", "320x240-colour", "320x240-mono", "480x320-grey"],
          "a class is size, a round flag and the display kind, from renders.conf")
    check(index["v"] == 1 and index["commit"] == "abc", "the index names its layout version and commit")
    item = classes["320x240-colour"]["items"][0]
    check(item["id"] == "thermostat" and item["title"] == "Thermostat" and item["state_bytes"] > 0,
          "an item carries its id, the NOTES heading as title and its state")
    check(len(classes["240x240r-colour"]["items"]) == 1, "a line that differs only in its theme lists the example once")
    check(classes["320x240-mono"]["items"][0]["state"] == "" and classes["320x240-mono"]["items"][0]["state_bytes"] == 0,
          "an example with no state names none")


def test_names_hold_bytes(scratch):
    out = built(scratch)
    index, classes = listed(out)
    named = [entry["file"] for entry in index["classes"].values()]
    named += [item["doc"] for items in classes.values() for item in items["items"]]
    check(all(examples_site.name_of((out / f"{name}.json").read_bytes()) == name for name in named),
          "every file is named by the first 16 hex digits of its sha256")
    check(all(len((out / f"{item['doc']}.json").read_bytes()) == item["bytes"] for items in classes.values()
              for item in items["items"]), "each item's byte count is its document's")
    again = built(Path(scratch) / "again")
    check((again / "index.json").read_bytes() == (out / "index.json").read_bytes(), "a second build is byte for byte the first")


def test_left_out(scratch):
    root = tree(scratch)
    example(root, "linked", {"lumilang": 1, "id": "linked", "root": {"type": "image", "src": "https://x.example/a.png"}},
            "320x240 colour 1000\n")
    example(root, "huge", {"lumilang": 1, "id": "huge", "root": {"type": "label", "text": "x" * 300000}}, "320x240 colour 1000\n")
    out = built(scratch, root)
    skipped = json.loads((out / "skipped.json").read_text())
    check({entry["id"] for entry in skipped} == {"linked", "huge"} and all(entry["why"] for entry in skipped),
          "a document over the file limit or linking over http is left out and listed with the reason")
    _, classes = listed(out)
    check(all(item["id"] not in ("linked", "huge") for item in classes["320x240-colour"]["items"]), "and never offered")


def test_refusals(scratch):
    root = tree(scratch)
    (root / "clock" / "renders.conf").write_text("320x240 sepia 1000\n")
    check("sepia" in why(examples_site.build, Path(scratch) / "o1", root, "c", Path(scratch)), "an unknown display kind is refused by name")
    root = tree(Path(scratch) / "two")
    for number in range(examples_site.CLASS_ITEMS_LIMIT + 1):
        example(root, f"many{number:03d}", {"lumilang": 1, "id": f"m{number}", "root": {"type": "box"}}, "999x999 colour 1000\n")
    check("999x999-colour" in why(examples_site.build, Path(scratch) / "o2", root, "c", Path(scratch)),
          "a class over the examples limit is refused and named")


def test_publish(scratch):
    first = built(Path(scratch) / "a")
    site = Path(scratch) / "site" / "examples"
    examples_site.publish(first, site)
    check(set(path.name for path in site.glob("*.json")) == set(path.name for path in first.glob("*.json")),
          "publish puts every built file and the index in place")
    root = tree(Path(scratch) / "b")
    (root / "thermostat" / "thermostat.state.json").write_text('{"target":18}')
    second = built(Path(scratch) / "b", root, "def")
    old_state = json.loads((first / "index.json").read_text())
    examples_site.publish(second, site)
    kept = {path.stem for path in site.glob("*.json")}
    check(examples_site.named_by(first / "index.json") <= kept, "the previous index's files stay one publish longer")
    third = built(Path(scratch) / "c", root, "ghi")
    examples_site.publish(third, site)
    gone = examples_site.named_by(first / "index.json") - examples_site.named_by(second / "index.json")
    check(gone and not any((site / f"{name}.json").exists() for name in gone), "files no index names any more are pruned")
    check(json.loads((site / "index.json").read_text())["commit"] == "ghi", "the index is the newest build's")
    name = next(iter(examples_site.named_by(third / "index.json")))
    (third / f"{name}.json").write_text("changed")
    check("keeps its bytes" in why(examples_site.publish, third, site), "a name already published with other bytes is refused")
    return old_state


def test_readback(scratch):
    out = built(Path(scratch) / "r")
    site = Path(scratch) / "served"
    examples_site.publish(out, site)
    base = site.as_uri() + "/"
    check("4 classes" in examples_site.readback(base, "abc", tries=1, pause=0),
          "readback reads every class file and a document and state of each, from outside")
    check("does not serve commit" in why(examples_site.readback, base, "other", 1, 0), "a different commit is not this publish")
    index = json.loads((site / "index.json").read_text())
    victim = next(iter(index["classes"].values()))["file"]
    (site / f"{victim}.json").write_text("{}")
    check("is not the file index.json names" in why(examples_site.readback, base, "abc", 1, 0), "a served file that is not the named bytes is refused")


def main():
    with tempfile.TemporaryDirectory() as scratch:
        for number, test in enumerate((test_build, test_names_hold_bytes, test_left_out, test_refusals, test_publish, test_readback)):
            test(Path(scratch) / str(number))
    print("\nFAILED: " + "; ".join(FAILS) if FAILS else "\nall passed")
    return 1 if FAILS else 0


if __name__ == "__main__":
    sys.exit(main())
