#!/usr/bin/env python3
"""thirdparty_notices - LICENSES/third-party.txt: the licence texts of the libraries an image links.

    python3 tools/thirdparty_notices.py check                    every library dependencies.yml says ships has its section (CI)
    python3 tools/thirdparty_notices.py write IDF MANAGED...     write the file
    python3 tools/thirdparty_notices.py from-list LIST OUT       write another product's file in the same form

`write` needs an ESP-IDF tree at the version base.txt pins, the compilers under $IDF_TOOLS_PATH, and one or more
managed_components folders of a build (between them they hold every registry component); it fetches the pins. Run it, and
commit the file, when `check` names a library, a pin or an ESP-IDF version the file does not have. What NOTICE and the
engine's NOTICE hold (start-up tables, fonts, icons) is not repeated.

LIST is JSON: `intro` (the lines above the first section) and `items`, each with name, licence, source, texts (files, read
from LIST's folder) and, where there is one, version. The website lists what its browser code holds (its scripts/notices.mjs).

@req LIC-3
"""
import json
import os
import re
import sys
from pathlib import Path

import depinventory
import fetchdep

ROOT = Path(__file__).resolve().parent.parent
FILE = "LICENSES/third-party.txt"
APACHE, GPL = "LICENSES/Apache-2.0.txt", "LICENSES/GPL-3.0.txt"
RULE = "=" * 100
HEADING = re.compile(rf"^{RULE}\n(.+)\n(?:version: (.+)\n)?licence: ", re.M)
# The libraries inside ESP-IDF, and where each states its licence; "#" takes only the comment that states it.
PARTS = {
    "esp-idf": ["docs/en/COPYRIGHT.rst"], "freertos": ["components/freertos/FreeRTOS-Kernel/tasks.c#", "components/freertos/FreeRTOS-Kernel/LICENSE.md"],
    "fatfs": ["components/fatfs/src/ff.c#"], "lwip": ["components/lwip/lwip/COPYING"],
    "mbedtls": [], "esp_crt_bundle": [], "tlsf": ["components/heap/tlsf/tlsf.c#"],
    "http_parser": ["components/http_parser/LICENSE.txt", "components/http_parser/http_parser.c#"],
    "xtensa hal": ["components/xtensa/esp32/include/xtensa/config/core-isa.h#"],
    "picolibc": ["components/esp_libc/COPYING.picolibc"],
    "wpa_supplicant": ["components/wpa_supplicant/COPYING"],
    "esp-wifi-phy-blobs": ["components/esp_wifi/lib/LICENSE", "components/esp_phy/lib/LICENSE", "components/esp_coex/lib/LICENSE"],
    "libgcc": [], "esp-nimble": ["components/bt/host/nimble/nimble/LICENSE", "components/bt/host/nimble/nimble/NOTICE"],
    "Bluetooth controller libraries": ["components/bt/controller/lib_esp32c3_family/LICENSE"],
    "tf-psa-crypto": [],
    "protobuf-c": ["components/protobuf-c/protobuf-c/LICENSE"], "esp_http_server": ["components/esp_http_server/src/httpd_main.c#", "LICENSE"],
    "miniz (ROM tinfl)": ["components/esp_rom/include/miniz.h#"],
}
BSD_3 = "The conditions and the disclaimer are those of the BSD 3-clause licence, whose text stands in NOTICE under the BMI270 configuration."
MBEDTLS = f"Copyright The Mbed TLS Contributors (the source states no year). Offered under two licences and used under the first; its text is {APACHE}."
SAID = {
    "mbedtls": MBEDTLS, "tf-psa-crypto": MBEDTLS, "wpa_supplicant": BSD_3,
    "esp-wifi-phy-blobs": "Holds FreeBSD's net80211, Copyright (C) 2004-2008 Sam Leffler, Errno Consulting, under the BSD 2-clause licence, whose\n"
                          "text stands in NOTICE under Seeed_GFX. Espressif publishes these libraries as binaries only.",
    "waveshare/esp_lcd_st7735": "The component has no licence file: its manifest says MIT, its files and its repository Apache-2.0.\n"
                                "It states no copyright line for what is linked.",
    "Bluetooth controller libraries": "Published by Espressif as binaries only; the folder states no copyright line.",
    "esp_crt_bundle": "The certificate list is Mozilla's, under MPL-2.0 (https://mozilla.org/MPL/2.0/), unmodified;\n"
                      "its source form is components/mbedtls/esp_crt_bundle/cacrt_all.pem of ESP-IDF at the version above.\n"
                      "The list states no copyright line.",
    "http_parser": "Copyright Igor Sysoev; copyright Joyent, Inc. and other Node contributors (the source states no year).",
    "tlsf": "The text of the BSD 3-clause licence stands in lumilang-engine/NOTICE, under TLSF.",
    "miniz (ROM tinfl)": "miniz by Rich Geldreich is in the chip's own ROM; an image holds only ESP-IDF's header for it.",
}
IN_NOTICE = ("components/board_io/deps/bmi270.json", "panel/main/deps/")   # NOTICE and the engine's NOTICE hold these
LICENCE_FILE = re.compile(r"(licen[cs]e|copying|notice)(\.(txt|md))?", re.I)
COPYRIGHT = re.compile(r"(?:SPDX-FileCopyrightText:|Copyright\b)[^\n*]*\d{4}[^\n*]*")


def sections(inventory):
    """{name: (kind, entry, version or None)} of every library that ships."""
    idf = inventory["meta"]["toolchain"]["esp-idf"]["pin_value"]
    out = {name: ("component", entry, None) for name, entry in inventory["components"].items() if entry.get("ships", True)}
    out.update({name: ("part", entry, entry.get("version") or idf) for name, entry in inventory["meta"]["idf"].items()
                if entry.get("ships", True)})
    out.update({Path(path).stem: ("pin", {**entry, "pin": path}, entry["version"]) for path, entry in inventory["pins"].items()
                if entry["ships"] and not path.startswith(IN_NOTICE)})
    return out


def findings(text, wanted):
    held = {name: version or None for name, version in HEADING.findall(text)}
    out = [f"{FILE} has no section for {name}" for name in sorted(set(wanted) - set(held))]
    out += [f"{FILE} has a section for {name}, which no image holds" for name in sorted(set(held) - set(wanted))]
    out += [f"{FILE} has {name} at {held[name]}, the tree has {wanted[name][2]}" for name in sorted(set(held) & set(wanted))
            if held[name] != wanted[name][2]]
    return out + [f"{FILE} {line}" for line in unstated(text)]


def unstated(text):
    return [f"gives neither a copyright line for {section.splitlines()[0]} nor says that none is stated" for section in text.split(f"{RULE}\n")[1:]
            if not COPYRIGHT.search(section) and not re.search("states no copyright line|states no year", section)]


def written(intro, items):
    """The file's text; each item is (name, version or None, licence, source, body)."""
    out = [*intro, ""]
    for name, version, licence, source, text in sorted(items, key=lambda item: item[0].lower()):
        out += [RULE, name, *([f"version: {version}"] if version else []), f"licence: {licence}", f"source: {source}", "", text, ""]
    return "\n".join(line.rstrip() for line in "\n".join(out).splitlines()) + "\n"


def stated(path, comment):
    """The licence text of `path`; with `comment`, the first of its comments that names a copyright."""
    text = path.read_text(errors="replace")
    if comment:
        text = next(found for found in re.findall(r"/\*(.*?)\*/", text, re.S) if "opyright" in found)
        text = "\n".join(re.sub(r"^\s?[*/]+ ?", "", line) for line in text.splitlines())
    return text.strip()


def folder_text(folder, apache_text):
    """What a component's folder states: its licence files, and the copyright lines of its sources."""
    texts = [path.read_text(errors="replace").strip() for path in sorted(folder.iterdir())
             if path.is_file() and LICENCE_FILE.fullmatch(path.name)]
    lines = sorted({" ".join(line.split()) for path in folder.rglob("*") if path.suffix in (".c", ".h")
                    and not {"test_apps", "examples"} & set(path.relative_to(folder).parts)
                    for line in COPYRIGHT.findall(path.read_text(errors="replace"))})
    return (texts, []) if texts and "Apache License" not in texts[0] else (texts or [apache_text], lines)


def body(name, kind, entry, sources, apache_text):
    idf, managed = sources
    if kind == "component":
        folder = next((top / name.replace("/", "__") for top in managed if (top / name.replace("/", "__")).is_dir()), None)
        if folder is None:
            raise SystemExit(f"thirdparty_notices: no given folder holds {name}")
        texts, lines = folder_text(folder, apache_text)
    elif kind == "pin":
        texts, lines = folder_text(Path(fetchdep.source_dir(ROOT / entry["pin"])), apache_text)
    else:
        texts, lines = [stated(idf / path.rstrip("#"), path.endswith("#")) for path in PARTS[name]], []
        if name == "libgcc":
            found = sorted(Path(os.environ["IDF_TOOLS_PATH"]).glob("tools/*/*/*/share/licenses/gcc/COPYING.RUNTIME"))
            texts = [found[0].read_text().strip(), (ROOT / GPL).read_text().strip()]
    texts += [SAID[name]] if name in SAID else []
    known = {" ".join((ROOT / path).read_text().split()): f"The text is {path}." for path in (APACHE, GPL)}
    shown = [known.get(" ".join(text.split()), text) for text in texts]
    return "\n\n".join((["\n".join(lines)] if lines else []) + list(dict.fromkeys(shown)))


def write(idf, managed):
    _, _, inventory, _ = depinventory.load(ROOT)
    apache_text = (ROOT / APACHE).read_text().strip()
    intro = ["Third-party software in LumiLang's firmware images: each library with its licence, its copyright lines and where its",
             "source is. Not every image holds every one of them; docs/licences.md says which. Start-up tables, fonts and icons",
             "are in NOTICE and lumilang-engine/NOTICE. Written by tools/thirdparty_notices.py; not edited by hand."]
    text = written(intro, [(name, version, entry["license"], entry["source"], body(name, kind, entry, (idf, managed), apache_text))
                           for name, (kind, entry, version) in sections(inventory).items()])
    (ROOT / FILE).write_text(text)
    print(f"{FILE}: {len(sections(inventory))} libraries, {len(text.encode())} bytes")


def from_list(path, out):
    listed = json.loads(path.read_text())
    text = written(listed["intro"], [(item["name"], item.get("version"), item["licence"], item["source"],
                                      "\n\n".join((path.parent / name).read_text().strip() for name in item["texts"])) for item in listed["items"]])
    found = unstated(text)
    for line in found:
        print(f"FAIL {out} {line}")
    if not found:
        out.write_text(text)
        print(f"{out}: {len(listed['items'])} sections, {len(text.encode())} bytes")
    return 1 if found else 0


def main(arguments):
    if arguments[:1] == ["from-list"] and len(arguments) == 3:
        return from_list(Path(arguments[1]), Path(arguments[2]))
    if arguments[:1] == ["write"] and len(arguments) > 2:
        write(Path(arguments[1]), [Path(path) for path in arguments[2:]])
    elif arguments != ["check"]:
        print(__doc__)
        return 2
    _, _, inventory, _ = depinventory.load(ROOT)
    found = findings((ROOT / FILE).read_text() if (ROOT / FILE).is_file() else "", sections(inventory))
    for line in found:
        print(f"FAIL {line}")
    if not found:
        print(f"ok - {FILE} has every library that ships")
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
