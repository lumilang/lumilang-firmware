"""@req PLG-21 - a state handed to `harness.py render` reaches the picture.

    python3 plugin/host/render/test_state_reaches_render.py

The assertion is about pixels rather than about a message: one document, two
states, two different pictures. It drives harness.py rather than the tier-2
binary the other tests in this directory drive, because the harness is the
layer #709 was wrong in - the binary was doing exactly what it was told, and
a test that runs the binary cannot see this class of bug at all.
"""
import json
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from render_test_util import ROOT  # noqa: E402
sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools"))
from lumilangvalues import read  # noqa: E402

HARNESS = ROOT / "plugin" / "host" / "harness.py"
SIZE = "320x240"

DOC = {"lumilang": 1, "id": "st", "root": {
    "type": "col", "width": "fill", "height": "fill", "padding": "3mm",
    "children": [{"type": "label", "id": "v", "text": read("note")}]}}
HOT = {"note": "HOT", "unread": 3}
COLD = {"note": "COLD", "unread": 0}


def write(tmp, name, text):
    """A file under `tmp` holding `text`; its path."""
    p = Path(tmp) / name
    p.write_text(text)
    return str(p)


def render(tmp, name, state_arg, extra=(), with_doc=True):
    """One `harness.py render`. (exit code, output, PNG bytes or b"")

    `with_doc` picks the document: True the bound one, False none at all -
    the plugin's own view, where there is no document to check a state
    against and so the path an unchecked state reaches unseen - and
    "notlumilang" a file that is JSON but not a LumiLang document.
    """
    prefix = Path(tmp) / name
    argv = [sys.executable, str(HARNESS), "render", "calculator",
            "--size", SIZE, "--png", str(prefix), "--no-tree"]
    if with_doc == "notlumilang":
        argv += ["--doc", write(tmp, "notlumilang.json", json.dumps({"a": 1}))]
    elif with_doc:
        argv += ["--doc", write(tmp, "doc.lumi.json", json.dumps(DOC))]
    if state_arg is not None:
        argv += ["--state", state_arg]
    r = subprocess.run(argv + list(extra), cwd=ROOT,
                       capture_output=True, text=True)
    png = Path(f"{prefix}-{SIZE}.png")
    return r.returncode, r.stdout + r.stderr, png.read_bytes() if png.exists() else b""


def check_renders(tmp, label, as_file, fails):
    """The same document under HOT and COLD, in one of the two spellings a
    state may be written in: a path, or the JSON itself."""
    args = [write(tmp, f"{label}-{name}.json", json.dumps(state)) if as_file
            else json.dumps(state)
            for name, state in (("hot", HOT), ("cold", COLD))]
    rc_a, out_a, png_a = render(tmp, f"{label}-hot", args[0])
    rc_b, out_b, png_b = render(tmp, f"{label}-cold", args[1])
    if rc_a or rc_b:
        print(f"FAIL: {label}: render refused a good state ({rc_a}, {rc_b})\n"
              f"{out_a}\n{out_b}")
        return fails + 1
    if not png_a or not png_b:
        print(f"FAIL: {label}: no PNG written")
        return fails + 1
    if png_a == png_b:
        print(f"FAIL: {label}: 'HOT' and 'COLD' drew the same pixels, so the "
              f"state never reached the render (#709)")
        return fails + 1
    return fails


def check_refusal(tmp, label, state_arg, want, fails, with_doc=True):
    """A state that cannot reach the picture is refused, and the refusal says
    enough to act on."""
    rc, out, png = render(tmp, label, state_arg, with_doc=with_doc)
    if rc == 0:
        print(f"FAIL: {label}: rendered instead of refusing ({state_arg!r})")
        return fails + 1
    if png:
        print(f"FAIL: {label}: refused and still wrote a PNG")
        return fails + 1
    missing = [w for w in want if w not in out]
    if missing:
        print(f"FAIL: {label}: the refusal never says {missing}\n{out}")
        return fails + 1
    return fails


def check_again_state(tmp, fails):
    """`--again-state` is resolved by the same code as `--state`, so it gets
    the same proof: a second state, as a file, actually retargets."""
    rc, out, _ = render(tmp, "again", write(tmp, "a2.json", json.dumps(HOT)),
                        extra=["--again", "--again-state",
                               write(tmp, "b2.json", json.dumps(COLD))])
    if rc:
        print(f"FAIL: again: render refused a good --again-state ({rc})\n{out}")
        return fails + 1
    if '"state_changed":true' not in out.replace(" ", ""):
        print(f"FAIL: again: --again-state never reached the render\n{out}")
        return fails + 1
    return fails


def main():
    checks, fails = 0, 0
    with tempfile.TemporaryDirectory() as tmp:
        # The bug, in both spellings: a path (what #709 was) and the JSON
        # itself (what worked, and has to keep working).
        for spelling in (True, False):
            checks += 1
            fails = check_renders(tmp, f"r{spelling}", spelling, fails)

        # Each of these rendered a plausible, wrong picture and exited 0.
        # `with_doc=False` is the plugin's own view: no document means no
        # binding check, so every state check that path gets happens before
        # the renderer is reached, or not at all.
        cases = [
            # a typo in a path
            ("nopath", str(Path(tmp) / "typo.json"),
             ["as a path:", "as JSON:"], True),
            # keys the document does not read
            ("unbound", json.dumps({"other": 1}),
             ["binds nothing", "note"], True),
            # a state FILE that is not JSON
            ("badfile", write(tmp, "bad.json", '{"note": '),
             ["is not JSON"], False),
            # JSON, but not an object: a binding reads it by key
            ("scalar", "[1,2,3]", ["JSON object", "an array"], False),
            # a document that is JSON but not LumiLang
            ("baddoc", json.dumps(HOT), ["not a LumiLang document"], "notlumilang"),
        ]
        for label, arg, want, doc in cases:
            checks += 1
            fails = check_refusal(tmp, label, arg, want, fails, with_doc=doc)

        checks += 1
        fails = check_again_state(tmp, fails)
    print(f"state-reaches-render: {checks - fails}/{checks} checks, "
          f"{fails} failures")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
