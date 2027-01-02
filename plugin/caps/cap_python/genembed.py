#!/usr/bin/env python3
"""genembed - MicroPython's embed package for cap_python, made once per pin and port.

    python3 plugin/caps/cap_python/genembed.py   print the package directory, making it first if not cached

The package is ports/embed's output (embed.mk) for port/mpconfigport.h, its qstrs and root pointers scanned from
python_vm.c, python_json.c and python_math.c. CAP_PYTHON_SESSION=1 in the environment (an image class naming it, CMakeLists.txt)
makes the session's package (PLG-124): its sources and the adapters an app reaches scanned too (a dev session's: all), under
-DCAP_PYTHON_SESSION=1, cached under its own key; PANEL_DEV_PYTHON=1 (DEV-49) implies it and adds -DPANEL_DEV_PYTHON=1.
Only a session build compiles an adapter. A session's package also holds MicroPython's asyncio, as py/modasyncio.c and
py/frozen_asyncio.c (freeze_asyncio.py; PLG-191), which needs the pin's mpy-cross, built once. Cached through tools/fetchdep.py, keyed on the pin and every input here;
the firmware build (CMakeLists.txt) and the host test (plugin/test/test_cap_python.py) both read it.
Exit 0 printed a directory, 2 could not.

@req PLG-102 @req REG-7
"""
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[2] / "tools"))
import fetchdep  # noqa: E402
sys.path.insert(0, str(HERE))
import freeze_asyncio  # noqa: E402

PIN = HERE / "micropython.json"
CONFIG = HERE / "port" / "mpconfigport.h"
# A capability's MicroPython adapter (its capability.json `python_source`), compiled only where the session is.
ADAPTERS = sorted(manifest.parent / json.loads(manifest.read_text())["python_source"]
                  for manifest in HERE.parent.glob("*/capability.json")
                  if "python_source" in json.loads(manifest.read_text()))
DEV = os.environ.get("PANEL_DEV_PYTHON", "") == "1"
# A network grant reaches these two (PLG-124); the others (i2c, ble) take a dev session's grant only (DEV-49).
APP_ADAPTERS = [adapter for adapter in ADAPTERS if adapter.parent.name in ("cap_network", "cap_ssdp")]
# The session's MicroPython-facing files (PLG-124, DEV-49), scanned only for a session build.
SESSION_SOURCES = [HERE / "python_dev_vm.c", HERE / "python_dev_http.c", HERE / "python_dev_stream.c", HERE / "python_dev_filter.c",
                   HERE / "python_dev_async.c", HERE / "python_dev_time.c", HERE / "python_dev_store.c", HERE / "python_dev_text.c",
                   *(ADAPTERS if DEV else APP_ADAPTERS)]
SESSION = DEV or os.environ.get("CAP_PYTHON_SESSION", "") == "1"
# The Android app's surface calls (DEV-63): a part of python_dev_vm.c that the app's build names here, so its qstrs are
# scanned only for that package and no board's build reads it.
SURFACES = os.environ.get("CAP_PYTHON_SURFACES", "")
PARTS = [Path(SURFACES)] if SURFACES else []
SCANNED = [HERE / "python_vm.c", HERE / "python_json.c", HERE / "python_math.c", HERE / "python_vm.h", HERE / "include" / "cap_python.h",
           HERE.parents[2] / "panel" / "components" / "json_stream" / "include" / "json_stream.h"]
if SESSION:
    SCANNED += [*SESSION_SOURCES, HERE / "python_dev.h", HERE / "python_dev_async.h", HERE / "include" / "cap_python_dev.h"]


def mpy_cross(source: Path) -> Path:
    """The pin's bytecode compiler for this host."""
    def fill(work: Path):
        made = subprocess.run(["make", "-s", f"-j{os.cpu_count() or 1}", "-C", str(source / "mpy-cross"), f"BUILD={work}/build", "PROG=mpy-cross"],
                              capture_output=True, text=True)
        if made.returncode:
            raise fetchdep.FetchError(f"mpy-cross failed:\n{made.stdout}{made.stderr}")
        shutil.copy(work / "build" / "mpy-cross", work / "mpy-cross")
        shutil.rmtree(work / "build")

    return fetchdep.cached(f"micropython-mpy-cross-{json.loads(PIN.read_text())['commit'][:12]}", fill) / "mpy-cross"


def str_methods(source: Path) -> str:
    """`str`'s method table as the pinned objstr.c has it, with python_dev_text.c's casefold as its last row. @req PLG-207"""
    text = (source / "py" / "objstr.c").read_text()
    table = re.search(r"array_bytearray_str_bytes_locals_table\[\] = \{\n.*?&bytes_decode_obj\) \},\n    #endif\n(.*?)^\};", text, re.S | re.M)
    if not table:
        raise fetchdep.FetchError("objstr.c: str's method table is not where python_dev_text.c takes it from")
    declared = [f"MP_DECLARE_{kind}({name});\n" for kind, name in re.findall(r"^MP_DEFINE_(CONST_FUN_OBJ_\w+)\((\w+),", text, re.M) if f"&{name})" in table[1]]
    return f"{''.join(declared)}static const mp_rom_map_elem_t str_methods_table[] = {{\n{table[1]}" \
           "    { MP_ROM_QSTR(MP_QSTR_casefold), MP_ROM_PTR(&text_casefold_obj) },\n};\n"


def add_asyncio(source: Path, work: Path) -> None:
    """MicroPython's scheduler into the package's py/, where every build takes its files and a failed check stops the script (PLG-136)."""
    scratch = work / "asyncio"
    scratch.mkdir()
    try:
        text = freeze_asyncio.freeze(source, mpy_cross(source), work / "build-embed/genhdr/qstrdefs.preprocessed.h", scratch)
    except freeze_asyncio.Moved as moved:
        raise fetchdep.FetchError(f"asyncio: {moved}") from moved
    (work / "package" / "py" / "frozen_asyncio.c").write_text(text)
    shutil.rmtree(scratch)


def package_dir() -> Path:
    source = fetchdep.source_dir(PIN)
    digest = hashlib.sha256()
    for path in [PIN, CONFIG, Path(__file__), HERE / "freeze_asyncio.py", HERE / "panel_asyncio.py", *SCANNED, *PARTS]:
        digest.update(path.read_bytes())
    scanned = [HERE / "python_vm.c", HERE / "python_json.c", HERE / "python_math.c"] + (SESSION_SOURCES if SESSION else [])
    includes = [HERE / "include", HERE.parents[2] / "panel" / "components" / "json_stream" / "include"]
    defines = (" -DCAP_PYTHON_SESSION=1" if SESSION else "") + (" -DPANEL_DEV_PYTHON=1" if DEV else "")
    defines += "".join(f""" '-DCAP_PYTHON_SURFACES_PART="{part.name}"'""" for part in PARTS)
    if SESSION:
        includes += [*(adapter.parent / "include" for adapter in ADAPTERS),
                     HERE.parents[1] / "host" / "shim",   # esp_err.h for cap_network.h's and cap_https.h's scan only
                     HERE, HERE.parent / "cap_keep" / "include", HERE.parent / "cap_secret" / "include", HERE.parent / "cap_https" / "include", HERE.parent / "cap_tcp" / "include", HERE.parent / "cap_time" / "include",
                     HERE.parents[2] / "panel" / "components" / "xml_stream" / "include"]
        includes += [part.parent for part in PARTS]
        if PARTS: includes.append(HERE.parents[2] / "panel" / "components" / "image_decode" / "include")   # the Android part names HW-185 statuses

    def fill(work: Path):
        shutil.copy(CONFIG, work / "mpconfigport.h")
        if SESSION:
            (work / "str_methods.h").write_text(str_methods(source))
        (work / "Makefile").write_text(
            f"MICROPYTHON_TOP = {source}\n"
            f"PACKAGE_DIR = {work}/package\n"
            f"SRC_QSTR += {' '.join(map(str, scanned))}\n"
            f"CFLAGS += -I{work} {' '.join(f'-I{include}' for include in includes)}{defines}\n"
            "include $(MICROPYTHON_TOP)/ports/embed/embed.mk\n")
        made = subprocess.run(["make", "-s", "-C", str(work)], capture_output=True, text=True)
        if made.returncode:
            raise fetchdep.FetchError(f"embed.mk failed:\n{made.stdout}{made.stderr}")
        if SESSION:
            add_asyncio(source, work)
            shutil.move(work / "str_methods.h", work / "package" / "str_methods.h")
        shutil.rmtree(work / "build-embed")

    return fetchdep.cached(f"micropython-embed-{'surfaces-' if SURFACES else ''}{'dev-' if DEV else 'session-' if SESSION else ''}{digest.hexdigest()[:12]}", fill) / "package"


def main() -> int:
    try:
        print(package_dir())
    except fetchdep.FetchError as error:
        print(f"genembed: {error}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
