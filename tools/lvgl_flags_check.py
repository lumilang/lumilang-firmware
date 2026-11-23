#!/usr/bin/env python3
"""lvgl_flags_check - every LVGL capability flag of the build files has an entry in panel/BUILD-FLAGS.md, and every entry a flag. @req UI-180

    python3 tools/lvgl_flags_check.py check      exit 1 on a flag without an entry, an entry without a flag, a flag the build files disagree on
    python3 tools/lvgl_flags_check.py flags      the flags and profiles the build files define

The flags are the `PANEL_LVGL_*` symbols of panel/main/Kconfig.projbuild; panel/main/CMakeLists.txt maps each to its LVGL guard
(PANEL_LVGL_CAPABILITIES) and each profile is a panel/sdkconfig.lvgl-<name> fragment. The document has one `## PANEL_LVGL_<FLAG>`
section per flag and one `## Profile <name>` per profile; a section whose `Status` field says `planned` names a flag no build file
defines yet and must not be one.
"""
import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DOCUMENT = ROOT / "panel" / "BUILD-FLAGS.md"
FIELDS = ("Keeps", "Default", "Off in", "Needed by", "Costs", "Held by", "Requirement", "Status")


def build_files(root=ROOT):
    """(flags in Kconfig, flags CMake maps, {profile: flags it turns off}) from the build files."""
    kconfig = set(re.findall(r"^config PANEL_LVGL_(\w+)", (root / "panel/main/Kconfig.projbuild").read_text(), re.M))
    mapped = {pair.split(":")[0] for pair in re.search(r"set\(PANEL_LVGL_CAPABILITIES ([^)]+)\)", (root / "panel/main/CMakeLists.txt").read_text()).group(1).split()}
    profiles = {"default": set()}
    for fragment in sorted((root / "panel").glob("sdkconfig.lvgl-*")):
        profiles[fragment.name[len("sdkconfig.lvgl-"):]] = set(re.findall(r"^CONFIG_PANEL_LVGL_(\w+)=", fragment.read_text(), re.M))
    return kconfig, mapped, profiles


def entries(text):
    """{heading: {field: value}} of the document: a `- **Field:** value` line belongs to the `## heading` above it."""
    found, heading = {}, None
    for line in text.splitlines():
        if line.startswith("## "):
            heading = found.setdefault(line[3:].strip(), {})
        elif heading is not None and (field := re.match(r"- \*\*([^:*]+):\*\*\s*(.*)", line)):
            heading[field.group(1)] = field.group(2)
    return found


def build_file_problems(kconfig, mapped, profiles):
    found = [f"PANEL_LVGL_{flag} is in Kconfig.projbuild and not in CMakeLists.txt's PANEL_LVGL_CAPABILITIES" for flag in sorted(kconfig - mapped)]
    found += [f"PANEL_LVGL_{flag} is in CMakeLists.txt's PANEL_LVGL_CAPABILITIES and not in Kconfig.projbuild" for flag in sorted(mapped - kconfig)]
    for name, off in profiles.items():
        found += [f"profile {name} turns off PANEL_LVGL_{flag}, which is no flag" for flag in sorted(off - kconfig)]
    return found


def entry_problems(heading, fields, kconfig):
    """What is wrong with one `## PANEL_LVGL_<FLAG>` section: planned and a flag, a flag-less section that is not planned, a missing field."""
    planned = fields.get("Status", "").startswith("planned")
    is_flag = heading[len("PANEL_LVGL_"):] in kconfig
    if planned and is_flag:
        return [f"{heading} is marked planned in panel/BUILD-FLAGS.md and is a flag"]
    if not planned and not is_flag:
        return [f"panel/BUILD-FLAGS.md describes {heading}, which is no flag (mark it `Status: planned` if it is meant to be one)"]
    needed = ("Keeps", "Needed by", "Requirement", "Status") if planned else FIELDS[:-1]
    return [f"{heading} has no `{field}` field" for field in needed if not fields.get(field)]


def flag_problems(flag, sections, profiles):
    """What is wrong with a flag's section: absent, or its `Off in` field differing from the profile fragments."""
    heading = f"PANEL_LVGL_{flag}"
    if heading not in sections:
        return [f"{heading} has no entry in panel/BUILD-FLAGS.md"]
    listed = {name.strip("`. ") for name in sections[heading].get("Off in", "").split(",")} - {"none", ""}
    turned = {name for name, off in profiles.items() if flag in off}
    if listed == turned:
        return []
    return [f"{heading}: `Off in` lists {sorted(listed) or 'none'}, the profile fragments turn it off in {sorted(turned) or 'none'}"]


def problems(root=ROOT, document=None):
    kconfig, mapped, profiles = build_files(root)
    sections = entries(document if document is not None else (root / "panel/BUILD-FLAGS.md").read_text())
    found = build_file_problems(kconfig, mapped, profiles)
    for flag in sorted(kconfig):
        found += flag_problems(flag, sections, profiles)
    for heading, fields in sections.items():
        if heading.startswith("PANEL_LVGL_"):
            found += entry_problems(heading, fields, kconfig)
        elif heading.startswith("Profile ") and heading[len("Profile "):] not in profiles:
            found.append(f"panel/BUILD-FLAGS.md describes {heading}, which has no panel/sdkconfig.lvgl-<name> fragment")
    found += [f"profile {name} has no `## Profile {name}` entry in panel/BUILD-FLAGS.md" for name in profiles if f"Profile {name}" not in sections]
    return found


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("command", choices=("check", "flags"))
    arguments = parser.parse_args(argv)
    if arguments.command == "flags":
        kconfig, _, profiles = build_files()
        print("flags:", *(f"PANEL_LVGL_{flag}" for flag in sorted(kconfig)))
        print("profiles:", *(f"{name} (off: {', '.join(sorted(off)) or 'none'})" for name, off in profiles.items()), sep="\n  ")
        return 0
    found = problems()
    for line in found:
        print(f"lvgl_flags_check: {line}", file=sys.stderr)
    print(f"lvgl_flags_check: {'FAIL, ' + str(len(found)) + ' problem(s)' if found else 'ok'}")
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main())
