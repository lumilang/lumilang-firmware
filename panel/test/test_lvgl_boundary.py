#!/usr/bin/env python3
"""
test_lvgl_boundary — LVGL is not thread-safe: every lv_* call must happen on
the LVGL task (main.c's lvgl_task) or be deferred to it via a flag serviced
in ctrl_service(). panel/main/ctrl_channel.c already follows that rule for
most verbs (s_scroll_pending, s_tree_requested, s_health_requested, ...) -
this proves every OTHER task or callback entry point, in panel/main/ and in
a plugin's own verb handler, never reaches an lv_* call some other way. Same
static-check shape plugin/test/test_boundaries.py already uses for the
plugin boundary. @req CI-11

Zero runtime cost: a build/CI-time check, never run on a device. It is a
static approximation of the call graph (NON_LVGL_ENTRY_POINTS below): sound
against everything reachable through a named C function call, blind to
anything reached only through a function pointer (an LVGL event callback
table, a capability dispatch table). Nothing in this codebase reaches lv_*
that way today (checked by hand); this stays true only for as long as that
does.

Caught two real, live violations before this landed: ctrl_channel.c's
health_log_cb() (issue #383) and its HEALTH/MEM/INFO verbs (issue #429) -
both fixed alongside this check, the same day. requirements/CI-11.md has
the guarantee this enforces.

Usage: python3 panel/test/test_lvgl_boundary.py [--verbose]
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
PANEL_MAIN = ROOT / "panel" / "main"
PLUGIN_DIRS = ROOT / "plugin" / "plugins"

# --- the entry-point registry --------------------------------------------
# Every task body / esp_timer callback / plugin verb handler that does NOT
# run on the LVGL task, by hand - the same "short list that grows rarely"
# shape test_boundaries.py already uses for plugin names. main.c's
# lvgl_task itself is deliberately absent: it is the one task allowed to
# call lv_* directly, and ctrl_service() (called from inside its loop) is
# where every deferred flag actually gets serviced - walking from there
# would just rediscover the sanctioned calls as violations.
NON_LVGL_ENTRY_POINTS = {
    ("panel/main/panel_display.c", "touch_task"): "touch input FreeRTOS task",
    ("panel/main/panel_setup.c", "setup_task"): "first-boot setup FreeRTOS task",
    ("panel/main/panel_ota.c", "watch_task"): "OTA manifest watcher FreeRTOS task",
    ("panel/main/panel_ota.c", "ota_task"): "OTA apply FreeRTOS task",
    ("panel/main/panel_mqtt_log.c", "pub_task"): "MQTT log publisher FreeRTOS task",
    ("panel/main/panel_wifi.c", "scan_task"): "Wi-Fi scan FreeRTOS task",
    ("panel/main/sim_control.c", "reader_task"): "bench/QEMU console reader FreeRTOS task",
    ("panel/main/ctrl_channel.c", "release_cb"): "esp_timer callback (tap_release)",
    ("panel/main/ctrl_channel.c", "swipe_cb"): "esp_timer callback (swipe_step)",
    ("panel/main/ctrl_channel.c", "health_log_cb"): "esp_timer callback (health_log)",
    ("panel/main/ctrl_channel.c", "ctrl_feed"):
        "control-channel line entry point - fed by reader_task and, over "
        "MQTT, by a capability dispatch task; never the LVGL task",
    # Plugin verb handlers, registered via cap_control_register() and
    # answered on whichever task fed the line - the console reader on the
    # bench, or a capability dispatch task over MQTT/network. Never the
    # LVGL task, the same reasoning as ctrl_feed() above.
    ("plugin/plugins/net-scan/net_scan.c", "handle"):
        "net-scan plugin verb handler (SCOPE/DISCOVER/PING/PORTSCAN)",
    ("plugin/plugins/cap-contract/cap_contract_plugin.c", "handle"):
        "cap-contract plugin verb handler (CONTRACT)",
    ("plugin/plugins/net-agent/net_agent.c", "handle"):
        "net-agent plugin verb handler (NET/DNS/SSDP/OPEN/SEND/STREAM/"
        "RECV/CLOSE/UDP/HTTPS)",
}

# lv_* calls LVGL's own docs name as safe from any task/ISR. Kept short and
# cited, not a blanket escape hatch - one entry today.
LVGL_SAFE_ANYWHERE = {"lv_tick_inc"}

C_KEYWORDS = {
    "if", "for", "while", "switch", "return", "sizeof", "do", "else",
    "defined", "static_assert", "typedef", "struct", "union", "enum",
}

CALL_RE = re.compile(r"\b([A-Za-z_]\w*)\s*\(")

# Comments and string/char literals, blanked (not deleted, so line numbers
# stay correct) before CALL_RE ever runs. Without this, a call graph built
# by matching `\bname\s*\(` treats a function name mentioned in prose -
# "without ever running app_main() on the bad image", found for real in
# panel_ota.c while building this - as a call, and follows it as if it
# were code.
#
# A third near-identical copy of this triad: plugin/test/test_boundaries.py
# (strip_c) and lumilang/test_render_boundary.py (strip_comments/strip_strings)
# each have their own. This one is the most correct of the three (adds
# char-literal handling, blanks to spaces rather than deleting, so offsets
# survive) - a real consolidation candidate, deliberately not attempted
# here since it would mean editing two other already-shipped files outside
# this check's own scope.
COMMENT_OR_STRING_RE = re.compile(
    r"/\*.*?\*/|//[^\n]*|\"(?:\\.|[^\"\\])*\"|'(?:\\.|[^'\\])*'",
    re.DOTALL,
)


def blank_comments_and_strings(text):
    def repl(m):
        return "".join(c if c == "\n" else " " for c in m.group(0))
    return COMMENT_OR_STRING_RE.sub(repl, text)


def calls_in(body):
    return {c for c in CALL_RE.findall(body) if c not in C_KEYWORDS}


def build_index():
    """(by_file, global_first).

    Function boundaries come from lizard - the same library
    tools/complexcheck.py already trusts for this exact job (comment/string-
    aware, brace-matched, battle-tested) - rather than a second hand-rolled
    regex-plus-brace-counter. Bodies are sliced from the comment/string-
    blanked source by lizard's start_line/end_line, so calls_in() still
    walks blanked text.

    by_file: {relpath: {funcname: (body, line)}} - resolves a call the way
    the compiler does first: within the same translation unit. Needed once
    plugin verb handlers joined the registry, since every one of them is a
    separate TU that happens to name its handler `handle` - three distinct
    static functions, same name, indexed by file so net-scan's `handle`
    can never be mistaken for net-agent's mid-walk.

    global_first: {funcname: (relpath, body, line)} - first definition seen,
    fallback for a genuine cross-file call (panel/main/'s own multi-file
    call graph, as before this file grew a second directory). Not used for
    a name two files both define; by_file already resolved those."""
    try:
        import lizard
    except ImportError:
        sys.exit("test_lvgl_boundary: lizard is not installed (pip install "
                  "-r .github/ci-requirements.txt). Refusing rather than "
                  "reporting a pass it did not measure.")

    by_file = {}
    global_first = {}
    for path in sorted(PANEL_MAIN.glob("*.c")) + sorted(PLUGIN_DIRS.glob("*/*.c")):
        rel = str(path.relative_to(ROOT))
        text = path.read_text()
        blanked = blank_comments_and_strings(text)
        lines = blanked.splitlines(keepends=True)
        funcs = {}
        for fn in lizard.analyze_file(str(path)).function_list:
            if fn.name in C_KEYWORDS:
                continue
            body = "".join(lines[fn.start_line - 1:fn.end_line])
            funcs[fn.name] = (body, fn.start_line)
        by_file[rel] = funcs
        for name, (body, line) in funcs.items():
            if name not in global_first:
                global_first[name] = (rel, body, line)
    return by_file, global_first


def find_lv_violation(entry_file, entry_func, by_file, global_first):
    """DFS from one entry point. Returns a call chain (list of (func, file,
    line)) ending in the first lv_* call reached, or None if clean."""
    start = by_file.get(entry_file, {}).get(entry_func)
    if start is None:
        return f"{entry_func} not found in {entry_file} - registry is stale"
    visited = set()
    stack = [(entry_func, entry_file, start[0], start[1], [])]
    while stack:
        func, cur_file, body, line, chain = stack.pop()
        key = (cur_file, func)
        if key in visited:
            continue
        visited.add(key)
        path = chain + [(func, cur_file, line)]
        for callee in calls_in(body):
            if callee.startswith("lv_") and callee not in LVGL_SAFE_ANYWHERE:
                return path + [(callee, "lvgl", None)]
            # Same-file first: correct for a static function, and the only
            # correct answer when another file defines a same-named one.
            nxt = by_file.get(cur_file, {}).get(callee)
            nxt_file = cur_file
            if nxt is None:
                g = global_first.get(callee)
                if g:
                    nxt_file, nxt = g[0], (g[1], g[2])
            if nxt and (nxt_file, callee) not in visited:
                stack.append((callee, nxt_file, nxt[0], nxt[1], path))
    return None


def main():
    verbose = "--verbose" in sys.argv
    by_file, global_first = build_index()
    problems = []
    for (rel_file, func), desc in sorted(NON_LVGL_ENTRY_POINTS.items()):
        result = find_lv_violation(rel_file, func, by_file, global_first)
        if isinstance(result, str):
            problems.append(f"{rel_file}:{func}: {result}")
            continue
        if result:
            chain = " -> ".join(
                f"{f}({loc}:{ln})" if ln else f"{f}()"
                for f, loc, ln in result
            )
            problems.append(
                f"{rel_file}:{func} ({desc}) reaches an lv_* call without "
                f"deferring to the LVGL task: {chain}\n"
                f"      why this matters: LVGL is not thread-safe - a call "
                f"reached from any task but the LVGL task races the LVGL "
                f"task's own concurrent widget/pool work (issue #383).\n"
                f"      the fix: defer it - set a flag here, service it in "
                f"ctrl_service() on the LVGL task, the pattern "
                f"s_scroll_pending/s_tree_requested/s_health_requested "
                f"already use in panel/main/ctrl_channel.c.\n"
                f"      see requirements/CI-11.md (@req CI-11) for the full "
                f"guarantee this check enforces."
            )
            continue
        if verbose:
            print(f"ok   {rel_file}:{func} ({desc}) - no lv_* reachable")

    if problems:
        print(f"LVGL boundary: {len(problems)} problem(s)\n")
        for p in problems:
            print(f"  {p}")
        return 1
    print(f"LVGL boundary: {len(NON_LVGL_ENTRY_POINTS)} entry point(s) clean")
    return 0


if __name__ == "__main__":
    sys.exit(main())
