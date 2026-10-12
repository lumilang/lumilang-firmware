#!/usr/bin/env python3
"""Show every check in test_lumilang_action.c failing before it is believed.

    python3 panel/test/redcheck_lumilang_action.py

This is not part of the suite; it is the evidence FOR the suite, and it is in
the tree rather than in a report because a claim that a check was once seen red
is worth nothing if nobody can take it again.

For each named behaviour, it breaks lumilang/engine/lumilang_action.inc,
lumilang_build.inc or lumilang_look.inc at exactly the line that decides that
behaviour, runs test_lumilang_action.py, records what went red, and puts the file back. A check
that stays GREEN while the code it claims to be about is broken is a check that
is not looking at what its name says, and this prints `NOT RED` and exits
non-zero when it finds one.

It is deliberately not in CI, because it rewrites source files in the working
tree. What it restores is the BYTES IT READ at the start, not `git checkout --`
of the last commit: uncommitted work in those files is exactly what
somebody is most likely to be running this over, and a restore that threw it
away would make the tool dangerous to reach for at the moment it is most
useful. The restore is in a `finally`, so it also happens on Ctrl-C.

It will not start unless the suite is green first: a mutation that turns a red
suite red proves nothing.

Why this exists at all: ten checks in this repository have now been found
reporting success without observing what they claimed, and one of them was
lumilang/test_lumilang.py passing for free. A suite of assertions nobody has watched
fail is worse than no suite, because it reads as coverage.
"""
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
ACT = ROOT / "lumilang" / "engine" / "lumilang_action.inc"
BLD = ROOT / "lumilang" / "engine" / "lumilang_build.inc"
LOK = ROOT / "lumilang" / "engine" / "lumilang_look.inc"

# (label, [(file, old, new), ...])
MUTATIONS = [
    # A pressed look owns no LVGL transition (UI-66), so these two put one back.
    ("a class's or inline style's pressed look puts no LVGL transition on the node", [
        (LOK, "    for (int i = 0; i < c->n_cls; i++) look_list(c, n, lumiv_get(cls_node(c, i), LUMIK_WHILE));",
              "    for (int i = 0; i < c->n_cls; i++) look_list(c, n, lumiv_get(cls_node(c, i), LUMIK_WHILE));\n"
              "    if (c->n_cls) lv_obj_set_style_transition(n->obj, NULL, LV_PART_MAIN | LV_STATE_PRESSED);")]),
    ("the node's own `while` pressed look puts no LVGL transition on it", [
        (LOK, "    look_list(c, n, P(c, node, LUMIK_WHILE));",
              "    look_list(c, n, P(c, node, LUMIK_WHILE));\n"
              "    if (lumiv_ok(P(c, node, LUMIK_WHILE))) lv_obj_set_style_transition(n->obj, NULL, LV_PART_MAIN | LV_STATE_PRESSED);")]),
    ("the tap verb is found by which callback is registered", [
        (ACT, "    if (tap) *tap = event_user_data(obj, on_tap);",
              "    if (tap) *tap = event_user_data(obj, on_change);")]),
    ("a node carrying a verb is made clickable", [
        (BLD, "    if (tap || hold) {", "    if (0 && (tap || hold)) {")]),
    # The negatives: a reader that invented an answer would pass every "carries
    # none" check in the suite, so each fallback is made to lie in turn.
    ("lumilang_node_verbs() does not invent a verb", [
        (ACT, "    if (tap) *tap = event_user_data(obj, on_tap);\n"
              "    if (change) *change = event_user_data(obj, on_change);",
              '    (void) obj;\n    if (tap) *tap = "stray";\n    if (change) *change = "stray";')]),
    ("lumilang_node_hold_verb() does not invent one", [
        (ACT, "    return event_user_data(obj, on_hold);",
              '    return event_user_data(obj, on_hold) ? event_user_data(obj, on_hold) : "stray";')]),
    ("lumilang_node_note() does not invent one", [
        (ACT, "    return event_user_data(obj, note_carrier);",
              '    return event_user_data(obj, note_carrier) ? event_user_data(obj, note_carrier) : "stray";')]),
    ("a `set` that emitted anything would be caught", [
        (ACT, "    return NULL;   /* `set`: apply_set() */",
              '    return "stray";   /* `set`: apply_set() */')]),
    ("an unresolvable `emit` that emitted anything would be caught", [
        (ACT, '        LUMILOG(W, 9, "emit resolves to no verb");\n'
              "        c->rep->ignored_props++;\n"
              "        return NULL;",
              '        LUMILOG(W, 9, "emit resolves to no verb");\n'
              "        c->rep->ignored_props++;\n"
              '        return "stray";')]),
    ("a nav that reported itself unread would be caught", [
        (ACT, '        const char *verb = names_printf(c->names, "nav.%.*s", (int) len, sp);',
              "        c->rep->ignored_props++;\n"
              '        const char *verb = names_printf(c->names, "nav.%.*s", (int) len, sp);')]),
    ("a hold is registered once", [
        (BLD, "    if (hold) lv_obj_add_event_cb(o, on_hold, LV_EVENT_LONG_PRESSED, (void *) hold);",
              "    if (hold) lv_obj_add_event_cb(o, on_hold, LV_EVENT_LONG_PRESSED, (void *) hold);\n"
              "    if (hold) lv_obj_add_event_cb(o, on_hold, LV_EVENT_LONG_PRESSED, (void *) hold);")]),
    ("the hold verb is found by its own callback", [
        (ACT, "    return event_user_data(obj, on_hold);",
              "    return event_user_data(obj, on_tap);")]),
    ("a note is hung on the widget", [
        (BLD, "    if (note) lv_obj_add_event_cb(o, note_carrier, LV_EVENT_DELETE, (void *) note);",
              "    (void) note; (void) o;")]),
    ("an empty note is not a note", [
        (BLD, "    const char *note = nlen ? name_of(c, nt) : NULL;",
              "    const char *note = name_of(c, nt);\n    (void) nlen;")]),
    ("a nav target is prefixed", [
        (ACT, '        const char *verb = names_printf(c->names, "nav.%.*s", (int) len, sp);',
              '        const char *verb = names_printf(c->names, "%.*s", (int) len, sp);')]),
    ("a refused `set` is counted", [
        (BLD, '        LUMILOG(W, 11, "set: only the screen\'s own document writes local state; ignored");\n'
              "        c->rep->ignored_props++;",
              '        LUMILOG(W, 11, "set: only the screen\'s own document writes local state; ignored");')]),
    ("an `emit` that resolves to nothing is counted", [
        (ACT, '        LUMILOG(W, 9, "emit resolves to no verb");\n'
              "        c->rep->ignored_props++;",
              '        LUMILOG(W, 9, "emit resolves to no verb");')]),
    ("a bound `emit` is resolved against the state", [
        (ACT, "        lumiv_t v = bound(c, emit);", "        lumiv_t v = emit;")]),
    ("a document with no `components` spells its names as written, `/verb` included", [
        (ACT, "    return !c->scopes->rewrites || (!s && !slash);",
              "    (void) c;\n    return !s && !slash;")]),
    ("a name already in the arena is returned, not copied again", [
        (ACT, "        if (!strcmp(n->buf + at, s)) return n->buf + at;",
              "        if (0 && !strcmp(n->buf + at, s)) return n->buf + at;")]),
    ("...and two different names are two different slots", [
        (ACT, "    const char *out = n->buf + n->at;", "    const char *out = n->buf;")]),
    ("an id reaches the widget as its user data", [
        (BLD, "    if (id) lv_obj_set_user_data(o, (void *) id);",
              "    (void) id; (void) o;")]),
    # `(void) c` and `(void) kind` rather than deleting the lines: -Werror
    # turns an unused parameter into a build failure, and a mutation that does
    # not compile observes nothing.
    ("a key this renderer does not read is counted", [
        (ACT, "            c->rep->ignored_props++;\n"
              '            LUMILOG(W, 12, "\'%.*s\' on a %s is not read here",',
              "            (void) c;\n"
              '            LUMILOG(W, 12, "\'%.*s\' on a %s is not read here",')]),
    ("...and a key it does read is not counted", [
        (ACT, "        bool read = key > LUMIK_UNKNOWN && key < LUMIK__COUNT\n"
              "                 && (KNOWN_KINDS[key] & kind) != 0;",
              "        bool read = false; (void) kind;")]),
    ("`columns` on a col is reported by build()", [
        (BLD, '        LUMILOG(W, 34, "\'columns\' on a %.*s is not read here; it is a row\'s",\n'
              "                 (int) tlen, tname);\n"
              "        c->rep->ignored_props++;",
              '        LUMILOG(W, 34, "\'columns\' on a %.*s is not read here; it is a row\'s",\n'
              "                 (int) tlen, tname);")]),
    ("`span` outside a grid is reported by build()", [
        (BLD, '        LUMILOG(W, 40, "\'span\' on a child of a %s: only a grid has cells",\n'
              '                 pflow == FLOW_ROW ? "row" : pflow == FLOW_COL ? "col" : "non-container");\n'
              "        c->rep->ignored_props++;",
              '        LUMILOG(W, 40, "\'span\' on a child of a %s: only a grid has cells",\n'
              '                 pflow == FLOW_ROW ? "row" : pflow == FLOW_COL ? "col" : "non-container");')]),
]


def run():
    """(returncode, stdout, stderr). The three are kept apart because a
    mutation that will not COMPILE also exits non-zero, and counting that as
    "the suite went red" would be the exact self-deception this file exists to
    prevent - it proves the compiler works, not that the check is looking at
    anything. A build failure is reported as a broken mutation."""
    p = subprocess.run([sys.executable, str(ROOT / "panel" / "test" / "test_lumilang_action.py")],
                       capture_output=True, text=True, errors="replace")  # a mutated build can print non-UTF-8
    return p.returncode, p.stdout, p.stderr


ORIGINAL = {p: p.read_text() for p in (ACT, BLD, LOK)}


def restore():
    for path, text in ORIGINAL.items():
        if path.read_text() != text:
            path.write_text(text)


def break_it(edits):
    """Apply one mutation's edits, or say why it could not be applied.

    A site that matches twice is not a mutation of a known line, it is a
    mutation of whichever of two lines came first - so the evidence would be
    about something nobody chose. Earlier edits of the same mutation stay
    written; restore() puts them back either way."""
    for path, old, new in edits:
        src = path.read_text()
        if src.count(old) != 1:
            return (f"the mutation site is not unique in {path.name} "
                    f"({src.count(old)} matches)")
        path.write_text(src.replace(old, new))
    return None


def report(label, rc, out, err, seen):
    """What one broken line proved, and True if it proved nothing.

    BROKEN MUTATION IS NOT `NOT RED`, and keeping them apart is the whole
    reason this reads stdout and stderr separately. A mutation that does not
    COMPILE also exits non-zero, and counting that as "the suite went red"
    would be the exact self-deception this file exists to prevent: it proves
    the compiler works, not that any check is looking at anything."""
    fails = [x.strip() for x in out.splitlines() if x.strip().startswith("FAIL")]
    summary = out.strip().splitlines()[-1] if out.strip() else ""
    if not summary:
        print(f"!! BROKEN MUTATION  {label}\n"
              f"   it did not build, so nothing was observed:\n"
              f"   {err.strip().splitlines()[-1] if err.strip() else '(no output)'}\n")
        return True
    if rc == 0:
        print(f"!! NOT RED  {label}\n   {summary}\n")
        return True
    print(f"RED  {label}")
    for x in fails:
        print(f"     {x}")
        # Split on the suite's own separator and not on ":", which several
        # check names contain - counting those as two different checks would
        # overstate the coverage this file exists to establish.
        name = x[len("FAIL  "):]
        for sep in (": got ", ": want "):
            name = name.split(sep)[0]
        seen.add(name.strip())
    print(f"     {summary}\n")
    return False


def main():
    rc, out, err = run()
    if rc:
        print("the suite is not green before any mutation; stopping")
        print(out, err)
        return 2
    print(f"green baseline: {out.strip().splitlines()[-1]}\n")

    bad = 0
    seen = set()
    for label, edits in MUTATIONS:
        why = break_it(edits)
        if why:
            print(f"!! {label}: {why} - the evidence would be wrong\n")
            bad += 1
        elif report(label, *run(), seen):
            bad += 1
        restore()

    rc, out, err = run()
    print(f"green again: {out.strip().splitlines()[-1]}")
    print(f"{len(seen)} distinct check(s) have been seen failing")
    if bad:
        print(f"\n{bad} mutation(s) proved nothing")
    return 1 if bad or rc else 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    finally:
        restore()
