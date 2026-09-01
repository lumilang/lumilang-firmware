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

  5. The `sys.` verb namespace belongs to the runtime. A plugin may *handle* a
     system verb the runtime delivers - `sys.back` is the only one today - and
     must declare in its manifest that it does. It may never *emit* one: a
     document that could forge `sys.back` could make the panel navigate on a
     tap, which is the one thing the reserved prefix exists to prevent.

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
CONTRACT = ROOT / "panel" / "components" / "plug" / "include" / "plug.h"

# The size of the integration surface. Changing this number is the point of it
# existing: it cannot be done without saying so here.
EXPECTED_ENTRY_POINTS = 5

INCLUDE = re.compile(r'^\s*#\s*include\s+"([^"]+)"', re.M)
# Any `sys.` string literal, in a source or in a LumiLang document.
SYSVERB = re.compile(r'"(sys\.[a-z0-9_.]*)"')
# What plug.h says the runtime delivers to a plugin. Read from the header
# rather than listed here, because two lists of the same verbs is how one of
# them ends up wrong.
PLUGVERB = re.compile(r'#define\s+PLUG_VERB_[A-Z_]+\s+"(sys\.[a-z0-9_.]+)"')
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


def check_system_verbs(fail):
    """The `sys.` namespace is the runtime's, and handling one is declared."""
    delivered = set(PLUGVERB.findall(CONTRACT.read_text()))
    if not delivered:
        fail("plug.h defines no PLUG_VERB_* - either the reserved namespace "
             "was removed, or this test can no longer see it.")
        return

    handled = 0
    for d, p in manifests("*/plugin.json", PLUGINS):
        declared = set(p.get("handles", []))
        for verb in sorted(declared - delivered):
            fail(f"{p['id']} declares it handles '{verb}', which the runtime "
                 f"does not deliver. plug.h delivers {sorted(delivered)}.")

        # Emitting one is never allowed, from a source or from a document.
        for doc in sorted(d.glob("*.lumi.json")):
            for verb in SYSVERB.findall(doc.read_text()):
                fail(f"{doc.relative_to(ROOT)} emits '{verb}'. The `sys.` "
                     f"namespace is the runtime's: a document that can forge a "
                     f"system verb can make the panel navigate on a tap.")

        for src in sorted(d.glob("*.c")):
            for verb in set(SYSVERB.findall(src.read_text())):
                if verb not in delivered:
                    fail(f"{src.relative_to(ROOT)} uses '{verb}', which is in "
                         f"the runtime's reserved namespace and is not one of "
                         f"the verbs it delivers ({sorted(delivered)}).")
                elif verb not in declared:
                    fail(f"{src.relative_to(ROOT)} handles '{verb}' but "
                         f"{p['id']}'s manifest does not list it in `handles`. "
                         f"Behaviour on a system gesture is part of what a "
                         f"plugin is, and a store cannot say what it does not "
                         f"know.")
        # The macro is the ordinary way to write it, and it hides the string
        # from the literal scan above - so the declaration is checked from the
        # other end too.
        for src in sorted(d.glob("*.c")):
            text = src.read_text()
            for name, verb in re.findall(
                    r'#define\s+(PLUG_VERB_[A-Z_]+)\s+"(sys\.[a-z0-9_.]+)"',
                    CONTRACT.read_text()):
                if re.search(r"\b" + name + r"\b", text) and verb not in declared:
                    fail(f"{src.relative_to(ROOT)} handles {name} ('{verb}') "
                         f"but {p['id']}'s manifest does not list it in "
                         f"`handles`.")
        handled += len(declared)
    print(f"system verbs: {sorted(delivered)} reserved, {handled} declared "
          f"handler(s), none forged")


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
    check_system_verbs(fail)
    check_manifests(fail)

    for msg in bad:
        print("\nFAIL " + msg)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
