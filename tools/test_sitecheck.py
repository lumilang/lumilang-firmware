#!/usr/bin/env python3
"""tools/sitecheck.py passes a complete stand-in site and names each thing removed or broken in a copy of it,
each way of loading a script from another origin and each shape of a second install page among them.

    python3 tools/test_sitecheck.py

@req WEB-16
@req WEB-36
@req SEC-34
"""
import json
import shutil
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import mksite  # noqa: E402
import sitecheck  # noqa: E402

HIDDEN = mksite.SLUG
PANEL_FILES = {"0x0": "bootloader/bootloader.bin", "0x8000": "partition_table/partition-table.bin",
               "0xf000": "ota_data_initial.bin", "0x20000": "panel.bin"}
failures = []


def image(magic_at=0, size=sitecheck.MINIMUM_APP_BYTES):
    body = bytearray(b"\xff" * (magic_at + size))
    body[magic_at] = sitecheck.IMAGE_MAGIC
    return bytes(body)


def write(root, relative, body):
    path = root / relative
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(body if isinstance(body, bytes) else body.encode())


def panel_build(root, target):
    folder = f"{HIDDEN}/firmware/panel-{target}"
    write(root, f"{folder}/flasher_args.json", json.dumps({"flash_files": PANEL_FILES}))
    contents = {"bootloader/bootloader.bin": image(size=4096),
                "partition_table/partition-table.bin": b"\xaa\x50" + b"\xff" * 3070,
                "ota_data_initial.bin": b"\xff" * 8192, "panel.bin": image()}
    for relative, body in contents.items():
        write(root, f"{folder}/{relative}", body)
    return {"chipFamily": "ESP32-S3", "parts": [{"path": f"firmware/panel-{target}/{relative}", "offset": int(offset, 16)}
                                                for offset, relative in PANEL_FILES.items()]}


def page(manifest):
    data = json.dumps({"installable": ["board"], "boards": [{"id": "board", "status": "ready", "manifest": manifest}]})
    return f'<html><script>window.FLEET = {data};</script></html>'


def complete_site(root):
    """The smallest tree holding everything sitecheck expects."""
    probes = [{"chipFamily": mksite.CHIP_FAMILY[target], "parts": [{"path": f"firmware/probe-{target}.bin", "offset": 0}]}
              for target in sitecheck.PROBE_TARGETS]
    for target in sitecheck.PROBE_TARGETS:
        write(root, f"{HIDDEN}/firmware/probe-{target}.bin",
              image(sitecheck.MERGED_BOOTLOADER.get(mksite.CHIP_FAMILY[target], 0)))
    for target in sitecheck.probe_classes():
        family = mksite.CHIP_FAMILY[mksite.chip_of(target)]
        probes.append({"chipFamily": family, "class": target, "parts": [{"path": f"firmware/probe-{target}.bin", "offset": 0}]})
        write(root, f"{HIDDEN}/firmware/probe-{target}.bin", image(sitecheck.MERGED_BOOTLOADER.get(family, 0)))
    write(root, f"{HIDDEN}/probe-manifest.json", json.dumps({"builds": probes}))
    builds = {target: panel_build(root, target) for target in (*sitecheck.PANEL_TARGETS, *mksite.class_targets())}
    for name, target in (("panel-manifest.json", "esp32s3"), ("panel-dev-manifest.json", "esp32s3-dev"),
                         ("pick-board.json", "esp32s3")):
        write(root, f"{HIDDEN}/{name}", json.dumps({"builds": [builds[target]]}))
    first = {"chipFamily": "ESP32-S3", "flash": 16, "parts": [part for part in builds["esp32s3"]["parts"] if part["offset"] != 0xf000]
             + [{"path": "firmware/first-esp32s3/otadata.bin", "offset": 0xf000}, {"path": "firmware/first-esp32s3/probe.bin", "offset": 0x320000}]}
    write(root, f"{HIDDEN}/firmware/first-esp32s3/otadata.bin", b"\xff" * 8192)
    write(root, f"{HIDDEN}/firmware/first-esp32s3/probe.bin", image())
    write(root, f"{HIDDEN}/first-manifest.json", json.dumps({"builds": [first]}))   # WEB-39
    shutil.copytree(root / HIDDEN / "firmware" / "panel-esp32s3", root / "install/firmware/panel-esp32s3")
    for tree in (HIDDEN, "install"):
        write(root, f"{tree}/install-board.json", json.dumps({"builds": [builds["esp32s3"]]}))
    write(root, "install/pick-board.json", json.dumps({"builds": [builds["esp32s3"]]}))
    write(root, f"{HIDDEN}/firmware/panel-ota-esp32s3.bin", image())
    write(root, sitecheck.OTA, json.dumps({"url": "panel-ota-esp32s3.bin", "target": "esp32s3", "chips": {
        "esp32p4": {"url": "panel-ota-esp32s3.bin"}, "esp32p4-rev3": {"url": "panel-ota-esp32s3.bin"}}}))
    write(root, "index.html", "<html></html>")
    write(root, "robots.txt", "User-agent: *\n")
    install_page = page("pick-board.json").replace("</html>", '<script type="module" src="board-import/src/index.js"></script>'
                                                   "<script>const loader = new esptool.ESPLoader({});</script></html>")
    for tree in (HIDDEN, "install"):
        write(root, f"{tree}/index.html", install_page)
        write(root, f"{tree}/board-import/src/index.js", 'export * from "./parse.js";\n')
        write(root, f"{tree}/board-import/src/parse.js", "export const parse = 1;\n")
        write(root, f"{tree}/third-party/esptool-js/bundle.js", "export class ESPLoader {}\n")
    write(root, "store/index.html", "<p>ESPLoader is a flasher.</p><script>navigator.serial.requestPort(); send('follow ' + address)</script>")   # the plugin store installs no board
    write(root, f"{HIDDEN}/sim/index.html", '<script src="sim.js"></script>')
    write(root, f"{HIDDEN}/sim/sim.js", "")
    write(root, f"{HIDDEN}/sim/render.wasm", b"\0asm")
    write(root, f"{HIDDEN}/docs/index.html", '<link relative="stylesheet" href="./assets/site.css">')
    write(root, f"{HIDDEN}/docs/assets/site.css", "")
    write(root, "boards/index.json", '["board"]')
    write(root, "boards/index.html", '<a href="board/">Board</a>')
    write(root, "boards/board/index.html", '<html><a href="../../install/?board=board">Install</a></html>')
    write(root, "support/expired/index.html", '<a href="../../boards/">Boards</a>')


def remove(relative):
    return lambda root: (root / relative).unlink()


def rewrite(relative, old, new):
    return lambda root: (root / relative).write_text((root / relative).read_text().replace(old, new))


def adds(relative, markup):
    return rewrite(relative, "</html>", markup + "</html>")


FOREIGN = "https://scripts.invalid/x.js"
SECOND_PAGE = "a second page that installs boards"
FOREIGN_NAMED = "loads a script from another origin"


def shrink(relative, size):
    return lambda root: (root / relative).write_bytes((root / relative).read_bytes()[:size])


BREAKS = {
    "a page": (remove("install/index.html"), "install/index.html is missing"),
    "the simulator's module": (remove(f"{HIDDEN}/sim/render.wasm"), "sim/render.wasm is missing"),
    "a probe chip": (remove(f"{HIDDEN}/firmware/probe-esp32c3.bin"), "probe-esp32c3.bin at 0x0 is missing"),
    "a first-flash probe": (remove(f"{HIDDEN}/firmware/first-esp32s3/probe.bin"), "probe.bin at 0x320000 is missing"),
    "a probe offer": (rewrite(f"{HIDDEN}/probe-manifest.json", '"ESP32-P4"', '"ESP32-X"'), "no probe for esp32p4"),
    "a revision class's probe": (rewrite(f"{HIDDEN}/probe-manifest.json", '"esp32p4-rev3"', '"esp32p4-rev9"'), "no probe for esp32p4-rev3"),
    "a class image": (remove(f"{HIDDEN}/firmware/panel-esp32c3-4mb/flasher_args.json"), "no panel image for esp32c3-4mb"),
    "a part of a public copy": (remove("install/firmware/panel-esp32s3/panel.bin"), "install/firmware/panel-esp32s3/panel.bin"),
    "a moved offset": (rewrite(f"{HIDDEN}/panel-manifest.json", '"offset": 131072', '"offset": 135168'),
                       "are not cvsfl/firmware/panel-esp32s3/flasher_args.json's"),
    "a truncated app": (shrink(f"{HIDDEN}/firmware/panel-esp32s3/panel.bin", 1000), "under 65536"),
    "a merged image without its bootloader": (shrink(f"{HIDDEN}/firmware/probe-esp32.bin", 0x800), "no ESP image at 0x1000"),
    "a manifest an installable id implies": (remove("install/install-board.json"), "install/install-board.json is missing"),
    "a manifest a board names": (remove(f"{HIDDEN}/pick-board.json"), "pick-board.json is missing"),
    "an unparsable manifest": (rewrite(f"{HIDDEN}/panel-dev-manifest.json", "{", "["), "does not parse"),
    "a module a script imports": (remove(f"{HIDDEN}/board-import/src/parse.js"), "board-import/src/parse.js is missing"),
    "a stylesheet": (remove(f"{HIDDEN}/docs/assets/site.css"), "docs/assets/site.css is missing"),
    "the OTA image": (remove(f"{HIDDEN}/firmware/panel-ota-esp32s3.bin"), "panel-ota-esp32s3.bin is missing"),
    "a revision class's update": (rewrite(sitecheck.OTA, '"esp32p4-rev3"', '"esp32p4-rev9"'), "offers no update for esp32p4-rev3"),
    "the first chip's update": (rewrite(sitecheck.OTA, '"target": "esp32s3"', '"target": "esp32"'), "offers no update for esp32s3"),
    "a board page": (remove("boards/board/index.html"), "boards/board/index.html is missing"),
    "a board the index does not link": (rewrite("boards/index.html", 'href="board/"', 'href="#"'), "does not link board"),
    "a script tag naming another origin": (adds("boards/board/index.html", f'<script type="module" src="{FOREIGN}"></script>'), FOREIGN_NAMED),
    "a script tag naming a host without a scheme": (adds("install/index.html", '<script src="//scripts.invalid/x.js"></script>'), FOREIGN_NAMED),
    "an import map pointing away": (adds("install/index.html", f'<script type="importmap">{{"imports": {{"yaml": "{FOREIGN}"}}}}</script>'), FOREIGN_NAMED),
    "a preloaded module from away": (adds("install/index.html", f'<link rel="modulepreload" href="{FOREIGN}">'), FOREIGN_NAMED),
    "an inline module importing from away": (adds("install/index.html", f'<script type="module">import * as tool from "{FOREIGN}";</script>'), FOREIGN_NAMED),
    "a published module importing from away": (rewrite(f"{HIDDEN}/board-import/src/parse.js", "export", f'import("{FOREIGN}");export'), FOREIGN_NAMED),
    "a second install page beside the first": (lambda root: write(root, "install/ha/index.html", "<script>navigator.serial.requestPort(); send('setup ' + line)</script>"), SECOND_PAGE),
    "a copy of the install page that changed": (adds(f"{HIDDEN}/index.html", "<p>One more card</p>"), SECOND_PAGE),
    "a second page on the installer element": (lambda root: write(root, "owner.html", "<esp-web-install-button></esp-web-install-button>"), SECOND_PAGE),
    "a second page's own script": (lambda root: write(root, "install/owner.js", "const loader = new esptool.ESPLoader({});"), SECOND_PAGE),
    "a second page reading the flash manifests": (lambda root: write(root, "start.html", "<script>fetch('install/first-manifest.json')</script>"), SECOND_PAGE),
    "a page no list names": (lambda root: write(root, f"{HIDDEN}/sim/extra.html", f'<script src="{FOREIGN}"></script>'), FOREIGN_NAMED),
}


def main():
    with tempfile.TemporaryDirectory() as scratch:
        complete = Path(scratch) / "complete"
        complete_site(complete)
        found = sitecheck.check(str(complete))
        print(f"  {'ok  ' if not found else 'FAIL'}  a complete site passes" + (f": {found}" if found else ""))
        failures.extend(found)
        for name, (damage, expected) in BREAKS.items():
            broken = Path(scratch) / "broken"
            shutil.copytree(complete, broken)
            damage(broken)
            found = sitecheck.check(str(broken))
            caught = any(expected in problem for problem in found)
            print(f"  {'ok  ' if caught else 'FAIL'}  {name} is named" + ("" if caught else f": {found}"))
            if not caught:
                failures.append(name)
            shutil.rmtree(broken)
    print(f"FAILED: {len(failures)}" if failures else "ok - every break is named")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
