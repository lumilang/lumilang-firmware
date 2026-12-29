#!/usr/bin/env python3
# @req UI-20
"""
Checks that LVGL is the renderer's dependency and not the panel's (UI-20).

A document arrives, LumiLang lays it out, and nothing above LumiLang needs lv_obj_create() to exist. So a source of `panel/`
or `plugin/` that includes an LVGL header or names an `lv_*`/`LV_*` symbol is in one of these lists, or it fails:

  RENDERER   what LumiLang draws through and this repository holds: the compiled-in icons, the blend hooks
  PORT       what LumiLang is drawn into: display, input device, tick, timer loop; held to PORT_PREFIXES and PORT_NAMES too
  DOUBLE     a stand-in for LVGL in a test, or a test that asserts against one
  generated  a font table, known by lv_font_conv's banner
  BENCHMARK  it measures or tests LVGL itself
  ALLOW      it breaks the rule today: `migrate` (the file stops naming LVGL) or `delete` (the file goes once LumiLang covers it)

ALLOW only shrinks: an entry that is no longer true fails, and so does a count that does not match. A `delete` file that is gone
is reported as retired. The engine's own files are the engine repository's and are not read here.

Comments and string literals are blanked first: a comment that names lv_obj_center() is no dependency.
Runs on a host in milliseconds. No toolchain, no device, no LVGL.
"""

import re
import sys
from pathlib import Path

ROOT = Path(__file__).absolute().parent.parent.parent

sys.path.insert(0, str(ROOT / "tools"))
import csource  # noqa: E402  - comment/string blanker, see tools/csource.py

ROOTS = ["panel", "plugin"]
SKIP = {"build", "managed_components", "__pycache__", ".git", "node_modules"}
SUFFIXES = {".c", ".h", ".inc", ".cpp", ".hpp", ".cc"}

# --- the classes -----------------------------------------------------------

RENDERER = [
    # The icons compiled in, as the store lumilang_icons.h describes (UI-71), and
    # LVGLImage.py's tables it #includes (UI-60).
    "panel/main/images/icons_compiled.c",
    "panel/main/images/lumilang_img_pause.c",
    "panel/main/images/lumilang_img_play.c",
    "panel/main/images/lumilang_img_skip_back.c",
    "panel/main/images/lumilang_img_skip_forward.c",
    # The RGB565 colour fill LVGL's fills and lumilang's spans both compile, and LVGL's draw-sw RGB565 loops on the
    # esp32s3's vector unit (UI-95): below the renderer's drawing, through LVGL's own LV_DRAW_SW_ASM_CUSTOM hooks.
    "panel/main/lvhook/color_fill_rgb565.h",
    "panel/main/lvhook/lv_blend_pie.c",
    "panel/main/lvhook/lv_blend_pie.h",
]

# The code that brings LVGL up and runs it. panel_gesture.h is only the input filter's declaration; its .c is on the delete route.
PORT = [
    "panel/main/board.h",
    "panel/main/board_qemu.c",
    "panel/main/panel_display.c",
    "panel/main/panel_input.c",   # the touch read callback and the flush hooks panel_display.c moved here
    "panel/main/panel_input.h",
    "panel/main/panel_rotation.c",   # HW-70: the display's rotation and its flush turn, for every backend above
    "panel/main/panel_rotation.h",
    "panel/main/epd_frame.h",   # panel_display.c's e-paper buffer layout, split out for its host test
    "panel/main/panel_gesture.h",
    "panel/main/panel_keys.c",   # HW-33: the board keys, read on lumilang's key clock
    "panel/main/lvhook/lv_assert_hook.c",
    "panel/main/lvhook/lv_assert_hook.h",
    "panel/main/lvhook/lv_pool_alloc.c",
    "panel/main/lvhook/lv_mem_core_multi_heap.c",   # CAP-1: the pool LVGL allocates from, on ESP-IDF's multi_heap
    "plugin/host/board/host_board.c",
    "plugin/host/render/fb_format.h",   # the host renderers' flush and draw buffer, in the board's format
    "plugin/host/lv_host_pool.h",   # CAP-1: the host LVGL's pool size, as the board's sdkconfig sets the panel's
]

# What the port may name, and nothing else. Prefixes for the four families
# that are the port by definition - a display, an input device, the tick,
# and the area a flush is handed - and then exact names, because `lv_event_`
# as a prefix would grant every widget event in LVGL to a file that needs
# three display ones.
PORT_PREFIXES = ("lv_display_", "LV_DISPLAY_", "lv_indev_", "LV_INDEV_",
                 "lv_tick_", "lv_area_", "LV_COLOR_FORMAT_")
PORT_NAMES = {
    "lv_init", "lv_deinit",
    "lv_timer_handler", "LV_NO_TIMER_READY",
    # Registered through lv_display_add_event_cb: these three are display
    # events, not widget events. HW-15 rounds an invalidated area in one of
    # them, which is a bus fact and cannot be a document's business.
    "lv_display_add_event_cb", "lv_event_t", "lv_event_get_param",
    "LV_EVENT_INVALIDATE_AREA", "LV_EVENT_REFR_READY", "LV_EVENT_REFR_START",
    # HW-23. Sizing the EPD draw buffer before lv_display_set_buffers() -
    # LVGL's own I1 (1bpp) row layout is packed, not width*bytes-per-pixel,
    # so the port asks LVGL for it rather than hand-deriving a stride LVGL
    # itself would silently disagree with. Buffer sizing, same family as
    # lv_display_set_buffers() and LV_COLOR_FORMAT_* above it, not a draw
    # call - nothing is rendered here.
    "lv_draw_buf_width_to_stride",
    # A display's colour format and an indexed one's palette in front of the pixels a flush hands over.
    "lv_color_format_t", "LV_COLOR_INDEXED_PALETTE_SIZE", "lv_color32_t",
    # lvhook/lv_assert_hook.c: how LVGL dies on a failed assert (restart, not a freeze), the pool it reports.
    "LV_ASSERT_HANDLER", "lv_mem_monitor", "lv_mem_monitor_t",
    # lv_host_pool.h: the pool a 64-bit host brings LVGL up with, so it admits what a board admits (CAP-1).
    "LV_MEM_SIZE",
    # lvhook/lv_mem_core_multi_heap.c: LVGL's custom allocator core (LV_STDLIB_CUSTOM) and the build options it refuses without.
    "lv_mem_init", "lv_mem_deinit", "lv_malloc_core", "lv_realloc_core", "lv_free_core", "lv_mem_monitor_core",
    "lv_mem_test_core", "lv_result_t", "LV_RESULT_OK", "LV_RESULT_INVALID", "LV_ASSERT_MALLOC",
    "LV_MEM_POOL_INCLUDE", "LV_MEM_POOL_ALLOC", "LV_MEM_POOL_BYTES",
    "LV_USE_STDLIB_MALLOC", "LV_STDLIB_CUSTOM", "LV_USE_OS", "LV_OS_NONE",
}

# Host tests whose LVGL names are how they reach what a build carries, not a use of LVGL.
DOUBLE = [
    "panel/test/test_rast_units.c",  # UI-181: two threads each draw into a layer of their own, which takes lv_layer_t and a draw buffer
    # The harness the faked-tree tests shared; the engine's C tests (UI-58's expand, scope and templates, UI-59's shapes,
    # UI-5's snap and scroll room) moved to lumilang-engine's host/test, outside this scan.
    "panel/test/lumilang_test_util.h",
    # UI-157: lumilang_test_util.h's successor on the records build, the board its host tests run on: the real host
    # LVGL brought up as a port brings it up, the document read back only through lumilang_dump's records.
    "panel/test/lumilang_records_rig.c",
    "panel/test/test_panel_keys.c",  # HW-144: the tick panel_keys.c reads, stubbed, so a key press runs with no LVGL
    "panel/test/keys_shim/lvgl.h",  # HW-144: the three LVGL names panel_keys.c's headers need, declared for that test alone
    "panel/test/blend_floor.c",  # UI-190: the four LVGL names the cut blend kernels read, declared so they build on the host alone
    "panel/test/test_control_health.c",  # DEV-12: the LVGL pool figures ctrl_health() reads, faked so the cut builds on the host alone
    "panel/test/test_wifi_picker.c",  # PROV-3: the LVGL timers ui_wifi.c runs its scan and join on, faked so the picker runs with no LVGL
]

# lv_font_conv writes its own command line into the banner, so a hand-written file cannot claim to be generated.
GENERATED_MARK = "--format lvgl"

# LVGL itself is what these measure or test, so no day comes on which they stop naming it.
BENCHMARK = [
    "panel/test/lvglcmp/cmp_main.c",
    "panel/test/lvglcmp/cmp_tree.c",
    "panel/test/lvglcmp/arm_lumilang.c",
    "panel/test/lvglcmp/arm_raw.c",
    "panel/test/lvglcmp/arm_lvgl.c",   # the suite's LVGL arm
    "panel/test/lvglcmp/cmp_peak.c",   # reads LVGL's pool for the combined peak
    "panel/test/lvglcmp/ram_peak.h",   # the same on a chip, for the comparison page's RAM programs
    "panel/test/lvglcmp/versus/drawing/arm_draw.c",
    # The widget screens of the same harness (CAP-3): LVGL's own widgets and pointer indev are what the stock arm is.
    "panel/test/lvglcmp/widgets_lumilang.c",
    "panel/test/lvglcmp/widgets_native.c",
    "panel/test/lvglcmp/touch_pointer.c",
    # The flash comparison app (flashcompare): LVGL linked on a chip, raw and behind LumiLang, is its subject.
    "panel/test/lvglcmp/chip/main/chip_main.c",
    "panel/test/lvglcmp/chip/main/raw_tier.c",
    # The comparison page's screens and programs (versus/versus.py): LVGL in C and in XML is one of the two things compared.
    "panel/test/lvglcmp/versus/screens/arm_three.c",
    "panel/test/lvglcmp/versus/screens/screens.c",
    "panel/test/lvglcmp/versus/screens/ground.h",
    "panel/test/lvglcmp/versus/climate/arm_climate.c",
    "panel/test/lvglcmp/versus/climate/climate.c",
    "panel/test/lvglcmp/versus/climate/climate.h",
    "panel/test/lvglcmp/versus/climate/climate_shared.c",
    "panel/test/lvglcmp/versus/climate/climate_values.c",
    "panel/test/lvglcmp/versus/climate/climate_xml.c",
    "panel/test/lvglcmp/versus/flash/fair_common.h",
    "panel/test/lvglcmp/versus/flash/lumilang/fair_main.c",
    "panel/test/lvglcmp/versus/flash/xml94/main/fair_lvgl.c",
    # Measures nothing, but by the same argument: LVGL as patched (panel/main/patches/lvgl/) is its subject.
    "panel/test/test_lvgl_patches.c",
    # The blend and recolour paths of LVGL itself, drawn against goldens, are its subject (UI-176).
    "panel/test/test_lvgl_paths.c",
    # LVGL's own I1 draw buffer, palette first, is its subject (HW-23).
    "panel/test/test_epd_frame.c",
    # LVGL's own invalidation and refresh are what it counts (UI-92).
    "plugin/host/render/host_inval.inc",
    # LVGL's own RGB565 blend loops are what it compares the vector ones against (UI-95).
    "panel/test/blend_pie/main/test_blend_pie.c",
    # The engine's own blend loops, cut out whole and priced a pixel, take lv_opa_t, LV_OPA_* and the S3 blend hooks of the build they are cut from (UI-188).
    "panel/test/blend_cost/main/blend_cost.c",
    # LVGL's own pool, as patched, is what it sizes and reads back with lv_mem_monitor (HW-55).
    "panel/test/pool_s3/main/test_pool_s3.c",
]

# --- the ratchet -----------------------------------------------------------

# Every file in the bound projects that breaks the rule today, with why it
# is not in one of the classes above and the route that takes it off the
# list. Retiring a `migrate` entry is two edits - delete the line, decrement
# the number below - and the check will not let it be only one of them: an
# entry whose file no longer names LVGL fails.
#
# The list can only get shorter. A new file here is a diff that says out
# loud that the fleet's rendering boundary was widened.
MIGRATE = "migrate"   # the file keeps its job and stops naming LVGL
DELETE = "delete"     # the file stops existing, once lumilang covers its work

ALLOW = {
    # The panel's own screens. UI-10 says these are documents; they are
    # LVGL. The largest and most valuable group to migrate, and the one
    # this contract was really asked for.
    "panel/main/ui_wifi.c": (MIGRATE,
        "the provisioning screens are lumilang documents (UI-10); what is left "
        "is scan and join timers, a screen-identity check and LV_SYMBOL_* "
        "codepoints"),
    "panel/main/ui_settings.c": (MIGRATE,
        "the settings sheet, built widget by widget (UI-10); the body is "
        "already a lumilang document and what is left is the lv_layer_top() "
        "holder around it"),

    # System chrome the core draws. UI-6 says the way out of an app belongs
    # to the system, and today the system draws it with lv_obj_create()
    # rather than by rendering a document of its own.
    "panel/main/navbar.c": (MIGRATE,
        "the navigation bar draws itself in LVGL rather than in lumilang (UI-6)"),
    "panel/main/fps_overlay.c": (MIGRATE,
        "the debug FPS chart counts the display's refreshes and draws an "
        "lv_chart directly (UI-33) - LumiLang has no chart node kind, and this "
        "is a debug overlay rather than something a document renders, the "
        "same class as navbar.c one line up"),

    # Boot and the control channel.
    "panel/main/main.c": (MIGRATE,
        "the boot check reads lv_screen_active() to learn whether the first "
        "render was refused - lumilang.h documents this caller by name (DEV-9); "
        "13 of its 15 sites are already port-legal"),
    "panel/main/ctrl_channel.c": (MIGRATE,
        "walks the built tree and injects synthetic input for the control "
        "channel, rather than asking lumilang_dump for either"),
    "panel/main/panel_confirm.c": (MIGRATE,
        "the board-settings test (HW-73) puts its picture up as a lumilang overlay document and hears every pointer "
        "press, hit or miss, through a lumilang input filter, but turns its point with lv_display_rotate_point() and "
        "runs on an lv_timer; migrates once lumilang has a timer of its own"),
    "panel/main/confirm_pattern.c": (MIGRATE,
        "the board-settings test's picture (HW-73, HW-106) is a lumilang document, but it measures its lines with "
        "lv_text_get_size() to pick the fonts that fit its band; "
        "migrates once lumilang.h can say how high a text sets in a role"),

    # The host tiers. plugin/host/board/ is the port and is above; these
    # are the tiers that drive a built tree from outside it.
    "plugin/host/render/host_render.c": (MIGRATE,
        "tier 2 brings LVGL up itself and then walks the tree it rendered; "
        "20 of its 32 sites are already port-legal, so it reclassifies into "
        "the port once the walk goes"),
    "plugin/host/os/host_scenario.c": (MIGRATE,
        "a scenario finds and taps widgets by walking lv_obj_t children"),
    "plugin/host/os/host_os.c": (MIGRATE,
        "reports pool state and forces a refresh between scenario steps"),
    "plugin/host/os/host_os_env.c": (MIGRATE,
        "reads lv_mem_monitor() for the harness's own environment report"),
    # Route 2. These come off the list by being deleted rather than by being
    # migrated - which is a thing an allowlist should be able to say, and
    # the reason the two counts below are separate. Ranked by how much LVGL
    # each takes with it, they are also lumilang's coverage roadmap.
    "panel/main/panel_gesture.c": (DELETE,
        "the gesture overlay and edge strips draw themselves in LVGL (UI-3); "
        "the largest crossing in the tree and the one genuinely blocked - the "
        "drawing half goes when lumilang has a named system layer and declared "
        "transitions, and the recogniser remnant reclassifies into the port"),
}

# Both counts change only by an edit here. `migrate` is owed by the files' owners, `delete` waits on what LumiLang can draw.
EXPECTED_MIGRATE = 12
EXPECTED_DELETE = 1

INCLUDE = re.compile(r'^\s*#\s*include\s+[<"]([^>"]+)[>"]', re.M)
LVHEADER = re.compile(r'(^|/)(lvgl|lv_[a-z0-9_]+)\.h$')
SYMBOL = re.compile(r'\b(lv_[a-z0-9_]+|LV_[A-Z0-9_]+)\b')


def strip_comments(text):
    """csource.blank_c_comments_and_strings (tools/) - one pass blanks
    comments and string/char literals together; see that module's
    docstring for why (lizard's own tokenizer, not a hand-rolled regex)."""
    return csource.blank_c_comments_and_strings(text)


def under(rel, prefixes):
    return any(rel.startswith(p) for p in prefixes)


def sources():
    for r in ROOTS:
        base = ROOT / r
        if not base.exists():
            continue
        for f in sorted(base.rglob("*")):
            if f.suffix not in SUFFIXES or not f.is_file():
                continue
            if SKIP & set(f.relative_to(ROOT).parts):
                continue
            yield f


def lvgl_use(f):
    """(headers included, symbols named), comments never counted."""
    raw = f.read_text(errors="replace")
    body = strip_comments(raw)   # comments AND strings gone in one pass
    heads = [i for i in INCLUDE.findall(body) if LVHEADER.search(i)]
    syms = set(SYMBOL.findall(body))
    return heads, syms


def port_names_outside_surface(relative_path, symbols, fail):
    loose = sorted(symbol for symbol in symbols
                   if not symbol.startswith(PORT_PREFIXES)
                   and symbol not in PORT_NAMES)
    if loose:
        fail(f"{relative_path} is the port and names {loose}. Bringing LVGL up "
             f"is a display, an input device, a tick and the timer "
             f"loop, and that list is at the top of this file. "
             f"Anything else belongs behind lumilang, or the port's "
             f"surface grows here first - an exception with no width "
             f"is not a boundary.")


def unlisted_lvgl_use(relative_path, heads, symbols, fail):
    what = (f"includes {heads[0]}" if heads
            else f"names {sorted(symbols)[:4]}")
    fail(f"{relative_path} {what}. LVGL is the renderer's dependency, not the "
         f"panel's: a document arrives, lumilang lays it out, and "
         f"nothing above lumilang needs lv_obj_create() to exist "
         f"(UI-20). Render it from a lumilang document, or ask lumilang.h "
         f"for what you need. If it is genuinely the port, the "
         f"double, or generated, say which at the top of this file; "
         f"if it is none of those, it is a new exception and goes in "
         f"ALLOW with its reason and the count raised - which is a "
         f"diff that says the fleet's rendering boundary got wider.")


def stale_allow_entries(seen_allow, fail):
    """An ALLOW entry that is no longer true fails, so the list ratchets down instead of permitting.

    A `delete` entry whose file is gone has succeeded: it is returned as retired, not failed, and grants nothing.
    """
    retired = []
    for rel in sorted(set(ALLOW) - seen_allow):
        route, _ = ALLOW[rel]
        expected = EXPECTED_MIGRATE if route == MIGRATE else EXPECTED_DELETE
        name = "EXPECTED_MIGRATE" if route == MIGRATE else "EXPECTED_DELETE"
        if not (ROOT / rel).exists():
            if route == DELETE:
                retired.append(rel)
                continue
            fail(f"ALLOW names {rel} on the migrate route and it is not in "
                 f"this tree. A file that moved takes its exception with it "
                 f"or loses it; either way the line here is now a grant "
                 f"nobody meant to renew. If it was deleted rather than "
                 f"moved, then its route was `delete` and the line should "
                 f"have said so before it went.")
        else:
            fail(f"{rel} no longer names LVGL and is still in ALLOW. Delete "
                 f"the line and set {name} to {expected - 1}. A stale "
                 f"exception is worse than none, because it is the reason "
                 f"nobody looks again.")
    return retired


def allow_counts_match(fail):
    listed = {r: sum(1 for route, _ in ALLOW.values() if route == r)
              for r in (MIGRATE, DELETE)}
    for route, expect, name in ((MIGRATE, EXPECTED_MIGRATE, "EXPECTED_MIGRATE"),
                                (DELETE, EXPECTED_DELETE, "EXPECTED_DELETE")):
        if listed[route] != expect:
            fail(f"ALLOW lists {listed[route]} {route} entries and this file "
                 f"expects {name} = {expect}. The list may only shrink: if a "
                 f"file retired, lower the number in the same diff; if the "
                 f"boundary really has to widen, raise it and say why in the "
                 f"commit.")


def named_classes_exist(fail):
    for rel in RENDERER + PORT + BENCHMARK + [d for d in DOUBLE
                                              if not d.endswith("/")]:
        if not (ROOT / rel).exists():
            which = ("renderer" if rel in RENDERER else
                     "port" if rel in PORT else
                     "benchmark" if rel in BENCHMARK else "double")
            fail(f"{rel} is named as the {which} and is not in this tree. A "
                 f"class with no file behind it is an argument nobody can "
                 f"check.")


def check(fail):
    renderer, port, double, generated, benchmark = [], [], [], [], []
    allowed = {MIGRATE: {}, DELETE: {}}
    seen_allow = set()

    for f in sources():
        rel = f.relative_to(ROOT).as_posix()
        heads, syms = lvgl_use(f)
        if not heads and not syms:
            continue

        if rel in RENDERER:
            renderer.append(rel)
        elif rel in PORT:
            port.append(rel)
            port_names_outside_surface(rel, syms, fail)
        elif under(rel, DOUBLE):
            double.append(rel)
        elif rel in BENCHMARK:
            benchmark.append(rel)
        elif GENERATED_MARK in f.read_text(errors="replace")[:4096]:
            generated.append(rel)
        elif rel in ALLOW:
            allowed[ALLOW[rel][0]][rel] = len(syms)
            seen_allow.add(rel)
        else:
            unlisted_lvgl_use(rel, heads, syms, fail)

    retired = stale_allow_entries(seen_allow, fail)
    allow_counts_match(fail)
    named_classes_exist(fail)

    print(f"render boundary: {len(renderer)} renderer file(s), {len(port)} "
          f"port file(s), {len(double)} double, {len(generated)} generated, "
          f"{len(benchmark)} benchmark")
    report(allowed, retired)


def report(allowed, retired):
    """What the ledger says out loud, on every run, passing or not.

    Two populations in two sets of words, because a `delete` line is not debt
    owed by whoever owns the file. Each carries its file count - the gate,
    which cannot move until a file reaches zero - and the LVGL names still
    behind it, which is the gauge that can: the file count reads exactly the
    same whether an entry holds thirty names or nine. Names per file, summed
    rather than unioned, so one file dropping a name another still uses reads
    as the progress it is.
    @req UI-20
    """
    print(f"migrate: {len(allowed[MIGRATE])} file(s) and "
          f"{sum(allowed[MIGRATE].values())} name(s) still speak LVGL and "
          f"should stop (expected {EXPECTED_MIGRATE}) - work owed by whoever "
          f"owns the file, and it can start today")
    for rel in sorted(allowed[MIGRATE]):
        print(f"  {rel} ({allowed[MIGRATE][rel]}): {ALLOW[rel][1]}")

    print(f"delete: {len(allowed[DELETE])} file(s) and "
          f"{sum(allowed[DELETE].values())} name(s) wait on lumilang coverage "
          f"before they can be removed (expected {EXPECTED_DELETE}) - a lumilang "
          f"coverage gap, not debt owed by the file's owner, and starting "
          f"these early entrenches a file that is scheduled to go")
    for rel in sorted(allowed[DELETE]):
        print(f"  {rel} ({allowed[DELETE][rel]}): {ALLOW[rel][1]}")

    if retired:
        print(f"retired: {len(retired)} delete-route file(s) are gone. Remove "
              f"their lines and set EXPECTED_DELETE to "
              f"{EXPECTED_DELETE - len(retired)}.")
        for rel in retired:
            print(f"  {rel}")


def main():
    bad = []
    check(bad.append)
    for msg in bad:
        print("\nFAIL " + msg)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
