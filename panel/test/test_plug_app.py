#!/usr/bin/env python3
"""Build and run test_plug_app.c: the Python app host reads a stored app's document and script out of its bundle by the names the
manifest gives, and out of the one-file form an app had before bundles.

    python3 panel/test/test_plug_app.py          build under ASan and UBSan, and run
    python3 panel/test/test_plug_app.py --keep   keep the files and the binary, and say where

Every Python app in plugin/plugins, in both forms the store has, must give its own document and its own script byte for byte; so
must scripts with every escape JSON has, and one-file apps as a browser or another tool may have written them. A bundle that lacks an
entry its manifest names is refused, and the log names it; an entry no manifest names is never read. Then test_plug_bundle.py's
truncations and flipped bytes: each file's outcome must be the reference's below, and the sanitizers quiet.
@req PLG-130 @req PLG-126 @req SEC-2 @req SEC-21
"""
import argparse
import hashlib
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
for where in ("plugin", "plugin/host", "tools/lumilangpack", "panel/test"):
    sys.path.insert(0, str(ROOT / where))
import harness  # noqa: E402
import plugc  # noqa: E402
from lumibundle import BundleError, Entry, decode, pack, parse  # noqa: E402
from test_plug_bundle import EVERY_ESCAPE, broken_cases  # noqa: E402

SOURCES = [ROOT / "panel/test/test_plug_app.c", ROOT / "plugin/plugins/python-host/python_host.c", harness.HOST / "fakes/fake_cap_python.c",
           harness.JSON_STREAM / "json_stream.c", ROOT / "lumilang/engine/lumibundle.c", ROOT / "lumilang/ports/host/lumibundle_host.c"]
INCLUDES = [harness.HOST / "shim", harness.HOST / "core", harness.HOST / "fakes", harness.PLUG / "include", harness.JSON_STREAM / "include",
            ROOT / "plugin/caps/cap_python/include", ROOT / "lumilang/include"]
FLAGS = ["-Wall", "-Wextra", "-Werror", "-O1", "-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-fno-sanitize-recover=all"]
BOUND = 4 * 16384   # python_host.c's PYTHON_HOST_DOC_MAX
DOCUMENT = {"lumilang": 1, "id": "escapes", "root": {"type": "label", "id": "script", "text": "é \"quoted\" \\ {back}, [x]"}}
ANOTHER_HOST, REFUSED = ("another-host",), ("app",)


def taken(document, script):
    return (hashlib.sha256(document).hexdigest(), "-" if script is None else hashlib.sha256(script).hexdigest())


def reference(bundle):
    """(document, script) the host must take out of `bundle` by its manifest's names, REFUSED, or ANOTHER_HOST for no bundle."""
    if bundle[:4] != b"FBND":
        return ANOTHER_HOST
    try:
        _, entries = parse(bundle)
        found = {entry.name: entry for entry in entries}
        manifest = json.loads(decode(found["plugin.json"]))
        named = [found[manifest[part]] for part in ("document", "script")]
        if any(entry.raw > BOUND for entry in (found["plugin.json"], *named)):
            return REFUSED
        return taken(*map(decode, named))
    except (BundleError, KeyError, ValueError, TypeError):
        return REFUSED


def bundle(document=b'{"lumilang":1}', script=b"pass\n", manifest=None, extra=(), leave=()):
    manifest = {"id": "app", "document": "app.lumi.json", "script": "app.py"} if manifest is None else manifest
    entries = [Entry("app.lumi.json", "document", document, "deflate"), Entry("app.py", "script", script, "deflate"),
               Entry("plugin.json", "manifest", plugc.compact_json(manifest))]
    return pack([entry for entry in (*entries, *extra) if entry.name not in leave])


def app_cases():
    """name -> (stored bytes, outcome): every shipped app and every escape, as the bundle and as the one file."""
    cases = {}
    for pid in plugc.python_apps():
        app, _, script = plugc.python_app_parts(pid)
        document = plugc.compact_json(json.loads((app["dir"] / app["document"]).read_text()))   # the grant is cut, so the plugin's own file
        cases[f"app-{pid}"] = (plugc.python_app_bundle(pid), taken(document, script.encode()))
        cases[f"app-{pid}-one-file"] = (plugc.python_app_bytes(pid), taken(document, script.encode()))
    document = plugc.compact_json(DOCUMENT)
    for name, script in (("escapes", EVERY_ESCAPE.replace("\0", "") * 3), ("one-line", "x = 1\n"), ("empty", "")):
        cases[f"{name}"] = (bundle(document, script.encode()), taken(document, script.encode()))
        cases[f"{name}-one-file"] = (plugc.compact_json({**DOCUMENT, "script": script}), taken(document, script.encode()))
    return cases


def one_file_cases():
    """One-file apps nobody's plugc wrote: the script in any place, spaced, escaped to ASCII, or nested where it is not the app's."""
    script = "print('é 🐦', \"x\")\n"
    members = list(DOCUMENT.items())
    cases = {f"script-{at}": (plugc.compact_json(dict([*members[:at], ("script", script), *members[at:]])), taken(plugc.compact_json(DOCUMENT), script.encode()))
             for at in range(len(members) + 1)}
    cases["ascii"] = (json.dumps({**DOCUMENT, "script": script}, separators=(",", ":")).encode(),
                      taken(json.dumps(DOCUMENT, separators=(",", ":")).encode(), script.encode()))
    spaced = b'\n { "lumilang" : 1 , "script" : "x = 1" , "root" : { } } \n'
    cases["spaced"] = (spaced, taken(spaced.replace(b'"script" : "x = 1" ,', b""), b"x = 1"))
    nested = b'{"lumilang":1,"root":{"script":"x"}}'
    cases["nested"] = (nested, taken(nested, None))
    cases["not-a-string"] = (b'{"lumilang":1,"script":{"x":1}}', REFUSED)
    cases["cut-short"] = (b'{"lumilang":1,"script":"x', REFUSED)
    cases["over-the-bound"] = (b'{"a":"' + b"x" * BOUND + b'","script":"x"}', REFUSED)
    cases["a-document"] = (b'{"lumilang":1,"root":{}}', ANOTHER_HOST)
    cases["nothing"] = (b"", ANOTHER_HOST)
    return cases


def bundle_cases():
    """name -> (bundle, the entry the log must call missing, or None)."""
    stray = [Entry("main.py", "script", b"raise SystemExit\n"), Entry("other.lumi.json", "document", b"{}")]
    return {"no-script": (bundle(leave=("app.py",)), "app.py"), "no-document": (bundle(leave=("app.lumi.json",)), "app.lumi.json"),
            "no-manifest": (bundle(leave=("plugin.json",)), None), "manifest-names-none": (bundle(manifest={"id": "app"}), None),
            "manifest-names-another": (bundle(manifest={"document": "app.lumi.json", "script": "gone.py"}, extra=stray), "gone.py"),
            "strays": (bundle(extra=stray), None), "stray-alone": (bundle(manifest={"id": "app"}, extra=stray), None),
            "script-over-bound": (bundle(script=b"#" * (BOUND + 1)), None),
            "large-picture": (bundle(extra=[Entry("assets/" + "a" * 64, "image", b"p" * (BOUND * 9), "deflate")]), None)}


def build(scratch):
    binary = scratch / "test_plug_app"
    includes = [f"-I{path}" for path in (*INCLUDES, harness.lwjson_dir())]
    subprocess.run([harness.CC, *FLAGS, *includes, *map(str, SOURCES), str(harness.lwjson_source()), "-ldl", "-lm", "-o", str(binary)], check=True)
    return binary


def run(binary, files, scratch):
    """name -> (outcome, the entries called missing)."""
    names = {}
    for index, (name, data) in enumerate(files.items()):
        names[f"{scratch}/{index}.app"] = name
        Path(f"{scratch}/{index}.app").write_bytes(data)
    found, paths = {}, list(names)
    for start in range(0, len(paths), 400):   # an argument list the shell takes
        made = subprocess.run([str(binary), *paths[start:start + 400]], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
        if made.returncode:
            sys.exit(f"test_plug_app: the host exited {made.returncode}\n{made.stdout[-3000:]}")
        for block in made.stdout.split("@ ")[1:]:
            path, *lines = block.splitlines()
            outcome = next(tuple(line.split(" ")[1:]) for line in lines if line.startswith(("ok ", "refused ")))
            found[names[path]] = (("kept after it was given back",) if "kept" in lines else outcome,
                                  [line.split("entry-missing:", 1)[1] for line in lines if "entry-missing:" in line])
    return found


def failures_of(wanted, missing, found):
    """One line for each file whose outcome or missing entry is not the reference's."""
    failures = [f"{name}: {found[name][0]}, the reference says {outcome}" for name, (_, outcome) in wanted.items() if found[name][0] != outcome]
    failures += [f"{name}: the log calls {found[name][1]} missing, not {entry}" for name, entry in missing.items()
                 if found[name][1] != ([entry] if entry else [])]
    if reference(wanted["strays"][0]) != taken(b'{"lumilang":1}', b"pass\n") or reference(wanted["no-script"][0]) != REFUSED:
        failures.append("the reference itself reads an entry no manifest names, or misses none")
    return failures


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--keep", action="store_true", help="keep the files and the binary, and say where")
    arguments = parser.parse_args()
    scratch = Path(tempfile.mkdtemp(prefix="plug_app_"))
    wanted = {**app_cases(), **one_file_cases()}
    missing = {name: entry for name, (_, entry) in bundle_cases().items()}
    wanted.update({name: (data, reference(data)) for name, (data, _) in bundle_cases().items()})
    altered = {name: data for name, data in broken_cases(wanted["app-scarf-hare"][0]).items() if name.startswith(("cut", "flip", "data", "not-a"))}
    wanted.update({f"altered-{name}": (data, reference(data)) for name, data in altered.items()})
    found = run(build(scratch), {name: data for name, (data, _) in wanted.items()}, scratch)
    failures = failures_of(wanted, missing, found)
    accepted = sum(reference(data) not in (REFUSED, ANOTHER_HOST) for data in altered.values())
    print(f"{len(app_cases())} apps give their own document and script; {len(one_file_cases())} one-file shapes and {len(missing)} bundles as the "
          f"reference; {len(altered)} altered files, {accepted} of them still whole")
    if arguments.keep:
        print(f"kept in {scratch}")
    else:
        shutil.rmtree(scratch)
    for failure in failures[:20]:
        print(f"FAIL {failure}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
