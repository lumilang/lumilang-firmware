#!/usr/bin/env python3
# @req PLG-2
# @req PLAB-16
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

     A capability may also have a *real* host implementation beside the
     double, in plugin/host/real/, for the case where the thing underneath it
     exists off the device too - cap_wasm over WAMR is the first. It is held
     to the same width and the same written-down fidelity as a double, and
     for a sharper reason: it is the one a module is actually executed by, so
     a surface that had drifted from the header would be a green run against
     an API the panel does not have. (PLG-29)
  6. The OS's platform doubles are the same width as the bindings they stand
     in for. plugin/host/platform/ lets panel/main/ - the operating system,
     not a plugin - boot on a developer's machine against stand-in NVS, Wi-Fi,
     OTA and time. The argument is statement 5's, one level down and with more
     at stake, because the OS is what every plugin runs inside: a double that
     offers a function ESP-IDF does not is a harness that proves the product
     works against an API that will not be there.

     plugin/host/platform/bindings.json is the written-down surface, the way
     capability.json is for a capability, and it is checked three ways: the
     double defines exactly what it lists, the shim headers declare exactly
     what it lists, and - where an ESP-IDF checkout is present - every name in
     it is a name IDF actually declares. That last one is what turns
     "faithful" from a claim into a program. (PLG-30, PLAB-16)
  7. The `sys.` verb namespace belongs to the runtime. A plugin may *handle* a
     system verb the runtime delivers - `sys.back` is the only one today - and
     must declare in its manifest that it does. It may never *emit* one: a
     document that could forge `sys.back` could make the panel navigate on a
     tap, which is the one thing the reserved prefix exists to prevent.
  8. A plugin that breaks a rule says so, and a plugin that says so still
     breaks it. `plugin.json` carries `defects` - what is knowingly wrong, the
     rule it breaks, why it is tolerated, the issue tracking it and the date.
     Three things follow, and the third is what stops the list becoming a
     dumping ground: an *undeclared* violation still fails, because the field
     is for things somebody decided about and never a way to silence a check;
     a declaration is well-formed against plugin/plugin.schema.json, which is
     where the argument for the whole design is written; and a declaration for
     a rule the plugin no longer breaks fails too, because a stale entry is
     the reason nobody looks again.

     The count is printed on every run, the way PLAB-4 prints an image size: a
     number nobody prints is a number nobody defends, so it can only fall
     deliberately.

     What *cannot* go in that field matters as much. A defect uicheck measures
     on every render belongs in the document as a `note` (lumilang/TOUCH.md rule
     17), where it is re-measured rather than remembered; copying it here
     would replace a computation with a recollection. This field is for
     whole-plugin facts nothing computes.

     The other half of the same question - whether a plugin can reach the
     user's network - is *derived* from `requires` and may not be written at
     all. plugin/plugc.py's REACH table says what each capability lets a
     plugin address, this file refuses a capability that is not in it, and
     `plugc trust` prints the result. (PLG-34)
Runs on a host in milliseconds. No toolchain, no device.
"""

import copy
import json
import os
import re
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
CAPS = ROOT / "plugin" / "caps"
PLUGINS = ROOT / "plugin" / "plugins"
CORE = [ROOT / "panel" / "main", ROOT / "lumilang" / "engine", ROOT / "lumilang" / "include",
        ROOT / "panel" / "components" / "plug"]
FAKES = ROOT / "plugin" / "host" / "fakes"
REALS = ROOT / "plugin" / "host" / "real"
PLATFORM = ROOT / "plugin" / "host" / "platform"
SHIM = ROOT / "plugin" / "host" / "shim"
PANEL_MAIN = ROOT / "panel" / "main"
IDF = Path(os.environ.get("IDF_PATH", "/opt/esp/idf"))
CONTRACT = ROOT / "panel" / "components" / "plug" / "include" / "plug.h"

# PLG-30's file list and expression, shared with plugin/host/harness.py so
# that one rule has one answer. host_seam.py is stdlib-only and imports
# nothing from this tree, which is why the dependency runs this way round:
# this test must keep running everywhere it runs today.
sys.path.insert(0, str(ROOT / "plugin"))
import host_seam                                            # noqa: E402

sys.path.insert(0, str(ROOT / "tools"))
import csource  # noqa: E402  - blanks comments/strings; tools/csource.py

# The size of the integration surface. Changing this number is the point of it
# existing: it cannot be done without saying so here.
EXPECTED_ENTRY_POINTS = 8  # PLG-50 added `reload`, optional, for a plugin
                            # whose bytes are an argument rather than a symbol;
                            # PLG-92 added `event_value`, optional, the number
                            # a control's on.change carried; UI-106 added
                            # `event_text`, optional, a field's submitted text

# Both spellings. Matching only the quoted form is how `#include <cap_tls.h>`
# used to walk past statement 3 entirely: an angle bracket is a search-path
# instruction to the compiler, not a statement about ownership, and a plugin
# reaching for a header it was not granted is doing that whichever character
# it types.
INCLUDE = re.compile(r'^\s*#\s*include\s+[<"]([^>"]+)[>"]', re.M)
# A function *definition* at the top level of a .c file: a return type, a
# name, a parameter list that may run over several lines, and an opening
# brace. Anything indented is inside a function and anything `static` is not
# part of a surface, which is the whole distinction being drawn here.
DEFN = re.compile(r'^(?!\s*static\b)(?!\s*typedef\b)'
                  r'[A-Za-z_][A-Za-z0-9_ \*]*?\b([a-z_][A-Za-z0-9_]*)\s*'
                  r'\([^;{]*\)\s*\{', re.M)
# Any `sys.` string literal, in a source or in a LumiLang document.
SYSVERB = re.compile(r'"(sys\.[a-z0-9_.]*)"')
# What plug.h says the runtime delivers to a plugin. Read from the header
# rather than listed here, because two lists of the same verbs is how one of
# them ends up wrong.
PLUGVERB = re.compile(r'#define\s+PLUG_VERB_[A-Z_]+\s+"(sys\.[a-z0-9_.]+)"')
FUNC = re.compile(r'^\s*(?:const\s+)?[A-Za-z_][A-Za-z0-9_ \*]*?'
                  r'\b([a-z_][a-z0-9_]*)\s*\(', re.M)
# The same thing without the assumption that a name is lower case. The
# capability headers in this tree are all snake_case and FUNC is written for
# them; FreeRTOS is not, and xSemaphoreTake is a declaration in
# plugin/host/shim/freertos/semphr.h that FUNC cannot see. Used only for the
# platform shims, so the capability checks keep the tighter pattern.
DECL = re.compile(r'^\s*(?:const\s+)?[A-Za-z_][A-Za-z0-9_ \*]*?'
                  r'\b([A-Za-z_][A-Za-z0-9_]*)\s*\(', re.M)


# --- statements 6 and 7 ---------------------------------------------------

# Headers any plugin may include without asking. Two kinds and no third: the
# C standard library, which is the language rather than the platform, and
# esp_err.h, which is the type in every capability signature and would have to
# be granted to every plugin that uses any capability at all.
#
# Derived from what the plugins in this tree actually include, and meant to
# stay this short. Adding to it is a line in this file and therefore an
# admission in a diff; the answer to "my plugin needs esp_timer.h" is a `uses`
# entry in that plugin's own manifest, not a line here granting it to every
# plugin in the fleet.
BASE_HEADERS = {
    "esp_err.h",
    "stdarg.h", "stdbool.h", "stddef.h", "stdint.h",
    "stdio.h", "stdlib.h", "string.h",
}

# A header a capability now covers, and the capability covering
# it. Refused bare and refused in `uses`, so closing a hole is permanent
# rather than something the next plugin reopens with a two-line exception.
REPLACED = {
    "nvs.h": "keep",
    "nvs_flash.h": "keep",
    # A bus reached around the grant is a bus the panel's own parts lose (PLG-104, PLG-105).
    "driver/i2c_master.h": "i2c",
    "driver/i2c.h": "i2c",
    "driver/uart.h": "uart",
}


# A second owner of a replaced header: `ident` keeps its own NVS namespace, which `keep` cannot reach (SEC-10).
ALSO_OWNS = {"nvs.h": {"ident"}}


def every_manifest(where):
    return [(path.parent, json.loads(path.read_text())) for path in sorted(where.glob("*/plugin.json"))]


def manifests(pattern, where):
    """Every manifest under `where`; under plugin/plugins/, the compiled ones (a python app is data)."""
    found = [(path.parent, json.loads(path.read_text())) for path in sorted(where.glob(pattern))]
    return [(folder, manifest) for folder, manifest in found
            if where != PLUGINS or manifest.get("kind") != "python"]


def python_manifests():
    """The python apps (PLG-103): a document and a manifest, no source."""
    return [(folder, manifest) for folder, manifest in every_manifest(PLUGINS) if manifest.get("kind") == "python"]


def check_python_app(fail, folder, app):
    """One python app: no source, only the python capability, a document with a top-level `script`."""
    code = sorted(path.name for path in folder.iterdir()
                  if path.suffix in (".c", ".h", ".cpp") or path.name == "CMakeLists.txt")
    if code:
        fail(f"{app['id']} is a python app and carries {', '.join(code)}: a python app compiles to nothing.")
    if any(need["cap"] != "python" for need in app.get("requires", [])) or app.get("provides"):
        fail(f"{app['id']} is a python app: it requires the python capability and nothing else, and provides none.")
    document, script = folder / app.get("document", ""), folder / app.get("script", "")
    try:
        carried = json.loads(document.read_text()).get("script")
    except (OSError, ValueError) as error:
        fail(f"{app['id']}'s document {document.name} does not read as JSON: {error}")
        return
    if carried is not None:
        fail(f"{app['id']}'s document carries a `script`; the script is {script.name}, joined when the app is pushed.")
    if not script.is_file() or not script.read_text().strip():
        fail(f"{app['id']} names the script {script.name}, which is missing or empty.")


def check_python_apps(fail):
    """A python app compiles to nothing and needs only capabilities, and no set composes it. @req PLG-103"""
    apps = python_manifests()
    for folder, app in apps:
        check_python_app(fail, folder, app)
        try:
            plugc.resolve([app["id"]])
            fail(f"{app['id']} is a python app and plugc composed it into a set.")
        except plugc.Refused:
            pass
    print(f"python apps: {len(apps)} ({', '.join(app['id'] for _, app in apps)}), none compiled")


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
    words = {app["id"] for _, app in python_manifests()}
    for _, p in manifests("*/plugin.json", PLUGINS):
        words |= {p["id"], p["component"], p["symbol"]}
        words |= {p["id"].replace("-", "_")}
    # ONE list, iterated and counted. The count used to be a second expression
    # over the same directories with a different extension set and no is_file()
    # - so the line saying what had been scanned described something else, and
    # would have gone on being printed while the scan itself narrowed. That is
    # the same failure `.inc` had just found twice elsewhere: reqtrace printed
    # `ok` having dropped 104 @req markers, glyphcheck went 617 -> 579
    # codepoints, both silently. A coverage line that is derived rather than
    # restated cannot drift from the coverage.
    #
    # .inc is in the set because lumilang.c is an amalgamation and most of the
    # renderer lives in the lumilang_*.inc parts it #includes; on .c/.h alone this
    # scan would have lost 3,200 lines of core the day that split landed.
    sources = [f for d in CORE for f in sorted(d.rglob("*"))
               if f.suffix in (".c", ".h", ".inc") and f.is_file()]
    hits = 0
    for f in sources:
        text = f.read_text()
        for w in sorted(words):
            if re.search(r"\b" + re.escape(w) + r"\b", text):
                fail(f"{f.relative_to(ROOT)} names the plugin '{w}'. The core "
                     f"walks a generated table; it does not know what is in it.")
                hits += 1
    if not hits:
        print(f"core: no plugin identifier in {len(sources)} core sources "
              f"({len(words)} identifiers checked)")


def owned_headers():
    """Every header in the tree that belongs to somebody, and to whom."""
    owner = {}
    for d, p in manifests("*/plugin.json", PLUGINS):
        for h in (d / "include").glob("*.h"):
            owner[h.name] = ("plugin", p["id"])
    for _d, c in manifests("*/capability.json", CAPS):
        owner[c["header"]] = ("capability", c["name"])
        # A capability may also publish a module-facing header - the host
        # functions a WASM-hosted plugin imports it by (PLG-62). It belongs to
        # the same capability, so it is owned here and granted below by the
        # same `requires` entry; a header nothing owns can be taken through
        # `uses` without the resolver ever seeing the ask.
        if c.get("wasm_header"):
            owner[c["wasm_header"]] = ("capability", c["name"])
    for d in CORE:
        for h in d.rglob("*.h"):
            owner.setdefault(h.name, ("core", h.name))
    return owner


def declared_caps(p):
    """Header names of the capabilities (and library plugins) a manifest asks
    for. Unchanged from statement 3, lifted out because the capability-only
    header rule needs the same set."""
    out = set()
    for need in p.get("requires", []):
        for _, c in manifests("*/capability.json", CAPS):
            if c["name"] == need["cap"]:
                out.add(c["header"])
                if c.get("wasm_header"):
                    out.add(c["wasm_header"])
        for _, q in manifests("*/plugin.json", PLUGINS):
            for prov in q.get("provides", []):
                if prov["cap"] == need["cap"]:
                    out.add(prov["header"])
    return out


def check_plugin_includes(fail):
    """Statements 3 and 6: a plugin reaches what it declared, and nothing else.

    Four things can grant a header: the contract, the plugin's own directory,
    a capability in `requires`, or an entry in `uses` with a reason written
    beside it. Anything else fails.
    """
    owner = owned_headers()
    ok, exceptions = 0, {}
    for d, p in manifests("*/plugin.json", PLUGINS):
        allowed = {"plug.h"}
        # include/ is what a plugin publishes to another component; a header
        # sitting next to the .c is its own business and nobody else's. Both
        # are the plugin's, so both are granted.
        allowed |= {h.name for h in (d / "include").glob("*.h")}
        allowed |= {h.name for h in d.glob("*.h")}
        allowed |= declared_caps(p)

        uses, seen = {}, set()
        for u in p.get("uses", []):
            if not isinstance(u, dict) or not u.get("header") or not u.get("why"):
                fail(f"{p['id']}: every entry in `uses` is an object with a "
                     f"`header` and a `why`. An exception with no reason "
                     f"written beside it is the thing this field exists to "
                     f"prevent; got {u!r}.")
                continue
            uses[u["header"]] = u["why"]

        # The runtime owns concurrency, and a plugin that declares otherwise
        # fails the build. @req PLG-31
        #
        # This is the enforceable half of PLG-31: `plug.h` offers plug_submit,
        # plug_every and plug_publish, and there is no longer a reason for a
        # plugin to name a scheduler. Five plugins used to, each dragging a
        # different corner of FreeRTOS into the host tiers to be modelled -
        # which is how samsung-tv came to be renderable on a host and
        # sonos-remote did not, the whole difference being that one author
        # reached for a mutex and the other for a binary semaphore.
        #
        # Checked here rather than only in the includes pass below, because
        # the manifest is the claim: a plugin whose manifest says it owns a
        # task has already lost the argument, whatever its sources do.
        for h in sorted(uses):
            if h.startswith("freertos/"):
                fail(f"{p['id']} declares `{h}` in `uses`. The runtime owns "
                     f"concurrency (PLG-31): a plugin never creates a task and "
                     f"never blocks the UI thread. plug.h has plug_submit() "
                     f"for work that blocks, plug_every()/plug_after() for "
                     f"wakeups delivered as tick(), and plug_publish()/"
                     f"plug_take() for handing a result back - which is a "
                     f"worker, a wakeup, a lock and a dirty flag, owned once "
                     f"by the runtime instead of five times by the plugins.")

        for h, cap in sorted(REPLACED.items()):
            if h in uses:
                fail(f"{p['id']} declares `{h}` in `uses`, but the `{cap}` "
                     f"capability covers it. That header is how a plugin used "
                     f"to reach past the capability model, and it is not "
                     f"available as an exception. Add "
                     f'{{ "cap": "{cap}" }} to `requires`.')
        for h in sorted(uses):
            base = Path(h).name
            if base in owner and owner[base][0] != "core":
                kind, who = owner[base]
                fail(f"{p['id']} lists `{h}` in `uses`, but it belongs to "
                     f"{kind} '{who}'. `uses` is for the platform; something "
                     f"this project owns goes in `requires`, where the "
                     f"resolver can refuse an unsatisfiable set.")

        for src in sorted(d.glob("*.c")):
            here = set(allowed)
            if src.name.startswith("test_"):
                # A plugin's host test is in no image: harness.py picks these
                # up by name and links them against the fakes. It gets the
                # harness's own two headers and nothing else, so statement 3
                # still applies to it.
                here |= {"fakes.h", "hostplug.h"}
            for inc in INCLUDE.findall(src.read_text()):
                name = Path(inc).name
                if name in here:
                    continue
                if name in owner:
                    kind, who = owner[name]
                    fail(f"{src.relative_to(ROOT)} includes {inc}, which "
                         f"belongs to {kind} '{who}'. {p['id']} did not "
                         f"declare it, so nothing resolved it and nothing "
                         f"could have refused it.")
                    continue
                if inc in BASE_HEADERS or name in BASE_HEADERS:
                    continue
                if inc in uses:
                    seen.add(inc)
                    continue
                if inc in REPLACED:
                    fail(f"{src.relative_to(ROOT)} includes {inc} directly. "
                         f"The `{REPLACED[inc]}` capability exists for exactly "
                         f"this, and reaching around it is how a plugin ends "
                         f"up able to open a namespace that is not its own. "
                         f"Add it to `requires` and call the capability.")
                else:
                    fail(f"{src.relative_to(ROOT)} includes {inc}, which is "
                         f"neither the standard library nor a capability "
                         f"{p['id']} declared. Either it belongs behind a "
                         f"capability - which is a boundary the whole fleet "
                         f"gets - or it is an exception, and an exception is "
                         f'written as {{ "header": "{inc}", "why": "..." }} '
                         f"in `uses` in {p['id']}'s plugin.json, where a "
                         f"reviewer sees it.")
            ok += 1

        stale = set(uses) - seen
        if stale:
            fail(f"{p['id']} declares {sorted(stale)} in `uses` and no source "
                 f"includes it. An exception that has outlived its reason is "
                 f"a grant nobody meant to renew; delete it.")
        if uses:
            exceptions[p["id"]] = uses

    print(f"includes: {ok} plugin source(s) reach only what their manifest "
          f"declares")
    # Printed every run, passing or not: the point of putting an exception in
    # a manifest is that somebody sees it again.
    if exceptions:
        print(f"platform exceptions: {sum(len(v) for v in exceptions.values())}"
              f" across {len(exceptions)} plugin(s)")
        for pid in sorted(exceptions):
            print(f"  {pid}: " + ", ".join(sorted(exceptions[pid])))


def check_capability_only_headers(fail):
    """The other half of that rule: a header a capability now covers is that
    capability's alone. Without this the rule would say "no plugin may include
    nvs.h" and leave the door open for the next component in the tree that is
    not a plugin."""
    for d, c in manifests("*/capability.json", CAPS):
        for src in sorted(d.glob("*.c")):
            for inc in INCLUDE.findall(src.read_text()):
                if inc in REPLACED and c["name"] != REPLACED[inc] and c["name"] not in ALSO_OWNS.get(inc, ()):
                    fail(f"{src.relative_to(ROOT)} includes {inc}, which "
                         f"belongs to the `{REPLACED[inc]}` capability. Two "
                         f"components writing one store is two quota "
                         f"accountings and no boundary.")


def check_keep_grants(fail):
    """cap_keep files a plugin's keys under a namespace built from its id, and
    the id arrives as CAP_KEEP_ID from the plugin's CMakeLists rather than as a
    string in its C. Nothing at run time can check that - PLG-1 composes one
    image with one address space, and the capability does not pretend
    otherwise - so it is checked here, where the rest of this boundary is.

    Three ways it could be wrong, all silent on the device: an id that is not
    the plugin's, so it opens another plugin's drawer; an id set by a plugin
    that was never granted the capability; and two granted ids that collide
    once NVS truncates the namespace, which would put two plugins in one.
    """
    grants, secret_readers = {}, []
    for d, p in manifests("*/plugin.json", PLUGINS):
        wants = any(r["cap"] == "keep" for r in p.get("requires", []))
        cmake = (d / "CMakeLists.txt").read_text()
        m = re.search(r'CAP_KEEP_ID\s*=\s*"([^"]*)"', cmake)
        if wants and not m:
            fail(f"{p['id']} requires the `keep` capability but its "
                 f"CMakeLists.txt does not set CAP_KEEP_ID. Add "
                 f'target_compile_definitions(${{COMPONENT_LIB}} PRIVATE '
                 f'CAP_KEEP_ID="{p["id"]}").')
        if m and not wants:
            fail(f"{p['id']} sets CAP_KEEP_ID but does not require the `keep` "
                 f"capability. A namespace with no capability filing things "
                 f"in it is a leftover.")
        if m and wants:
            if m.group(1) != p["id"]:
                fail(f"{p['id']} sets CAP_KEEP_ID to \"{m.group(1)}\". A "
                     f"plugin's keep is filed under its own id and nobody "
                     f"else's; this is the one line that decides whose drawer "
                     f"it opens.")
            grants[p["id"]] = m.group(1)
        srcs = "".join(f.read_text() for f in d.glob("*.c"))
        if "cap_keep_get_secret" in srcs:
            secret_readers.append(p["id"])

    # NVS gives a namespace fifteen characters; cap_keep spends three on `kp.`.
    short = {}
    for pid in sorted(grants):
        k = ("kp." + pid)[:15]
        if k in short:
            fail(f"'{pid}' and '{short[k]}' both become the NVS namespace "
                 f"'{k}' once it is truncated, so each would read and "
                 f"overwrite the other's keys. Shorten one before its twelfth "
                 f"character.")
        short[k] = pid

    if grants:
        print(f"keep: {len(grants)} plugin(s) granted a namespace "
              f"({', '.join(sorted(grants))})")
    # BIZ-4: the complete list of places a credential is read, every run.
    print("credential reads: "
          + (", ".join(sorted(secret_readers)) + " (cap_keep_get_secret)"
             if secret_readers else "none"))


def check_ident_never_leaks(fail):
    """SEC-10: no header or function of `ident` returns private-key bytes, no module reaches it, nothing in it logs,
    and its namespace is outside the `kp.` ones `keep` can open. The one way key bytes leave is the tls hook's callback."""
    d = CAPS / "cap_ident"
    cap = json.loads((d / "capability.json").read_text())
    hdr = (d / "include" / cap["header"]).read_text()
    code = re.sub(r"/\*.*?\*/", "", hdr, flags=re.S)
    for m in re.finditer(r"\b(\w*(?:priv|secret|scalar|export|key_der|key_get)\w*)\s*\(", code, re.I):
        fail(f"cap_ident.h declares {m.group(1)}: nothing in the identity capability's header may name the private key.")
    if cap.get("wasm_header") or any("cap_ident" in p.read_text() for p in CAPS.glob("*/include/*_wasm.h")):
        fail("cap_ident has a module-facing surface; a WebAssembly plugin must never reach the identity (SEC-10).")
    for src in sorted(d.glob("*.[ch]")):
        if re.search(r"ESP_LOG|printf|puts\(|fputs|ets_|esp_rom", strip_c(src.read_text())):
            fail(f"{src.relative_to(ROOT)} writes to a log or console. The identity capability prints nothing.")
    ns = re.search(r'#define\s+NS\s+"([^"]+)"', (d / "ident_backend_esp.c").read_text())
    prefix = re.search(r'"(kp\.)', (CAPS / "cap_keep" / "cap_keep.c").read_text())
    if not ns or not prefix or ns.group(1).startswith(prefix.group(1)) or ns.group(1) != "ident":
        fail("cap_ident's NVS namespace must be `ident`, outside keep's `kp.` namespaces.")
    print("ident: no key-returning function, no module surface, no log call, namespace outside keep's")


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
    """Comments and string literals gone, so neither can look like code.
    csource.blank_c_comments_and_strings (tools/) - lizard's own tokenizer,
    not a hand-rolled regex; see that module's docstring for why."""
    return csource.blank_c_comments_and_strings(text)


USES_REAL = re.compile(r"@double-uses-real\s+(\S+)")

# A real host implementation split across files - PLG-55's tcp_posix.c,
# shared with the device build, is the first case. See check_host_reals().
SHARES_RE = re.compile(r"@shares\s+(\S+)")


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
        fail("plugin/host/fakes/ is missing. PLG-21's harness stands in for "
             "every capability a plugin can reach; without it there is "
             "nothing to check.")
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
    check_host_reals(fail)


def check_host_reals(fail):
    """Statement 5 again, for the implementations that are not doubles.

    plugin/host/real/real_<component>.c is a capability implemented on the
    host over the same thing the device uses - WAMR's classic interpreter, for
    cap_wasm. It is optional: a capability without one simply cannot be
    exercised for real off the board. Where there is one it carries more
    weight than a fake rather than less, because a test written against it is
    a module that actually ran, so it is held to the identical three rules -
    exactly the capability's surface, compiled against the capability's own
    header, and an `@mirrors` block saying which of the real one's refusals it
    reproduces and which it cannot. (PLG-29)

    A real implementation may be split across files - PLG-55's
    plugin/caps/cap_tcp/tcp_posix.c carries the part with nothing
    device-specific in it, shared with the device build rather than pasted
    into real_cap_tcp.c a second time (that second-copy risk is exactly what
    the split closed - see tcp_posix.c's own header). real_<component>.c
    names any such file with an `@shares <path>` marker; this reads the
    named file's own surface in too, rather than declaring "the host
    implementation of tcp" incomplete because four of its five functions live
    one file over.
    """
    if not REALS.exists():
        return
    found = []
    for _d, c in manifests("*/capability.json", CAPS):
        src = REALS / f"real_{c['component']}.c"
        if not src.exists():
            continue
        text = src.read_text()
        if f'#include "{c["header"]}"' not in text:
            fail(f"{src.relative_to(ROOT)} does not include {c['header']}. An "
                 f"implementation compiled without the real declarations can "
                 f"drift in signature as well as in name.")
        shared_text = "".join((ROOT / p).read_text()
                              for p in SHARES_RE.findall(text))
        want = set(c["exposes"])
        surface = {n for n in DEFN.findall(strip_c(text + shared_text))
                   if not n.startswith(("__wrap_", "__real_"))}
        extra, gone = surface - want, want - surface
        if extra:
            fail(f"the host implementation of '{c['name']}' defines "
                 f"{sorted(extra)}, which the capability does not publish. It "
                 f"is the capability off the device, not a superset of it.")
        if gone:
            fail(f"the host implementation of '{c['name']}' does not implement "
                 f"{sorted(gone)}. A plugin may call it, so any set that does "
                 f"will not link on the host.")
        if "@mirrors" not in text:
            fail(f"the host implementation of '{c['name']}' does not say what "
                 f"it mirrors. Add an `@mirrors <file>` block listing the "
                 f"refusals it reproduces and the ones it cannot - it is the "
                 f"only place a reader can check the two against each other.")
        found.append((c["name"], len(surface)))
    if found:
        print("host implementations: " + ", ".join(
            f"{n} is {w} (plugin/host/real/)" for n, w in sorted(found)))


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


def check_platform_doubles(fail):
    """Statement 6: the OS's platform boundary is exactly what it says it is.

    Three directions, and the third is the one that could not be checked at
    all before an IDF checkout was in the picture.

    A double that has *grown* a function lets panel/main be written against a
    binding the device does not offer: it links here and fails there, and
    every test written in between is evidence about a program that does not
    exist. A double that has *lost* one means the OS reached for something new
    and nothing on the host noticed, so the new call is untested by
    construction. And a name that is in bindings.json and in the double and in
    the shim, but is not in ESP-IDF at all, is the same failure wearing a
    disguise - three copies of an invention agreeing with each other.

    The shim headers are checked as tightly as the doubles, because a shim
    that declares more than the doubles implement is a place for the OS to
    grow a dependency that compiles and does not link, and the compile is
    where a person is looking.
    """
    if not PLATFORM.exists():
        fail("plugin/host/platform/ is missing. PLG-30 boots panel/main on "
             "the host, and it cannot without doubles for the platform "
             "bindings the OS reaches.")
        return
    manifest = PLATFORM / "bindings.json"
    if not manifest.exists():
        fail(f"{manifest.relative_to(ROOT)} is missing. Without it there is no "
             f"statement of what the OS tier stands in for, so nothing to "
             f"check a double against - which is the state plugin/host/fakes/ "
             f"was deliberately taken out of.")
        return
    binds = json.loads(manifest.read_text())["list"]

    named = {b["double"] for b in binds}
    on_disk = {f.name for f in PLATFORM.glob("*.c")}
    for extra in sorted(on_disk - named):
        fail(f"plugin/host/platform/{extra} stands in for something "
             f"bindings.json does not name. An undeclared double is a piece "
             f"of the platform nobody is checking the width of.")
    for gone in sorted(named - on_disk):
        fail(f"bindings.json names {gone}, which is not in this tree.")

    widths, idf_seen = [], 0
    for b in binds:
        src = PLATFORM / b["double"]
        if not src.exists():
            continue
        text = src.read_text()
        want = set(b["exposes"])

        # ---- the double defines exactly the surface
        defined = set(DEFN.findall(strip_c(text)))
        surface = {n for n in defined if not n.startswith("fake_")}
        extra, gone = surface - want, want - surface
        if extra:
            fail(f"the double of '{b['binding']}' defines {sorted(extra)}, "
                 f"which bindings.json does not list. The OS could be written "
                 f"against it here and would not link on the panel. (Helpers "
                 f"a scenario drives the double with are named fake_*.)")
        if gone:
            fail(f"the double of '{b['binding']}' does not implement "
                 f"{sorted(gone)}. bindings.json says the OS may call it, so "
                 f"any boot that does will not link.")

        # ---- it says what it copied, one @mirrors line per header
        for m in b["mirrors"]:
            if f"@mirrors {m}" not in text:
                fail(f"the double of '{b['binding']}' does not carry "
                     f"`@mirrors {m}`. A double whose fidelity is not written "
                     f"down is one nobody can check against the same source "
                     f"twice.")

        # ---- the shim declares exactly the surface, no wider
        declared = set()
        for h in b["shims"]:
            hdr = SHIM / h
            if not hdr.exists():
                fail(f"'{b['binding']}' names the shim header {h}, which is "
                     f"not in plugin/host/shim/.")
                continue
            htext = re.sub(r"^\s*(typedef|#).*$", "",
                           strip_c(hdr.read_text()), flags=re.M)
            declared |= set(DECL.findall(htext))
        libc = set(b.get("libc") or [])
        loose = declared - want
        if loose:
            fail(f"the shim headers for '{b['binding']}' declare "
                 f"{sorted(loose)}, which no double implements. A header that "
                 f"is wider than its double is a call that compiles and does "
                 f"not link, discovered by whoever writes it rather than by "
                 f"this test.")
        undeclared = want - declared - libc
        if undeclared:
            fail(f"the shim headers for '{b['binding']}' do not declare "
                 f"{sorted(undeclared)}, which its double defines. panel/main "
                 f"would be calling it without a prototype, which compiles on "
                 f"one side of the seam and means nothing on the other.")

        # ---- and it is a name ESP-IDF actually has
        if IDF.exists():
            idf_names, idf_text = set(), ""
            for m in b["mirrors"]:
                real = IDF / m
                if not real.exists():
                    fail(f"'{b['binding']}' says it mirrors {m}, which is not "
                         f"in {IDF}. A mirror nobody can open is a claim.")
                    continue
                raw = real.read_text()
                idf_text += raw
                rtext = re.sub(r"^\s*(typedef|#).*$", "",
                               strip_c(raw), flags=re.M)
                idf_names |= set(DECL.findall(rtext))
            # A name IDF publishes as a macro has no prototype to compare, so
            # what is checked is that it is there and spelled this way. That
            # is weaker than the function check and it is the strongest true
            # statement available: xSemaphoreTake is a #define over the queue
            # API and there is no symbol of that name to link against on
            # either side.
            for name in (b.get("macros") or []):
                if re.search(r"\b" + re.escape(name) + r"\b", idf_text):
                    idf_names.add(name)
                else:
                    fail(f"'{b['binding']}' lists {name} as an ESP-IDF macro, "
                         f"and none of the headers it mirrors mentions it.")
            invented = want - idf_names - libc
            if invented:
                fail(f"the double of '{b['binding']}' implements "
                     f"{sorted(invented)}, which none of the ESP-IDF headers "
                     f"it mirrors declares. The OS can be written against it "
                     f"here and there is nothing to link on the device.")
            idf_seen += 1

        # ---- a binding whose logic is the OS's own file, not a model
        for rel in (b.get("uses_real") or []):
            real = ROOT / rel
            if not real.exists():
                fail(f"'{b['binding']}' says it uses {rel}, which is not in "
                     f"this tree.")
                continue
            if real.parent != PANEL_MAIN:
                fail(f"'{b['binding']}' claims to use {rel}, which does not "
                     f"belong to panel/main. Delegating to somebody else's "
                     f"implementation is not reuse.")
                continue
            real_surface = set(DEFN.findall(strip_c(real.read_text())))
            shadow = surface & real_surface
            if shadow:
                fail(f"the double of '{b['binding']}' redefines "
                     f"{sorted(shadow)} as well as compiling {rel} unchanged. "
                     f"Half a delegation is a binding that behaves like the "
                     f"real one everywhere except where somebody quietly "
                     f"changed it.")
        widths.append((b["binding"], len(want)))

    if widths:
        print("platform doubles: " + ", ".join(f"{n} answers {w}"
                                               for n, w in sorted(widths))
              + (f"; {idf_seen} checked against {IDF}"
                 if idf_seen else "; no IDF here to check them against"))


def check_os_seam(fail):
    """PLG-30: the OS itself carries no host conditional.

    The seam is board.h and the shim headers. A host conditional in
    panel/main would mean the sources this tier compiles are not the sources
    the panel runs, which is the one way a harness can be green and worthless
    at the same time.

    Its own function rather than a tail of check_platform_doubles(), where it
    sat behind a `# ----` divider: it is a different question about a
    different directory, and lifting it is what let both halves of it move
    into plugin/host_seam.py without that 176-line function growing.

    The list and the expression are host_seam.py's, and harness.py's doctor
    calls the same two functions - so the build's answer and the harness's
    report cannot differ. They did, in both halves, until #234. ONE list,
    iterated and counted, as check_core_has_no_plugin_names does: a scan that
    says nothing when it passes would go on saying nothing if it narrowed.
    """
    # The predicate proves it still distinguishes before it is trusted, the
    # way glyphcheck refuses a pass when its probe codepoint reads as present.
    # panel/main carries no host conditional at all, so this check passes on
    # an empty set either way: a green run says nothing about whether the
    # expression still catches `#if defined(HOST)` unless something asks it.
    if host_seam.selftest() != 0:
        fail("plugin/host_seam.py's selftest does not pass, so the expression "
             "this check enforces is not the one that file documents. A scan "
             "over 53 files with a predicate nobody verified is the shape of "
             "#215, one level in.")
        return
    os_srcs = host_seam.sources()
    guilty = [f.name for f in host_seam.offenders(os_srcs)]
    if guilty:
        fail(f"{', '.join(guilty)} in panel/main carries a host conditional. "
             f"PLG-30's seam is board.h and the shim headers; a conditional "
             f"here means the host tier compiles something the panel does "
             f"not run.")
        return
    print(f"os seam: no host conditional in {len(os_srcs)} panel/main and lumilang engine "
          f".c/.h/.inc source(s) (PLG-30, plugin/host_seam.py)")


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


# --- statement 8 ----------------------------------------------------------
# @req PLG-34

SCHEMA = ROOT / "plugin" / "plugin.schema.json"

sys.path.insert(0, str(ROOT / "plugin"))
import plugc  # noqa: E402  - the composer is the authority on what a set is


def recheck_compose(pid):
    """Is this plugin still un-composable? The refusal, or None.

    The only automatic re-check in the tree today, and the shape every future
    one takes: a function of a plugin id that returns why it is broken, or
    None. It costs nothing - resolution is arithmetic over manifests - and it
    answers the question nothing else asks, because `plugc resolve` is only
    ever run against sets somebody chose. A plugin in no set was never
    resolved, which is how two of them came to name capability versions this
    tree does not publish and stay green for weeks (#74).
    """
    try:
        plugc.resolve([pid])
        return None
    except plugc.Refused as e:
        return str(e)


# A `defects` entry's `check` field names one of these, or `manual`. Growing
# this dict is how a manual entry becomes a checked one - the node ceiling and
# the touch floor are both mechanical enough to land here, once each has one
# home for its constant and a way to be asked per plugin without a render.
CHECKS = {"compose": recheck_compose}


def check_trust(fail):
    """The declaration is honest: complete, well-formed, and still true.

    Three failures, and the third is the one that keeps this from becoming a
    dumping ground:

      an undeclared violation still fails      - the flag is for things
                                                 somebody decided about, never
                                                 a way to silence a check
      a declaration is well-formed             - a rule, a measurement, an
                                                 argument, an issue and a date,
                                                 enforced by the schema
      a declaration that is no longer true fails - a stale entry is worse than
                                                 none, because it is the reason
                                                 nobody looks again
    """
    caps, plugins, index = plugc.load()

    # The manifest schema, applied. It is where the argument for this design is
    # written, and a schema nothing validates against is a document.
    try:
        import jsonschema
    except ImportError:
        fail("manifests: schema not checked - jsonschema is not installed here "
             "(pip install -r .github/ci-requirements.txt)")
    else:
        schema = json.loads(SCHEMA.read_text())
        jsonschema.Draft7Validator.check_schema(schema)
        v = jsonschema.Draft7Validator(schema)
        for folder, manifest in every_manifest(PLUGINS):
            for error in sorted(v.iter_errors(manifest), key=lambda found: list(found.path)):
                where = "/".join(str(x) for x in error.path) or "(root)"
                fail(f"{folder.name}/plugin.json is not a valid manifest at "
                     f"{where}: {error.message}")

    # Every capability is classified, so that a new one costs a decision. An
    # unclassified capability would read as `none` - the answer that needs the
    # least thought and is wrong most expensively.
    missing = plugc.unclassified(index, plugins)
    if missing:
        fail("no reach is classified for " + ", ".join(missing)
             + ". Add it to plugin/plugc.py REACH with the argument, or the "
               "store will tell a person this plugin reaches nothing.")

    for pid in sorted(plugins):
        p = plugins[pid]
        declared = {}
        for d in p.get("defects", []):
            if d["check"] != "manual" and d["check"] not in CHECKS:
                fail(f"{pid} declares a defect checked by {d['check']!r}, "
                     f"which is not one of {sorted(CHECKS)} or 'manual'. An "
                     f"invented check name is an entry nothing re-runs.")
            declared.setdefault(d["check"], []).append(d)

        for name, run in sorted(CHECKS.items()):
            why = run(pid)
            if why and name not in declared:
                fail(f"{pid} fails the {name} check and declares nothing: "
                     f"{why}\n     A violation nobody decided about is not "
                     f"tolerated, it is unnoticed. Fix it, or declare it in "
                     f"{pid}/plugin.json under `defects` with an issue and a "
                     f"date.")
            if not why and name in declared:
                fail(f"{pid} declares a defect checked by {name} "
                     f"(#{declared[name][0]['issue']}, since "
                     f"{declared[name][0]['since']}) and no longer fails that "
                     f"check. Remove the entry and close the issue; a stale "
                     f"declaration is worse than none, because it is the "
                     f"reason nobody looks again.")

    # The count, printed on every run. A budget nobody prints is a budget
    # nobody defends (PLAB-4), and a count of known defects is the same thing:
    # printed here it can only fall deliberately, and a diff that raises it has
    # to say so out loud.
    blocks = sum(len(plugc.defects(p, "blocks")) for p in plugins.values())
    degrades = sum(len(plugc.defects(p, "degrades")) for p in plugins.values())
    unchecked = sum(1 for p in plugins.values()
                    for d in p.get("defects", []) if d["check"] == "manual")
    un = [pid for pid in sorted(plugins) if plugc.untrusted(pid, plugins, index)]
    print(f"trust: {blocks + degrades} declared defect(s) in {len(plugins)} "
          f"plugins - {blocks} blocking, {degrades} degrading, {unchecked} "
          f"with no automatic re-check; {len(un)} plugin(s) can reach a "
          f"network ({', '.join(un)})")


# --- statement 9 ----------------------------------------------------------
# @req HW-28

MAP_POOL_IN_DRAM = (" .bss.work_mem_int$0\n"
                    "                0x3fca29a8    0x18000 esp-idf/lvgl__lvgl/liblvgl__lvgl.a(lv_mem_core_builtin.c.obj)\n")
MAP_POOL_DISCARDED = (" .bss.work_mem_int$0\n"
                      "                0x0    0x18000 esp-idf/lvgl__lvgl/liblvgl__lvgl.a(lv_mem_core_builtin.c.obj)\n")


def check_lvgl_pool_placement(fail):
    """A PSRAM-tier link with the pool in .dram0.bss is refused; the no-PSRAM tier and a clean map are not."""
    import tempfile
    if plugc.pool_bytes_in_dram(MAP_POOL_IN_DRAM) != 0x18000:
        fail("HW-28: a map with work_mem_int in DRAM is not read as a 98,304-byte pool")
    if plugc.pool_bytes_in_dram(MAP_POOL_DISCARDED) != 0 or plugc.pool_bytes_in_dram(" .bss.lv_global\n"):
        fail("HW-28: a discarded or unrelated section is read as the pool")
    with tempfile.TemporaryDirectory() as d:
        (Path(d) / "build").mkdir()
        (Path(d) / "build" / "panel.map").write_text(MAP_POOL_IN_DRAM)
        plugc.refuse_if_pool_in_dram(Path(d), False)
        try:
            plugc.refuse_if_pool_in_dram(Path(d), True)
            fail("HW-28: a PSRAM-tier map with the pool in internal DRAM was not refused")
        except plugc.Refused:
            pass


# --- statement 10 ----------------------------------------------------------
# @req HW-54


def check_class_targets(fail):
    """A class target names no board, is shipped (never the QEMU bench), reads fragments that exist, and every
    alias resolves to one; the three per-board names the fleet used stay valid. @req HW-94"""
    ts = json.loads(plugc.TARGETS.read_text())["targets"]
    classes = {n: t for n, t in ts.items() if t.get("publish") == "class"}
    if set(classes) != {"esp32s3-4mb", "esp32c3-4mb", "esp32-4mb", "esp32s3-4mb-quad"}:
        fail(f"HW-54: the classes are {sorted(classes)}")
    for n, t in classes.items():
        check_class_target(fail, n, t)
    if not plugc.bench_target(ts["esp32c3"]):
        fail("HW-54: the esp32c3 bench target is no longer the bench")
    for alias, cls in (("dis08070h", "esp32s3-4mb"), ("dis03024h", "esp32-4mb"), ("esp32-2424s012", "esp32c3-4mb")):
        if plugc.target_name(alias) != cls or plugc.target(alias) != ts[cls]:
            fail(f"HW-54: {alias} does not resolve to {cls}")


def check_class_target(fail, n, t):
    if "board" in t or plugc.bench_target(t):
        fail(f"HW-54: class {n} names a board or reads as the QEMU bench target")
    if t["flash_bytes"] != int(re.search(r"-(\d+)mb", n)[1]) << 20:
        fail(f"HW-54: class {n} has a flash size its name does not say")
    if not t.get("psram_modes"):
        fail(f"HW-94: class {n} names no psram_modes")
    for fragment in t.get("fragments", []) + t.get("psram_fragments", []):
        if not (plugc.HOST / fragment).is_file() or any(board in fragment for board in ("dis0", "2424")):
            fail(f"HW-54: class {n} reads {fragment}, a missing file or one named for a board")


def check_ble_refusals(fail, resolved):
    """A set requiring `ble` is refused on a chip its `chips` leave out, and on the esp32 targets whose internal DRAM
    cannot take it, each refusal naming why. @req PLG-109"""
    narrowed = copy.deepcopy(resolved)
    narrowed["caps"]["ble"]["chips"] = ["esp32s3"]
    try:
        plugc.on_chip(narrowed, {"chip": "esp32p4"}, "esp32p4")
        fail("PLG-109: a set requiring `ble` resolved for a chip its `chips` leave out")
    except plugc.Refused as refusal:
        if "`ble`" not in str(refusal) or "esp32p4" not in str(refusal):
            fail(f"PLG-109: the chip refusal does not name the capability and the chip: {refusal}")
    for target_name, words in (("esp32-4mb", ("short by", "PSRAM fitted: none")), ("esp32", ("none held",))):
        try:
            plugc.resolve_for_target(["ble-agent"], target_name, {})
            fail(f"PLG-109: a set requiring `ble` resolved for {target_name}, whose internal DRAM cannot take it")
        except plugc.Refused as refusal:
            if not all(word in str(refusal) for word in ("`ble`", target_name, *words)):
                fail(f"PLG-109: the {target_name} refusal does not name the capability, the target and the figure: {refusal}")


def check_set_directory_reuse(fail):
    """A set directory composed again under the same name links only the components of the set composed now. @req PLG-1"""
    with tempfile.TemporaryDirectory() as scratch:
        setdir = Path(scratch)
        plugc.generate(plugc.resolve(["launcher", "mqtt-link", "ble-agent"]), setdir, "esp32s3")
        plugc.generate(plugc.resolve(["launcher", "mqtt-link"]), setdir, "esp32s3")
        if left := {"cap_ble", "ble_agent"} & {entry.name for entry in (setdir / "components").iterdir()}:
            fail(f"PLG-1: a set directory reused without ble-agent still links {sorted(left)}, which IDF would build")
        else:
            print("set directory reuse: a component an earlier composition linked is removed")


def check_capability_chips(fail):
    """A capability's `chips` are chips some target builds, its `sdkconfig` fragment exists, a set requiring it is
    refused on a target whose chip it leaves out, and only a set composing it reads the fragment. @req PLG-109"""
    chips = {target["chip"]: name for name, target in json.loads(plugc.TARGETS.read_text())["targets"].items()}
    for directory, capability in manifests("*/capability.json", CAPS):
        if unknown := set(capability.get("chips", [])) - set(chips):
            fail(f"{capability['name']}: capability.json `chips` names {sorted(unknown)}, which no target in targets.json builds")
        fragment = capability.get("sdkconfig")
        if fragment and not (directory / fragment).is_file():
            fail(f"{capability['name']}: capability.json `sdkconfig` names {fragment}, not in {directory.relative_to(ROOT)}")
    hosted_set = plugc.resolve_for_target(["ble-agent"], chips["esp32p4"], {})   # HW-189: the C6's controller
    check_ble_refusals(fail, hosted_set)
    fragments = plugc.capability_fragments(plugc.resolve_for_target(["ble-agent"], "esp32s3", {}))
    if fragments != [os.path.relpath(CAPS / "cap_ble" / "sdkconfig.ble", plugc.HOST)]:
        fail(f"PLG-109: a set composing cap_ble reads {fragments}, not cap_ble's sdkconfig.ble")
    if not (CAPS / "cap_ble" / "sdkconfig.ble.esp32p4").is_file() or plugc.capability_fragments(hosted_set) != fragments:
        fail("HW-189: esp32p4 does not read sdkconfig.ble with its sdkconfig.ble.esp32p4 beside it")
    if plugc.capability_fragments(plugc.resolve_for_target(["launcher"], "esp32s3", {})):
        fail("PLG-109: a set without cap_ble reads a capability's sdkconfig fragment")
    print("capability chips: ble on esp32p4 through its C6, refused off its chips and, for internal DRAM, on esp32; its NimBLE fragment only where it is composed")


# Board ids still named in firmware, build settings and CI rules, per file; lowers only. @req HW-130
BOARD_ID_BASELINE = {
    "components/board_io/board_io_init.c": {"waveshare-p4-7b": 2, "m5stack-tab5": 2},
    "components/board_io/board_io_revision.c": {"m5stack-tab5": 1},
    "components/board_io/board_io_st7701.c": {"esp32-4848s040c": 1, "waveshare-esp32-s3-smart-86-box": 1},
    "panel/main/board.h": {"dis03024h": 1},
    "panel/main/ctrl_channel.c": {"dlc35010r": 1},
    "panel/main/panel_display.c": {"nm-epd-420": 1, "trmnl-og-75": 1, "dlc35010r": 3},
    "panel/main/panel_input.c": {"dlc35010r": 1},
    "panel/main/panel_xpt2046.c": {"dis03024h": 1},
    "panel/main/setup_pins.h": {"dlc35010r": 1},
    "panel/sdkconfig.defaults": {"dlc35010r": 2},
    "panel/sdkconfig.defaults.esp32p4": {"waveshare-p4-7b": 1},
    "panel/sdkconfig.psram": {"dlc35010r": 1},
    "plugin/targets.json": {"dis03024h": 1, "dis08070h": 1, "esp32-2424s012": 1},
}
BOARD_ID_FILES = ("panel/main/**/*", "components/board_io/*", "panel/sdkconfig*", "panel/Kconfig*", "panel/CMakeLists.txt",
                  "panel/partitions*", "plugin/targets.json", "tools/ci_changes.py")


def board_id_counts():
    """{file: {board id: mentions}} over the files that ship in an image or choose one; boards/*.yml gives the ids."""
    ids = sorted(path.stem for path in (ROOT / "boards").glob("*.yml"))
    pattern = re.compile(r"(?<![\w-])(" + "|".join(map(re.escape, ids)) + r")(?![\w-])")
    counts = {}
    for glob in BOARD_ID_FILES:
        for path in sorted(ROOT.glob(glob)):
            if not path.is_file() or path.suffix in (".o", ".a", ".bin"):
                continue
            text = path.read_text(errors="replace")
            found = [] if text.startswith("/* Generated by") else pattern.findall(text)   # tables written from boards/*.yml
            if found:
                counts[str(path.relative_to(ROOT))] = {name: found.count(name) for name in sorted(set(found))}
    return counts


def check_no_board_ids(fail):
    """No file that ships in an image or picks one names a board more than its baseline says. @req HW-130"""
    counts = board_id_counts()
    for name in sorted(set(counts) | set(BOARD_ID_BASELINE)):
        for board, allowed in sorted({**BOARD_ID_BASELINE.get(name, {}), **counts.get(name, {})}.items()):
            seen, allowed = counts.get(name, {}).get(board, 0), BOARD_ID_BASELINE.get(name, {}).get(board, 0)
            if seen > allowed:
                fail(f"HW-130: {name} names {board} {seen} times, the baseline allows {allowed}; a board's specifics are corpus data")
            elif seen < allowed:
                fail(f"HW-130: {name} names {board} {seen} times, below the baseline {allowed}; lower BOARD_ID_BASELINE")


def check_views_are_written_as_views(fail):
    """A view's braces are expressions only when it is begun as a view; the state writer leaves them text. @req UI-183"""
    for source in sorted(PLUGINS.glob("*/*.c")):
        if source.name.startswith("test_"):
            continue
        for body in source.read_text().split("\n}\n"):   # one function at a time: a writer's name is reused
            state_writers = set(re.findall(r"(\w+)\s*=\s*plug_doc_write_begin\(\)", body))
            for writer in re.findall(r"plug_view_written\(\s*(\w+)\s*\)", body):
                if writer in state_writers:
                    fail(f"UI-183: {source.relative_to(ROOT)} writes a view through plug_doc_write_begin(); use plug_view_write_begin()")


def main():
    bad = []

    def fail(msg):
        bad.append(msg)

    check_contract(fail)
    check_core_has_no_plugin_names(fail)
    check_plugin_includes(fail)
    check_capability_only_headers(fail)
    check_keep_grants(fail)
    check_capability_surface(fail)
    check_ident_never_leaks(fail)
    check_host_fakes(fail)
    check_system_verbs(fail)
    check_platform_doubles(fail)
    check_os_seam(fail)
    check_manifests(fail)
    check_python_apps(fail)
    check_trust(fail)
    check_lvgl_pool_placement(fail)
    check_class_targets(fail)
    check_capability_chips(fail)
    check_set_directory_reuse(fail)
    check_no_board_ids(fail)
    check_views_are_written_as_views(fail)

    for msg in bad:
        print("\nFAIL " + msg)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
