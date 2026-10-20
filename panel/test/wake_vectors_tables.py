#!/usr/bin/env python3
"""Write the C tables of panel/test/wake_vectors.json for test_wake_source.c.

    python3 wake_vectors_tables.py wake_vectors.json wake_vectors.inc

Names map to the enums of panel/main/wake_source.h; a number passes through, so a vector can plant an out-of-range value.
@req PWR-9
"""

import json
import sys

MODES = ["active", "display_off", "light", "deep", "hibernate", "power_off_alarm"]
CLASSES = [
    "timer",
    "gpio",
    "touch",
    "control",
    "serial",
    "network",
    "expander",
    "pmic",
    "rtc_alarm",
    "motion",
    "presence",
    "voice",
    "ulp",
    "touch_pad",
]
ACTIONS = [
    "check_in",
    "consume_press",
    "display_on",
    "service_link",
    "hold_awake",
    "power_off",
    "ignore",
]
LEVELS = ["low", "high", "edge"]
PULLS = ["none", "up", "down", "external"]
STATUSES = [
    "ok",
    "registry_full",
    "name",
    "implicit_class",
    "field",
    "action_not_allowed",
    "pin",
    "voice_mode",
    "mode_not_wakeable",
    "pad_not_deep",
    "pad_not_light",
    "level_conflict",
    "pin_claimed",
]
SOURCES_MAX = 9


def number(names, value):
    return value if isinstance(value, int) else names.index(value)


def pad_mask(ranges):
    mask = 0
    for first, last in ranges:
        for pad in range(first, last + 1):
            mask |= 1 << pad
    return mask


def target_text(target):
    masks = ["0"] * len(CLASSES)
    for name, modes in target["class_modes"].items():
        masks[CLASSES.index(name)] = str(sum(1 << MODES.index(mode) for mode in modes))
    return "{ { %s }, 0x%xull, 0x%xull, %s }" % (
        ", ".join(masks),
        pad_mask(target["deep_pads"]),
        pad_mask(target["light_pads"]),
        "true" if target["level_per_pin"] else "false",
    )


def source_text(source):
    mask = sum(1 << MODES.index(mode) for mode in source["modes"])
    return '{ "%s", %d, %d, %d, %d, %d, %d }' % (
        source["id"],
        number(CLASSES, source["class"]),
        mask,
        source["pin"],
        number(LEVELS, source["level"]),
        number(PULLS, source["pull"]),
        ACTIONS.index(source["action"]),
    )


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    with open(sys.argv[1], encoding="utf-8") as handle:
        data = json.load(handle)
    names = list(data["targets"])
    lines = [
        "/* Generated from wake_vectors.json by wake_vectors_tables.py; not committed. */",
        "",
        "enum { SOURCES_MAX = %d };" % SOURCES_MAX,
        "static const wake_target_t VECTOR_TARGETS[] = {",
    ]
    lines += ["    %s,   /* %s */" % (target_text(data["targets"][name]), name) for name in names]
    lines += [
        "};",
        "",
        "typedef struct { const char *name; int target; int count; wake_source_config_t sources[SOURCES_MAX];",
        "                 wake_status_t expect[SOURCES_MAX]; } wake_vector_t;",
        "static const wake_vector_t VECTORS[] = {",
    ]
    for vector in data["vectors"]:
        if len(vector["sources"]) > SOURCES_MAX or len(vector["expect"]) != len(vector["sources"]):
            sys.exit(
                "vector '%s': sources and expect differ or exceed %d"
                % (vector["name"], SOURCES_MAX)
            )
        sources = ", ".join(source_text(source) for source in vector["sources"])
        expect = ", ".join("WAKE_STATUS_%s" % status.upper() for status in vector["expect"])
        for status in vector["expect"]:
            if status not in STATUSES:
                sys.exit("vector '%s': unknown status %s" % (vector["name"], status))
        lines.append(
            '    { "%s", %d, %d, { %s }, { %s } },'
            % (
                vector["name"],
                names.index(vector["target"]),
                len(vector["sources"]),
                sources,
                expect,
            )
        )
    lines.append("};")
    with open(sys.argv[2], "w", encoding="utf-8") as handle:
        handle.write("\n".join(lines) + "\n")


if __name__ == "__main__":
    main()
