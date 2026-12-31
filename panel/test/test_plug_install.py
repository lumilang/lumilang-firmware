#!/usr/bin/env python3
"""Build and run test_plug_install.c: the store installer behind PLG-107, then
break each of its guards and require the suite to go red.

    python3 panel/test/test_plug_install.py            build, run, mutate
    python3 panel/test/test_plug_install.py --no-mutate  build and run only
    python3 panel/test/test_plug_install.py --help      this text

Plain `cc`, no ESP-IDF: panel_plug_install.c's portable core over the real
pluginfs.c and the mock block device. A guard the suite does not see prints
`NOT RED` and fails the run.

@req PLG-107
"""
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
HERE = ROOT / "panel" / "test"
sys.path.insert(0, str(ROOT / "plugin" / "host"))
import harness  # noqa: E402  - for CC only

CORE = ROOT / "panel" / "main" / "panel_plug_install.c"
SOURCES = [
    HERE / "test_plug_install.c",
    HERE / "pluginfs_mock.c",
    ROOT / "panel" / "components" / "pluginfs" / "pluginfs.c",
]
INCLUDES = [HERE, ROOT / "panel" / "main", ROOT / "panel" / "components" / "pluginfs" / "include", ROOT / "lumilang" / "include"]

# (what the guard does, the text that carries it, what replaces it)
MUTATIONS = [
    ("kind policy", ": !plug_install_kind_ok(request->kind, false)) {", ": 0) {"),
    ("local kind policy", "if (request->local ? !plug_install_local_kind_ok(request->kind)", "if (request->local ? 0"),
    ("a store install needs its url", "if ((!request->local && (request->url", "if ((0 && (request->url"),
    ("id rule", "if (!plug_install_id_ok(request->id)) {", "if (0) {"),
    ("capability names", "if (!caps_announced(ports->announced, request->caps, detail, detail_size)) {",
     "if (0 && !caps_announced(ports->announced, request->caps, detail, detail_size)) {"),
    ("memory floor", "if (ports->free_internal(ports->context) < PLUG_INSTALL_FLOOR_BYTES) {", "if (0) {"),
    ("a refused begin fetches nothing", "request, filename, version, reason, reason_size)) {", "request, filename, version, reason, reason_size) && 0) {"),
    ("body longer than declared", "if (size > job->bytes - job->received) {", "if (0) {"),
    ("body shorter than declared", "if (job.received != job.bytes) {", "if (0) {"),
    ("sha256", "request->local ? NULL : request->sha256", "NULL"),
    ("abort on failure", "} else {                                                                  /* GUARD: cleanup", "} else if (0) {   /* GUARD: cleanup"),
    ("writer released", "    ports->hold(ports->context, false);\n", ""),
    ("writer held while open", "        ports->hold(ports->context, true);\n", ""),
]


def build(core, out, defines=()):
    command = [harness.CC, "-Wall", "-Wextra", "-Werror", "-O1", "-g", *defines, "-o", str(out)]
    command += [f"-I{include}" for include in INCLUDES] + [str(source) for source in SOURCES] + [str(core)]
    return subprocess.run(command, capture_output=True, text=True)


def main():
    args = sys.argv[1:]
    if "-h" in args or "--help" in args:
        print(__doc__)
        return 0
    with tempfile.TemporaryDirectory(prefix="plug-install-") as td:
        out = Path(td) / "run"
        built = build(CORE, out)
        if built.returncode:
            print(built.stderr)
            return 1
        if subprocess.run([str(out)]).returncode:
            return 1
        built = build(CORE, out, ["-DPLUG_BUNDLE_OPENS=0"])   # the size-floor image (PLG-126)
        if built.returncode:
            print(built.stderr)
            return 1
        print("with PANEL_PLUG_BUNDLE off:")
        if subprocess.run([str(out)]).returncode:
            return 1
        if "--no-mutate" in args:
            return 0
        source = CORE.read_text()
        bad = 0
        for label, old, new in MUTATIONS:
            if source.count(old) != 1:
                print(f"BROKEN MUTATION  {label}: {source.count(old)} matches")
                bad += 1
                continue
            mutated = Path(td) / "panel_plug_install.c"
            mutated.write_text(source.replace(old, new))
            built = build(mutated, out)
            if built.returncode:
                print(f"BROKEN MUTATION  {label}: does not build\n{built.stderr}")
                bad += 1
            elif subprocess.run([str(out)], capture_output=True).returncode == 0:
                print(f"NOT RED          {label}")
                bad += 1
            else:
                print(f"red              {label}")
        return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
