#!/usr/bin/env python3
"""pages_manifest - how the flashing page job reads the update manifests it publishes. @req WEB-36

    python3 tools/pages_manifest.py check DIR          each entry of DIR/firmware.json against the image it names
    python3 tools/pages_manifest.py set-id IMAGE       the set composed into IMAGE
    python3 tools/pages_manifest.py virtual-panel OLD NEW MANIFEST BUNDLE...
                                                       OLD's published virtual panels into NEW, then BUNDLE, which
                                                       must name MANIFEST's version; prints that version
    python3 tools/pages_manifest.py channels OLD NEW   the store channels OLD serves and NEW does not build, with their images, into NEW

A manifest is one JSON line, then a `sig` line when signed (OTA-2); every reader here takes the leading
JSON value. The pages job runs on main only, so on a pull request that changes this file, imagefacts.py or
mkstore.py, tools/test_mksite.py runs these readers on a manifest imagefacts.py signed with a throwaway key (#3093).
"""
import json
import shutil
import sys
import tarfile
from pathlib import Path

import mklib
import imagefacts

ROOT = Path(__file__).resolve().parent.parent
# esp_app_desc_t sits at 0x20 in an app image (24-byte image header plus one 8-byte segment header); `version` is 32 bytes at +16.
VERSION_AT, VERSION_END = 0x30, 0x50


def leading_json(text):
    """The JSON value a manifest starts with; its `sig` line, if any, follows."""
    return json.JSONDecoder().raw_decode(text)[0]


def check(directory):
    """Refuses when an entry of firmware.json (the top level and every chip's, OTA-17) and its image name different
    versions: a panel compares the two each minute and would download that image forever. Shares no code with
    imagefacts.py, which wrote both. @req OTA-3 @req PLG-5"""
    manifest = leading_json((directory / "firmware.json").read_text())
    for entry in [manifest, *manifest.get("chips", {}).values()]:
        image = (directory / entry["url"]).read_bytes()[VERSION_AT:VERSION_END].split(b"\0")[0].decode()
        print(f"{entry['url']} says {image!r}; firmware.json says {entry['version']!r}")
        if image != entry["version"]:
            raise SystemExit("refused: the manifest and the image it points at name different versions.")


def set_id(image):
    """The set id composed into `image`, read out of the binary rather than repeated from the panel job."""
    facts = imagefacts.image_facts(image)
    imagefacts.refuse_uncomposed(facts)
    return facts["set_id"]


def virtual_panel(old, new, manifest, bundles):
    """The version of the one virtual-panel bundle, published into `new` beside what `old` held; refused when it is
    not the version `manifest` names, since HA would then fetch it for no panel. @req WEB-18"""
    if len(bundles) != 1 or not bundles[0].is_file():
        raise SystemExit(f"refused: os-e2e's virtual-panel artefact should hold one tarball, not {bundles}")
    with tarfile.open(bundles[0]) as archive:
        version = json.load(archive.extractfile("bundle.json"))["fw"]
    if version != leading_json(manifest.read_text())["version"]:
        raise SystemExit(f"refused: the virtual panel is {version}, {manifest} is not; HA would fetch it for no panel")
    if old.is_dir():
        shutil.copytree(old, new)
    named = {leading_json(path.read_text()).get("version") for path in new.parent.parent.rglob("firmware.json")} - {None}
    pins = set(json.loads((ROOT / "tools" / "websim" / "pins.json").read_text()))
    return mklib.publish(bundles[0], new, version, "virtual-panel.tgz", pins, strict=False, named=named)


def channels(old, new):
    """The set ids whose channel (sets/<id>/, and the images its manifests name) `new` took from `old` as served, bytes unchanged: a panel
    pinned to one (`ota/url`, the plugin manager's `follow`) keeps an answer once its set is no longer built. @req OTA-18"""
    kept = []
    for directory in sorted(path for path in (old / "sets").glob("*") if path.is_dir() and not (new / "sets" / path.name).exists()):
        images = set()
        for manifest in directory.rglob("firmware.json"):
            named = leading_json(manifest.read_text())
            for entry in [named, *named.get("chips", {}).values()]:
                for url in {entry["url"], *(image["url"] for image in entry.get("images", []))}:
                    images.add((manifest.parent / url).resolve())
        for image in sorted(images):
            if not image.is_file() or not image.is_relative_to(old.resolve()):
                raise SystemExit(f"refused: the served channel {directory.name} names {image.name}, which its store does not hold")
            target = new / image.relative_to(old.resolve())
            if target.exists() and target.read_bytes() != image.read_bytes():
                raise SystemExit(f"refused: this build has other bytes at {target.relative_to(new)}, which the served channel {directory.name} names")
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(image, target)
        shutil.copytree(directory, new / "sets" / directory.name)
        kept.append(directory.name)
    return kept


def main(arguments):
    if arguments[:1] == ["check"] and len(arguments) == 2:
        check(Path(arguments[1]))
    elif arguments[:1] == ["set-id"] and len(arguments) == 2:
        print(set_id(Path(arguments[1])))
    elif arguments[:1] == ["virtual-panel"] and len(arguments) >= 4:
        print(virtual_panel(*map(Path, arguments[1:4]), [Path(bundle) for bundle in arguments[4:]]))
    elif arguments[:1] == ["channels"] and len(arguments) == 3:
        print("store channels brought forward:", " ".join(channels(Path(arguments[1]), Path(arguments[2]))) or "none")
    else:
        print(__doc__)
        return 0 if arguments[:1] in (["--help"], ["-h"]) else 2
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
