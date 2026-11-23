#!/usr/bin/env python3
"""grey_blend_check - every image CI ships keeps LVGL's L8 blend path, because e-paper is supported and draws through it.

    grey_blend_check.py config               each shipped class's sdkconfig fragments leave CONFIG_LV_DRAW_SW_SUPPORT_L8 on
    grey_blend_check.py link --built FILE    each built image's panel.map links LVGL's two L8 blenders, whatever the config says
    grey_blend_check.py selftest             break each rule on a made-up class and map and expect a refusal

Only the small test image (display-fleet#4389, the smallest working build) may leave L8 out. No chip image of it exists, so
EXCEPTIONS names the classes that do, each with a reason; adding one needs a reason the owner's ruling allows. @req CAP-12
"""
import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
from imagebudget import Refused, built_targets  # noqa: E402  (tools/ is on the path: this file lives there)
from lvglcensus import SETS, map_sections  # noqa: E402

sys.path.insert(0, str(ROOT / "plugin"))
import plugc  # noqa: E402

OPTION = "CONFIG_LV_DRAW_SW_SUPPORT_L8"
BLENDERS = ("lv_draw_sw_blend_color_to_l8", "lv_draw_sw_blend_image_to_l8")
EXCEPTIONS = {"esp32c3-4mb": "no PSRAM, and panel_display.c allocates the e-paper frame there, so this class never draws L8"}
WHY = ("e-paper is supported: a shipped image keeps the L8 blend path and only the small test image (display-fleet#4389) "
       "may drop it (CAP-12; the owner's ruling, display-fleet PR 4414 closed on it)")


def shipped_classes():
    """{class: targets.json record} of every image CI builds for release: a target that publishes."""
    return {name: record for name, record in plugc.targets().items() if record.get("publish")}


def option_in(texts):
    """True or False by the last fragment that sets the option; LVGL's Kconfig default (on) if none does."""
    value = True
    for text in texts:
        for line in text.splitlines():
            if line.startswith(OPTION + "="):
                value = line.split("=", 1)[1].strip() != "n"
            elif line.strip() == f"# {OPTION} is not set":
                value = False
    return value


def fragments_of(record):
    """The fragment files plugc hands a class's PSRAM-tier build, in its order."""
    chosen = plugc.sdk_selection(record, {}, "")[3] + plugc.extra_fragments(record, {}, None)
    return [ROOT / "panel" / name for name in chosen if (ROOT / "panel" / name).exists()]


def config_failures(classes, read_fragments):
    return [f"{name}: its sdkconfig fragments turn {OPTION} off. {WHY}" for name, record in classes.items()
            if name not in EXCEPTIONS and not option_in(read_fragments(record))]


def link_failures(target, map_text):
    linked, _ = map_sections(map_text)
    names = {section for sections in linked.values() for section in sections}
    return [f"{target}: panel.map links no {blender}. {WHY}" for blender in BLENDERS
            if not any(re.fullmatch(rf"\.text\.{blender}", name) for name in names)]


def command_link(arguments):
    failures = []
    for target in built_targets(arguments.built):
        if target in EXCEPTIONS:
            continue
        map_file = SETS / target / "ship" / "build" / "panel.map"
        if not map_file.is_file():
            raise Refused(f"{map_file} is missing: the image was not linked there")
        failures += link_failures(target, map_file.read_text(errors="replace"))
    report(failures, "every built image links the L8 blenders")
    return 1 if failures else 0


def report(failures, success):
    print("\n".join(f"FAIL  {line}" for line in failures) or f"ok: {success}")


def made_up_map(blenders):
    entries = "".join(f" .text.{name}\n                0x42000000   0x100 esp-idf/lvgl__lvgl/liblvgl__lvgl.a(lv_draw_sw_blend_to_l8.c.obj)\n"
                      for name in blenders)
    return "Linker script and memory map\n\n.flash.text     0x42000000   0x2000\n" + entries


def command_selftest(_arguments):
    def read(texts):
        return lambda record: texts[record["name"]]
    classes = {name: {"name": name} for name in ("on", "off", "unset", "last")}
    texts = {"on": [f"{OPTION}=y"], "off": [f"{OPTION}=n"], "unset": [f"# {OPTION} is not set"],
             "last": [f"{OPTION}=n", "", f"{OPTION}=y"]}
    refused = config_failures(classes, read(texts))
    checks = [("config refuses off and unset, accepts on and a later y", [line.split(":")[0] for line in refused] == ["off", "unset"]),
              ("config sees the real fragments of a class that is off", not option_in([fragment.read_text() for fragment in fragments_of(plugc.targets()["esp32c3-4mb"])])),
              ("link accepts both blenders", not link_failures("x", made_up_map(BLENDERS))),
              ("link refuses a map without one", len(link_failures("x", made_up_map(BLENDERS[:1]))) == 1),
              ("link refuses a map without either", len(link_failures("x", made_up_map(()))) == 2),
              ("the failure says e-paper is supported", all("e-paper is supported" in line for line in refused))]
    for name, ok in checks:
        print(("ok    " if ok else "FAIL  ") + name)
    return 0 if all(ok for _, ok in checks) else 1


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("config")
    commands.add_parser("link").add_argument("--built", required=True, help="a file naming each image CI built, one per line")
    commands.add_parser("selftest")
    arguments = parser.parse_args(argv)
    if arguments.command == "config":
        failures = config_failures(shipped_classes(), lambda record: [path.read_text() for path in fragments_of(record)])
        report(failures, f"{len(shipped_classes()) - len(EXCEPTIONS)} shipped classes keep {OPTION}")
        return 1 if failures else 0
    try:
        return {"link": command_link, "selftest": command_selftest}[arguments.command](arguments)
    except Refused as why:
        print(f"REFUSED  {why}")
        return 2


if __name__ == "__main__":
    sys.exit(main())
