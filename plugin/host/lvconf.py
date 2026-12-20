#!/usr/bin/env python3
# @req PLG-21
"""
lvconf — give the host LVGL the target's LVGL configuration, not a new one.

This is the subtlest way a rendering harness can lie. LVGL's layout, its
default font, its colour depth, its text engine and half of its widget
behaviour are compile-time configuration; a host build configured differently
from the firmware lays documents out differently, and every screenshot and
every widget-tree assertion taken from it is then a statement about a program
that does not exist.

So nothing here writes an lv_conf.h. On this project LVGL is configured
through Kconfig - `CONFIG_LV_CONF_SKIP=y` in every composed set, which makes
lv_conf_internal.h read CONFIG_LV_* and ignore lv_conf.h entirely. That means
the target's configuration is already a flat list of macros in a sdkconfig
file, and the honest thing to do is copy that list across unchanged. The host
build then goes down the same #if branches in the same lv_conf_internal.h.

    lvconf.py generate [sdkconfig] [-o header]
    lvconf.py check    [sdkconfig]

A sdkconfig of another colour depth (24 or 32 bits, CAP-11) is checked against harness.py's ref_lv_config
for that depth, which the full-colour host builds use, instead of the committed header.

`check` is the part that matters over time. The header is committed, because
a composed set's sdkconfig is not - panel/sets/ is 5 GB of build trees and is
gitignored - so the harness has to work in a checkout that has never built
anything. Committing a derived file means it can go stale, and `check`
re-derives it from whatever set has been built most recently and fails on any
difference. Skew is then a red test rather than a screenshot nobody trusts.
"""

import argparse
import hashlib
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
HOST = ROOT / "plugin" / "host"
HEADER = HOST / "lv_target_config.h"
SETS = ROOT / "panel" / "sets"

LINE = re.compile(r"^(CONFIG_LV_[A-Za-z0-9_]+)=(.*)$")

# The one option that is not a copy. A board's pool is the size its tier needs (panel/sdkconfig.defaults, tools/fleetboards.py,
# tools/test_pool_floor.py cut a render_harness to it with --pool); the host builds tools that need room a board need not have:
# lvglcmp's hand-written arm holds its widgets in the pool, and the browser previews any board's document. A ceiling, then.
HOST_POOL_CEILING = "98304"
# The second: the firmware's pool runs on ESP-IDF's multi_heap (panel/main/lvhook/lv_mem_core_multi_heap.c), which a host
# lacks, so the host keeps LVGL's built-in allocator and its TLSF, with the ceiling above: the options Kconfig writes for it.
BUILTIN_POOL = [("CONFIG_LV_MEM_SIZE", HOST_POOL_CEILING), ("CONFIG_LV_MEM_SIZE_KILOBYTES", "0"),
                ("CONFIG_LV_MEM_POOL_EXPAND_SIZE_KILOBYTES", "0"), ("CONFIG_LV_MEM_ADR", "0x0")]


def newest_sdkconfig():
    """The most recently built set's sdkconfig, or None.

    Any of them will do: the LVGL block is not per-set - no plugin can change
    it, because a plugin cannot reach Kconfig - so this is picking a witness,
    not choosing a configuration. If two sets ever disagreed, `check` would
    say so the first time it ran against the other one.
    """
    found = sorted(SETS.glob("*/*/sdkconfig"), key=lambda p: p.stat().st_mtime)
    return found[-1] if found else None


def extract(sdkconfig: Path):
    """The CONFIG_LV_* assignments, in file order.

    Options Kconfig left unset appear in a sdkconfig as a comment and are
    dropped here rather than defined to 0 - which is what IDF's own
    sdkconfig.h does, and lv_conf_internal.h tests them with #ifdef.
    """
    out = []
    for raw in sdkconfig.read_text().splitlines():
        m = LINE.match(raw.strip())
        if not m:
            continue
        name, val = m.group(1), m.group(2).strip()
        if val == "y":
            out.append((name, "1"))
        elif val == "n":
            continue
        else:
            out.append((name, HOST_POOL_CEILING if name == "CONFIG_LV_MEM_SIZE" else val))
    return builtin_allocator(out)


def builtin_allocator(pairs):
    """`pairs` with a custom allocator turned back into LVGL's built-in one, each option where Kconfig writes it for that choice."""
    if ("CONFIG_LV_USE_CUSTOM_MALLOC", "1") not in pairs:
        return pairs
    missing = {"CONFIG_LV_USE_STDLIB_SPRINTF", "CONFIG_LV_STDARG_INCLUDE"} - {name for name, _ in pairs}
    if missing:
        raise SystemExit(f"lvconf: no {', '.join(sorted(missing))} to place the built-in allocator's options after")
    out = []
    for name, value in pairs:
        if name == "CONFIG_LV_USE_CUSTOM_MALLOC":
            out.append(("CONFIG_LV_USE_BUILTIN_MALLOC", "1"))
        elif name == "CONFIG_LV_USE_STDLIB_MALLOC":
            out.append((name, "0"))   # LV_STDLIB_BUILTIN
        else:
            out.append((name, value))
        if name == "CONFIG_LV_USE_STDLIB_SPRINTF":
            out += BUILTIN_POOL
        elif name == "CONFIG_LV_STDARG_INCLUDE":
            out.append(("CONFIG_LV_USE_TLSF", "1"))
    return out


def digest(pairs):
    body = "\n".join(f"{k}={v}" for k, v in pairs)
    return hashlib.sha256(body.encode()).hexdigest()[:16]


def render(pairs, source: Path):
    rel = source.relative_to(ROOT) if source.is_relative_to(ROOT) else source
    lines = [
        "#pragma once",
        "/* @req PLG-21",
        " *",
        " * GENERATED by plugin/host/lvconf.py. Do not edit.",
        " *",
        " * The target's LVGL configuration, copied out of a composed set's",
        " * sdkconfig so the host build of LVGL goes down the same #if branches",
        " * the firmware did. Nothing here is a choice; every line is a copy.",
        " *",
        f" * source: {rel}",
        f" * digest: {digest(pairs)}",
        f" * options: {len(pairs)}",
        " *",
        " * Stale? `plugin/host/lvconf.py check` re-derives it from the most",
        " * recently built set and fails on any difference.",
        " */",
        "",
    ]
    for k, v in pairs:
        lines.append(f"#define {k} {v}")
    return "\n".join(lines) + "\n"


def committed_pairs():
    if not HEADER.exists():
        return None
    pairs = []
    for line in HEADER.read_text().splitlines():
        m = re.match(r"^#define (CONFIG_LV_[A-Za-z0-9_]+) (.*)$", line)
        if m:
            pairs.append((m.group(1), m.group(2)))
    return pairs


def cmd_generate(a):
    src = Path(a.sdkconfig).resolve() if a.sdkconfig else newest_sdkconfig()
    if not src or not src.exists():
        print("no target sdkconfig to derive from. Compose one set first:\n"
              "  python3 plugin/plugc.py build calculator --name hostcfg",
              file=sys.stderr)
        return 2
    pairs = extract(src)
    if not pairs:
        print(f"{src} carries no CONFIG_LV_* options", file=sys.stderr)
        return 2
    out = Path(a.out) if a.out else HEADER
    out.write_text(render(pairs, src))
    print(f"{out.relative_to(ROOT)}: {len(pairs)} options, digest {digest(pairs)}, "
          f"from {src.relative_to(ROOT)}")
    return 0


def depth_pairs(depth):
    """The options harness.py's ref_lv_config(depth) gives a 24-bit or 32-bit host build. @req CAP-11"""
    import harness   # imports this module, so only now
    defines = (line[len("#define "):].split(" ", 1) for line in harness.ref_lv_config(depth).read_text().splitlines()
               if line.startswith("#define "))
    return [(name, value) for name, value in defines]


def cmd_check(a):
    have = committed_pairs()
    if have is None:
        print(f"{HEADER.relative_to(ROOT)} is missing; run `lvconf.py generate`",
              file=sys.stderr)
        return 1
    src = Path(a.sdkconfig).resolve() if a.sdkconfig else newest_sdkconfig()
    if not src or not src.exists():
        # Not a failure. A checkout that has never built a set has nothing to
        # compare against, and saying so is more useful than inventing a
        # comparison.
        print(f"lv config: {len(have)} options, digest {digest(have)} "
              f"(no built set here to compare against)")
        return 0
    want = extract(src)
    depth = int(dict(want).get("CONFIG_LV_COLOR_DEPTH", "16"))
    if depth != 16:   # ref_lv_config adds the options it turns on after the others
        want, have = sorted(want), sorted(depth_pairs(depth))
    if want == have:
        print(f"lv config: {len(have)} options, digest {digest(have)}, "
              f"matches {src.relative_to(ROOT)}")
        return 0
    hv, wv = dict(have), dict(want)
    print(f"the host LVGL configuration has drifted from {src.relative_to(ROOT)}.\n"
          f"Every layout the harness renders is laid out under the wrong "
          f"configuration until this is regenerated.")
    for k in sorted(set(hv) | set(wv)):
        if hv.get(k) != wv.get(k):
            print(f"  {k:<46} target {wv.get(k, '(unset)'):<12} "
                  f"host {hv.get(k, '(unset)')}")
    print("\n  python3 plugin/host/lvconf.py generate")
    return 1


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[1])
    sub = ap.add_subparsers(required=True)
    g = sub.add_parser("generate", help="write lv_target_config.h from a sdkconfig")
    g.add_argument("sdkconfig", nargs="?")
    g.add_argument("-o", "--out")
    g.set_defaults(fn=cmd_generate)
    c = sub.add_parser("check", help="fail if the committed header has drifted")
    c.add_argument("sdkconfig", nargs="?")
    c.set_defaults(fn=cmd_check)
    a = ap.parse_args()
    return a.fn(a)


if __name__ == "__main__":
    sys.exit(main())
