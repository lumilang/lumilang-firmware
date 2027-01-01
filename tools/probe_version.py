#!/usr/bin/env python3
"""probe_version - the probe image's version is a hash of the inputs its bytes come from, so the same inputs build
the same image and a board that runs it is not asked to flash it again (CI-59).

    python3 tools/probe_version.py                   print the version, `probe-<12 hex>` (probe/CMakeLists.txt's PROJECT_VER)
    python3 tools/probe_version.py inputs            list the files and pins it hashed
    python3 tools/probe_version.py compare BUILT PUBLISHED
                                                     the same version in both images needs the same bytes (nightly)
    python3 tools/probe_version.py selftest

The hash covers the working tree's copy of each tracked input, so an uncommitted edit moves it; outside a git tree
the version is `probe-dev`. PROBE_QEMU in the environment (probe/test/qemu_fp.py) appends `-qemu`: that build links
other code. An input missing from INPUTS is caught by `compare` on the scheduled run: same version, other bytes.
Exit 0 done, 1 refused or failed, 2 usage.

@req CI-59
"""
import argparse
import hashlib
import os
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import firstflash  # noqa: E402

PREFIX, DIGITS = "probe-", 12
# What the probe's image build reads: the IDF project, board_io (EXTRA_COMPONENT_DIRS), the board data i2c_ranked.h is
# ranked from, the header generators and what they import, the lumilang-tools pin (setup_fields.json), the ESP-IDF image
# record, and the probe job's own build steps. Directories end in `/`.
INPUTS = (
    "probe/CMakeLists.txt", "probe/sdkconfig.defaults", "probe/sdkconfig.defaults.esp32s3", "probe/sdkconfig.defaults.esp32p4", "probe/sdkconfig.esp32p4-rev3",
    "probe/main/", "components/board_fp/", "components/board_io/", "boards",
    "tools/firmware_headers.cmake", "tools/firmware_headers.py", "tools/setupfields.py", "tools/i2c_priors.py",
    "tools/boardview.py", "tools/derived_cache.py", "tools/ccache_namespace.cmake", "tools/fetchdep.cmake", "tools/fetchdep.py",
    "tools/ppaworkaround.py", "tools/probe_version.py", "tools/quiet_secrets.cmake", "tools/http_client_log.h",
    "lumilang-tools", "tools/idf-image.yml", ".github/workflows-src/020-probe/",
)
SKIPPED = (".md",)   # prose no build reads
APP_VERSION_AT = firstflash.APP_DESC_OFFSET + 16   # esp_app_desc_t.version, 32 bytes
APP_ELF_SHA_AT = firstflash.APP_DESC_OFFSET + 144  # esp_app_desc_t.app_elf_sha256


def tracked(root=ROOT):
    """(path, mode, object id) for every tracked input, in path order; None outside a git tree."""
    try:
        listing = subprocess.run(["git", "-C", str(root), "ls-files", "-s", "-z", "--", *INPUTS],
                                 capture_output=True, check=True).stdout.decode()
    except (OSError, subprocess.CalledProcessError):
        return None
    entries = []
    for line in filter(None, listing.split("\0")):
        meta, path = line.split("\t", 1)
        mode, object_id = meta.split()[:2]
        if not path.endswith(SKIPPED):
            entries.append((path, mode, object_id))
    return sorted(set(entries))


def version(root=ROOT, environment=os.environ):
    """`probe-<12 hex>` over each input's path and working-tree bytes (a submodule's pinned commit)."""
    entries = tracked(root)
    if not entries:
        name = PREFIX + "dev"
    else:
        digest = hashlib.sha256()
        for path, mode, object_id in entries:
            file = Path(root, path)
            if mode == "160000":
                content = object_id.encode()
            elif file.is_file():
                content = file.read_bytes()
            else:
                continue   # deleted in the working tree
            digest.update(path.encode() + b"\0" + hashlib.sha256(content).digest())
        name = PREFIX + digest.hexdigest()[:DIGITS]
    return name + ("-qemu" if environment.get("PROBE_QEMU") else "")


def describe(blob):
    """(version, 16 hex of the app ELF sha256) of a probe app or merged image."""
    app = firstflash.probe_app(blob)
    return (app[APP_VERSION_AT:APP_VERSION_AT + 32].split(b"\0")[0].decode("utf-8", "replace"),
            app[APP_ELF_SHA_AT:APP_ELF_SHA_AT + 8].hex())


def compare(built, published):
    """(passed, sentence): one version in both images needs the same bytes; another version has nothing to compare."""
    try:
        built_version, built_build = describe(built)
        published_version, published_build = describe(published)
    except (firstflash.Refused, IndexError, ValueError, struct.error) as error:
        return False, f"not a probe image: {error}"
    if built_version != published_version:
        return True, (f"the inputs changed since the publish ({published_version} -> {built_version}), so the bytes "
                      "may differ: nothing to compare")
    if built == published:
        return True, f"{built_version}: the same inputs built the same {len(built)} bytes (build {built_build})"
    offset = next((at for at, (one, other) in enumerate(zip(built, published)) if one != other), min(len(built), len(published)))
    return False, (f"{built_version}: the same inputs built other bytes - {len(published)} B published, {len(built)} B "
                   f"built, first difference at {offset:#x}, build {published_build} -> {built_build}. An input the "
                   "image reads is missing from tools/probe_version.py INPUTS, or the build is not reproducible")


def selftest():
    import importlib
    failures = []

    def check(name, condition):
        print(("ok    " if condition else "FAIL  ") + name)
        if not condition:
            failures.append(name)

    for module in ("firmware_headers", "i2c_priors", "setupfields", "boardview"):   # what probe/main's generators import
        importlib.import_module(module)
    ours = {Path(module.__file__).resolve().relative_to(ROOT).as_posix() for module in list(sys.modules.values())
            if getattr(module, "__file__", None) and Path(module.__file__).resolve().is_relative_to(ROOT / "tools")}
    check("every tools/ module the probe's header generators import is an input",
          ours - {"tools/firstflash.py"} <= set(INPUTS))
    named = {"tools/" + name for path, _, _ in tracked() if path.endswith(("CMakeLists.txt", ".cmake"))
             for name in re.findall(r"tools/([\w.]+\.(?:py|cmake))", Path(ROOT, path).read_text())}
    check("every tools/ file an input's cmake names is an input", named <= set(INPUTS))
    name = version()
    check("the version names its inputs", name.startswith(PREFIX) and len(name) in (len(PREFIX) + DIGITS, len(PREFIX) + 3))
    check("a QEMU build says so", version(environment={"PROBE_QEMU": "1"}).endswith("-qemu"))
    with tempfile.TemporaryDirectory() as scratch:
        git = ["git", "-C", scratch, "-c", "user.name=t", "-c", "user.email=t@t"]
        subprocess.run(git[:3] + ["init", "-q"], check=True)
        Path(scratch, "probe/main").mkdir(parents=True)
        Path(scratch, "probe/main/a.c").write_text("int a;\n")
        Path(scratch, "probe/main/README.md").write_text("prose\n")
        subprocess.run(git + ["add", "-A"], check=True)
        first = version(scratch, {})
        Path(scratch, "probe/main/README.md").write_text("other prose\n")
        check("prose moves no version", version(scratch, {}) == first)
        Path(scratch, "probe/main/a.c").write_text("int b;\n")
        check("an uncommitted source edit moves the version", version(scratch, {}) != first)
        Path(scratch, "probe/main/a.c").unlink()
        check("a deleted source moves the version", version(scratch, {}) != first)
    check("outside a git tree the version is dev", version("/", {}) == PREFIX + "dev")

    def image(name, filler=b"\x11"):
        blob = bytearray(24 + 8 + 256 + 16)
        blob[0], blob[1] = firstflash.IMAGE_MAGIC, 1
        blob[24 + 4:24 + 8] = (256).to_bytes(4, "little")
        blob[firstflash.APP_DESC_OFFSET:firstflash.APP_DESC_OFFSET + 4] = firstflash.APP_DESC_MAGIC.to_bytes(4, "little")
        blob[APP_VERSION_AT:APP_VERSION_AT + len(name)] = name.encode()
        blob[APP_ELF_SHA_AT:APP_ELF_SHA_AT + 8] = filler * 8
        return bytes(blob)

    same, other = image("probe-aaaaaaaaaaaa"), image("probe-aaaaaaaaaaaa", b"\x22")
    check("one version, one set of bytes passes", compare(same, same)[0])
    check("one version, other bytes fails", not compare(other, same)[0])
    check("another version has nothing to compare", compare(image("probe-bbbbbbbbbbbb", b"\x22"), same)[0])
    check("a file that is no probe image fails", not compare(b"\0" * 64, same)[0])
    check("a cut-off image fails", not compare(same[:40], same)[0])
    return 1 if failures else 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    commands = parser.add_subparsers(dest="command")
    commands.add_parser("inputs")
    pair = commands.add_parser("compare")
    pair.add_argument("built")
    pair.add_argument("published")
    commands.add_parser("selftest")
    arguments = parser.parse_args(argv)
    if arguments.command == "inputs":
        for path, mode, object_id in tracked() or []:
            print(f"{path} {object_id}" if mode == "160000" else path)
        return 0
    if arguments.command == "compare":
        passed, sentence = compare(Path(arguments.built).read_bytes(), Path(arguments.published).read_bytes())
        print(("" if passed else "::error::") + sentence)
        return 0 if passed else 1
    if arguments.command == "selftest":
        return selftest()
    print(version())
    return 0


if __name__ == "__main__":
    sys.exit(main())
