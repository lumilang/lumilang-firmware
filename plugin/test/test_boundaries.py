#!/usr/bin/env python3
# @req PLG-2
"""
Checks that the plugin boundary is still where the design says it is.

An architecture that is only written down is an intention. These are the four
statements plugin/DESIGN.md makes that would rot silently, each turned into
something that fails:

  1. The plugin contract is four entry points. Growing it is allowed; growing
     it by accident is not, so the expected number lives here and a fifth entry
     point costs an edit to this file and therefore an admission in a diff.

  2. The core contains no plugin names. No #ifdef, no hand-kept list, no switch
     on an id. The generated table is the one place a plugin name appears in a
     build and no person writes it.

  3. A plugin includes the contract header and the headers of the capabilities
     its manifest declares. Not another plugin's headers, not the core's
     internals. An undeclared include is a dependency nothing can resolve and
     nothing can refuse.

  4. A capability publishes exactly the functions its manifest lists. A
     capability that quietly re-exports a library's whole API is not a boundary,
     it is a hole with a name on it.

  5. The host harness's double of a capability is the same width as the real
     one. plugin/host/ lets a plugin be tested on a developer's machine
     against stand-in capabilities, and a double that offers a function the
     capability does not - or is missing one it does - is a harness that
     proves a plugin works against an API that will not be there. That is
     worse than no harness, because it is green.

     A double may instead declare that it *is* the capability:

         @double-uses-real plugin/caps/cap_control/cap_control.c

     which is available when a capability is pure logic with the platform at
     the leaf, and is checked differently - the real file has to define the
     surface, and the double must not redefine any of it. Where that is
     possible there is no fidelity risk at all, because there is nothing to
     keep in step. (PLG-21)

Runs on a host in milliseconds. No toolchain, no device.
"""

import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
CAPS = ROOT / "plugin" / "caps"
PLUGINS = ROOT / "plugin" / "plugins"
CORE = [ROOT / "panel" / "main",
        ROOT / "panel" / "components" / "plug"]
FAKES = ROOT / "plugin" / "host" / "fakes"
CONTRACT = ROOT / "panel" / "components" / "plug" / "include" / "plug.h"

# The size of the integration surface. Changing this number is the point of it
# existing: it cannot be done without saying so here.
EXPECTED_ENTRY_POINTS = 5

INCLUDE = re.compile(r'^\s*#\s*include\s+"([^"]+)"', re.M)
# A function *definition* at the top level of a .c file: a return type, a
# name, a parameter list that may run over several lines, and an opening
# brace. Anything indented is inside a function and anything `static` is not
# part of a surface, which is the whole distinction being drawn here.
DEFN = re.compile(r'^(?!\s*static\b)(?!\s*typedef\b)'
                  r'[A-Za-z_][A-Za-z0-9_ \*]*?\b([a-z_][A-Za-z0-9_]*)\s*'
                  r'\([^;{]*\)\s*\{', re.M)
FUNC = re.compile(r'^\s*(?:const\s+)?[A-Za-z_][A-Za-z0-9_ \*]*?'
                  r'\b([a-z_][a-z0-9_]*)\s*\(', re.M)


def manifests(pattern, where):
    return [(f.parent, json.loads(f.read_text())) for f in sorted(where.glob(pattern))]


def contract_entry_points(text):
    """Function-pointer members of plug_api_t."""
    body = text.split("} plug_api_t;")[0].split("typedef struct {")[-1]
    return re.findall(r"\(\s*\*\s*([a-z_]+)\s*\)", body)


def check_contract(fail):
    text = CONTRACT.read_text()
    names = contract_entry_points(text)
    declared = re.search(r"#define\s+PLUG_API_ENTRY_POINTS\s+(\d+)", text)
    if not declared:
        fail("plug.h no longer declares PLUG_API_ENTRY_POINTS")
        return
    n, d = len(names), int(declared.group(1))
    if n != EXPECTED_ENTRY_POINTS or d != EXPECTED_ENTRY_POINTS:
        fail(f"the plugin contract has {n} entry points ({', '.join(names)}) and "
             f"declares {d}; this test expects {EXPECTED_ENTRY_POINTS}. If the "
             f"surface really should grow, change the number here and say why "
             f"in the commit.")
    else:
        print(f"contract: {n} entry points ({', '.join(names)})")


def check_core_has_no_plugin_names(fail):
    words = set()
    for _, p in manifests("*/plugin.json", PLUGINS):
        words |= {p["id"], p["component"], p["symbol"]}
        words |= {p["id"].replace("-", "_")}
    hits = 0
    for d in CORE:
        for f in sorted(d.rglob("*")):
            if f.suffix not in (".c", ".h") or not f.is_file():
                continue
            text = f.read_text()
            for w in sorted(words):
                if re.search(r"\b" + re.escape(w) + r"\b", text):
                    fail(f"{f.relative_to(ROOT)} names the plugin '{w}'. The core "
                         f"walks a generated table; it does not know what is in it.")
                    hits += 1
    if not hits:
        print(f"core: no plugin identifier in {sum(1 for d in CORE for _ in d.rglob('*.c'))}"
              f" core sources ({len(words)} identifiers checked)")


def owned_headers():
    """Every header in the tree that belongs to somebody, and to whom."""
    owner = {}
    for d, p in manifests("*/plugin.json", PLUGINS):
        for h in (d / "include").glob("*.h"):
            owner[h.name] = ("plugin", p["id"])
    for d, c in manifests("*/capability.json", CAPS):
        owner[c["header"]] = ("capability", c["name"])
    for d in CORE:
        for h in d.rglob("*.h"):
            owner.setdefault(h.name, ("core", h.name))
    return owner


def check_plugin_includes(fail):
    owner = owned_headers()
    ok = 0
    for d, p in manifests("*/plugin.json", PLUGINS):
        allowed = {"plug.h"}
        allowed |= {h.name for h in (d / "include").glob("*.h")}
        for need in p.get("requires", []):
            for _, c in manifests("*/capability.json", CAPS):
                if c["name"] == need["cap"]:
                    allowed.add(c["header"])
            for _, q in manifests("*/plugin.json", PLUGINS):
                for prov in q.get("provides", []):
                    if prov["cap"] == need["cap"]:
                        allowed.add(prov["header"])
        for src in sorted(d.glob("*.c")):
            for inc in INCLUDE.findall(src.read_text()):
                name = Path(inc).name
                if name in allowed or name not in owner:
                    continue
                kind, who = owner[name]
                fail(f"{src.relative_to(ROOT)} includes {name}, which belongs to "
                     f"{kind} '{who}'. {p['id']} did not declare it, so nothing "
                     f"resolved it and nothing could have refused it.")
            ok += 1
    print(f"includes: {ok} plugin source(s) reach only what their manifest declares")


def check_capability_surface(fail):
    for d, c in manifests("*/capability.json", CAPS):
        hdr = d / "include" / c["header"]
        text = re.sub(r"/\*.*?\*/", "", hdr.read_text(), flags=re.S)
        text = re.sub(r"^\s*(typedef|#).*$", "", text, flags=re.M)
        found = {m for m in FUNC.findall(text)}
        want = set(c["exposes"])
        extra, gone = found - want, want - found
        if extra:
            fail(f"{c['name']} publishes {sorted(extra)} that capability.json does "
                 f"not list. A capability's surface is the thing plugins are "
                 f"allowed to depend on; widen it deliberately or not at all.")
        if gone:
            fail(f"{c['name']} lists {sorted(gone)} in capability.json but the "
                 f"header does not declare them.")
    widths = {c["name"]: len(c["exposes"]) for _, c in manifests("*/capability.json", CAPS)}
    print("capabilities: " + ", ".join(f"{k} exposes {v}" for k, v in sorted(widths.items())))


def strip_c(text):
    """Comments and string literals gone, so neither can look like code."""
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    text = re.sub(r"//[^\n]*", "", text)
    return re.sub(r'"(?:[^"\\\n]|\\.)*"', '""', text)


USES_REAL = re.compile(r"@double-uses-real\s+(\S+)")


def check_host_fakes(fail):
    """Statement 5: every capability has a host double exactly its own width.

    Two directions, and both have bitten harnesses elsewhere. A fake that has
    grown a function lets a plugin be written against something the device
    does not offer, and it links here and fails there. A fake that has lost
    one means the capability grew and nothing on the host noticed, so the new
    function is untested by construction until somebody trips over it.

    Helpers are allowed and are named for it: anything beginning with `fake_`
    is the test-facing side (`fake_https_reply`, `fake_tcp_listen`) and is not
    part of the capability's surface. Everything else in the file has to be in
    `exposes` or be static.
    """
    if not FAKES.exists():
        fail(f"plugin/host/fakes/ is missing. PLG-21's harness stands in for "
             f"every capability a plugin can reach; without it there is "
             f"nothing to check.")
        return
    widths = []
    for d, c in manifests("*/capability.json", CAPS):
        src = FAKES / f"fake_{c['component']}.c"
        if not src.exists():
            fail(f"capability '{c['name']}' has no host fake. A plugin that "
                 f"needs it cannot be tested off the device, so write "
                 f"{src.relative_to(ROOT)} implementing exactly "
                 f"{sorted(c['exposes'])}.")
            continue
        text = src.read_text()
        if f'#include "{c["header"]}"' not in text:
            fail(f"{src.relative_to(ROOT)} does not include {c['header']}. A "
                 f"double compiled without the real declarations can drift in "
                 f"signature as well as in name, and nothing would say so.")
        want = set(c["exposes"])
        defined = set(DEFN.findall(strip_c(text)))
        surface = {n for n in defined if not n.startswith("fake_")}

        delegates = USES_REAL.findall(text)
        if delegates:
            # The double says it is the capability. Then the real file has to
            # define the whole surface, and the double must define none of it:
            # a partial override is the one shape that would compile, run, and
            # be a different capability from the one on the panel.
            real = ROOT / delegates[0]
            if not real.exists():
                fail(f"the double of '{c['name']}' claims to use {delegates[0]}, "
                     f"which is not in this tree.")
                continue
            if real.parent != d:
                fail(f"the double of '{c['name']}' claims to use "
                     f"{delegates[0]}, which does not belong to that "
                     f"capability. Delegating to somebody else's "
                     f"implementation is not reuse, it is a second capability "
                     f"wearing this one's name.")
                continue
            real_surface = {n for n in DEFN.findall(strip_c(real.read_text()))}
            gone = want - real_surface
            if gone:
                fail(f"'{c['name']}' delegates to {delegates[0]}, which does "
                     f"not define {sorted(gone)}.")
            shadow = surface & want
            if shadow:
                fail(f"the double of '{c['name']}' redefines {sorted(shadow)} "
                     f"as well as delegating to {delegates[0]}. Half a "
                     f"delegation is a capability that behaves like the real "
                     f"one everywhere except where somebody quietly changed "
                     f"it.")
            widths.append((c["name"], len(want), "is"))
            continue

        extra, gone = surface - want, want - surface
        if extra:
            fail(f"the double of '{c['name']}' defines {sorted(extra)}, which "
                 f"the capability does not publish. A test written against it "
                 f"would pass here and fail on the panel. (Helpers a test "
                 f"drives the double with are named fake_*.)")
        if gone:
            fail(f"the double of '{c['name']}' does not implement "
                 f"{sorted(gone)}. The capability publishes it, so a plugin "
                 f"may call it, and any set that does will not link on the "
                 f"host.")
        # A double that models the capability has to say what it copied, so
        # the next person can check it against the same source rather than
        # against their memory of it.
        if "@mirrors" not in text:
            fail(f"the double of '{c['name']}' models the capability but does "
                 f"not say what it modelled. Add an `@mirrors <file>` block "
                 f"listing the refusals it reproduces — a double whose "
                 f"fidelity is not written down is one nobody can check.")
        widths.append((c["name"], len(surface), "models"))
    if widths:
        print("host doubles: " + ", ".join(
            f"{n} {verb} {w}" for n, w, verb in sorted(widths)))


def check_manifests(fail):
    for d, p in manifests("*/plugin.json", PLUGINS):
        srcs = "".join(f.read_text() for f in d.glob("*.c"))
        if f"plug_api_t {p['symbol']}" not in srcs:
            fail(f"{p['id']} declares symbol {p['symbol']}, which no source in "
                 f"{d.relative_to(ROOT)} defines. The generated table would not link.")
        cmake = (d / "CMakeLists.txt").read_text()
        if "idf_component_register" not in cmake:
            fail(f"{p['id']} is not an IDF component; a plugin that is not "
                 f"separately buildable is a file in the app with extra steps.")
    print(f"manifests: {len(manifests('*/plugin.json', PLUGINS))} plugin(s) well-formed")


def main():
    bad = []

    def fail(msg):
        bad.append(msg)

    check_contract(fail)
    check_core_has_no_plugin_names(fail)
    check_plugin_includes(fail)
    check_capability_surface(fail)
    check_host_fakes(fail)
    check_manifests(fail)

    for msg in bad:
        print("\nFAIL " + msg)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
