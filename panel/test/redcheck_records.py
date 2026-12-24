#!/usr/bin/env python3
"""Show each lumilang host test that runs on the records build failing at the line that decides its claim.

    python3 panel/test/redcheck_records.py [--list] [driver ...]

Evidence for the suite, not part of it: for each claim of a test built with
lumilang_cc.run(records=True), it breaks the engine at the line that decides the claim, runs the test's driver and wants
the claim's own check reported FAIL; then it puts back the bytes it read, in a `finally`. A claim whose check stays green
prints NOT RED, a mutation that does not build BROKEN MUTATION, a claim already failing unmutated NOT GREEN FIRST; each
exits non-zero. Judged per check, so another check's failure neither hides nor fakes a claim's. Not in CI: it rewrites
source files and rebuilds lumilang.c once per claim.
"""
import argparse
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
ENGINE = ROOT / "lumilang" / "engine"
NUMBER, VALUE, SCOPE, LUMILANG = (ENGINE / name for name in ("lumilang_value_number.inc", "lumilang_value.inc", "lumilang_scope.inc",
                                                         "lumilang.c"))
PYTHON, MATH = ENGINE / "lumilang_python.inc", ENGINE / "lumilang_math.h"
BUILD, TREE_READ, TREE_BUILD = (ENGINE / name for name in ("lumilang_build.inc", "lumilang_tree_read.inc",
                                                           "lumilang_tree_build.inc"))
INPUT, KEYS = ENGINE / "lumilang_input.inc", ENGINE / "lumilang_keyboard_math.h"
DRAG, TREE_INPUT = ENGINE / "lumilang_drag.inc", ENGINE / "lumilang_tree_input.inc"
LOCAL, SET, KINDS = ENGINE / "lumilang_local.inc", ENGINE / "lumilang_set.inc", ENGINE / "lumilang_tree_kinds.inc"
DRAG_MATH, ACTION = ENGINE / "lumilang_drag_math.h", ENGINE / "lumilang_action.inc"
TEXT, OTA = ENGINE / "lumilang_text.inc", ROOT / "panel" / "main" / "ota_screen.c"
STAMP, LUMINODE = ENGINE / "lumilang_stamp.inc", ENGINE / "luminode.c"
TREE_ZONE, TREE_DRAG, TREE_FOCUS = (ENGINE / name for name in ("lumilang_tree_input_zone.inc", "lumilang_tree_input_drag.inc",
                                                              "lumilang_tree_focus.inc"))
REPORT, DISPLAY = ENGINE / "lumilang_report.inc", ENGINE / "lumilang_display.inc"
SHAPES, SCENE, TREE_ISLAND = ENGINE / "lumilang_shapes.inc", ENGINE / "lumilang_scene3d.inc", ENGINE / "lumilang_tree_island.inc"
MOTION, PROPERTY, TREE_DOCUMENT = (ENGINE / name for name in ("lumilang_motion.inc", "lumilang_prop.inc",
                                                                "lumilang_tree_document.inc"))
TREE_FIELD, TREE_VALUES, FOCUS = (ENGINE / name for name in ("lumilang_tree_field.inc", "lumilang_tree_values.inc",
                                                             "lumilang_focus.inc"))
LINE_DRAW, LINE_GEOM, FLOW = (ENGINE / name for name in ("lumilang_line_draw.inc", "lumilang_line_geom.inc", "lumilang_flow.inc"))
ROUTE, TREE_ROUTE, TREE_DUMP, TREE_LAYOUT = (ENGINE / name for name in ("lumilang_route.inc", "lumilang_tree_route.inc",
                                                                     "lumilang_tree_dump.inc", "lumilang_tree_layout.inc"))
GLOBAL, TREE_LOOKS = ENGINE / "lumilang_global.inc", ENGINE / "lumilang_tree_looks.inc"
TREE_SCROLL = ENGINE / "lumilang_tree_input_scroll.inc"
TREE, TREE_REFRESH = ENGINE / "lumilang_tree.inc", ENGINE / "lumilang_tree_refresh.inc"
TREE_BOUND, TREE_TOGGLE = ENGINE / "lumilang_tree_values_bound.inc", ENGINE / "lumilang_tree_toggle.inc"
TREE_SHAPES, VALUE_USE = ENGINE / "lumilang_tree_shapes.inc", ENGINE / "lumilang_value_use.inc"
PANEL_GLOBALS, PANEL_TIME = (ROOT / "panel" / "main" / name for name in ("panel_globals.c", "panel_time.h"))
LUMILANG_CC = ROOT / "panel" / "test" / "lumilang_cc.py"   # namecheck: ok the module lumilang_cc.py, by its name

# Edits more than one claim mutates: a load of the same document builds again; a changed document is taken for the
# one up; a patch leaves a bound height, a label's text, as they were.
SAME_DOCUMENT_REBUILT = (LUMILANG, '    if (same_keys() && same_document(doc_json)) {',
                         '    if (0 && same_keys() && same_document(doc_json)) {')
CHANGED_DOCUMENT_KEPT = (LUMILANG, '    return s_doc_owned && len == s_doc_len && fp == s_doc_fingerprint && s_doc_local == s_loading_local;',
                         '    (void) len, (void) fp;\n    return s_doc_owned && s_doc_local == s_loading_local;')
HEIGHT_PATCH_DROPPED = (TREE_BOUND, 'static int tree_bound_height(ctx_t *context, tree_node_t *record, lumiv_t node, bool build)\n{\n    (void) build;',
                        'static int tree_bound_height(ctx_t *context, tree_node_t *record, lumiv_t node, bool build)\n{\n    if (!build) return 0;')
TEXT_PATCH_DROPPED = (TREE_DOCUMENT, '    if (r->bound & TREE_READS_TEXT) moved |= tree_patch_text(c, r, node, relayout);',
                      '    if (0) moved |= tree_patch_text(c, r, node, relayout);')

# driver: [(claim, the text its FAIL line carries (a final newline: the line ends there), [(file, old, new), ...])]
SHAPES_NO_TEMPLATE = (SHAPES, '    unsigned parts = LUMILANG_TEMPLATES ? run_parts(repeat, &nested, &inner) : 0u;\n', '    unsigned parts = run_parts(repeat, &nested, &inner) * 0u;\n')
SHAPES_COMPILE_LOOKUP_LINEAR = [(SCOPE, '        uint16_t middle = (uint16_t) ((low + high) / 2u);\n        LUMILANG_COUNT(s_expr_probes++);', '        uint16_t middle = low;\n        LUMILANG_COUNT(s_expr_probes++);')]
SHAPES_DIRTY_NEW_DROPPED = [(SHAPES, '    if (sh->vis) dirty_add(d, &sh->drawn);\n}', '    if (0 && sh->vis) dirty_add(d, &sh->drawn);\n}')]
SHAPES_DIRTY_OLD_DROPPED = [(SHAPES, '    if (had) dirty_add(d, before);\n', '    if (0 && had) dirty_add(d, before);\n')]
SHAPES_EASED_RECORDABLE = [(SHAPES, '    if (shape->pts_dyn || shape->paint.shadow) return false;   /* a shadow', '    if (shape->paint.shadow) return false;   /* a shadow')]
SHAPES_FLUSH_WHOLE = [(SHAPES, '        lv_area_t a = area_on_screen(&d->a[k], &cc);', '        lv_area_t a = cc;')]
SHAPES_HIDDEN_EVALUATED = [(SHAPES, '    if (sh->hidden && dyn) {   /* nothing more', '    if (sh->hidden && dyn && 0) {   /* nothing more')]
SHAPES_MOVED_KEYS_ALL = [(SHAPES, '        if (h == g->key[i].sig) continue;\n        g->key[i].sig = h;', '        g->key[i].sig = h;')]
SHAPES_PICK_SAME_RESOLVED = [(SHAPES, '    if (!known || picks != p->picks) {', '    if (1 || !known || picks != p->picks) {')]
SHAPES_REBUILD = [(LUMILANG, '    if (same_keys() && same_document(doc_json)) {', '    if (0 && same_keys() && same_document(doc_json)) {')]
SHAPES_RUN_BOX_FIRST = [(SHAPES, '    placed->box = box ? *box : run_box(table, record, instance);', '    placed->box = box ? *box : run_box(table, record, 0);')]
SHAPES_RUN_HIDDEN_FIRST = [(SHAPES, '    placed->hidden = run_hidden(table, instance);', '    placed->hidden = run_hidden(table, 0);')]
SHAPES_RUN_PIXELS_FIRST = [(SHAPES, '    run_pixels_load(table, placed->ld, instance);', '    run_pixels_load(table, placed->ld, 0);')]
SHAPES_RUN_SHARED_ANY_SIZE = [(SHAPES, '    bool shared = known && known->share && known->shared_w == w && known->shared_h == h;', '    bool shared = known && known->share && (w | h | 1);')]
SHAPES_RUN_TURN_FIRST = [(SHAPES, '    if (placed->ld) placed->ld->rot = run_turn(table, record, instance);', '    if (placed->ld) placed->ld->rot = run_turn(table, record, 0);')]
SHAPES_RUN_TURN_STEP = [(SHAPES, 'TURN_LINEAR) placed->ld->rot = record->l.rot + (float) instance * known->step;\n    else if (!known || !instance || known->turn != TURN_SAME) placed->ld->rot = (float) rotate_value(context, turn, placed->i', 'TURN_LINEAR) placed->ld->rot = record->l.rot + (float) instance * known->step * 2.0f;\n    else if (!known || !instance || known->turn != TURN_SAME) placed->ld->rot = (float) rotate_value(context, turn, placed->i')]
SHAPES_SAME_PIXELS_MOVED = [(SHAPES, '    return was->hidden != sh->hidden || memcmp(&was->box,', '    return 1 || was->hidden != sh->hidden || memcmp(&was->box,')]
SHAPES_TRACE_EVERY_KEY = [(SHAPES, '    s_tr_bits |= (uint16_t) (i == g->n_key ? ~0u : shapes_key_bits(i));', '    s_tr_bits |= i == g->n_key ? 0xFF : 0xFF;')]
SHAPES_COMPILE_NEVER_FOUND = [(SCOPE, '        else high = middle;\n    }\n    return low;', '        else high = middle;\n    }\n    return (uint16_t) (low * 0u + table->n_u);')]
SHAPES_FLOATS_NOT_KEPT = [(SHAPES, '    if (!shape_points_keep((const uint16_t *) line_src(line), count)) return false;', '    if (count || !shape_points_keep((const uint16_t *) line_src(line), count)) return false;')]
SHAPES_TURN_OFF_BY_ONE = [(SHAPES, '    if (sh->ld && sh->ld->n >= 2 && lumiv_ok(rv)) sh->ld->rot = (float) rotate_value(c, rv, sh->i, sh->total, NULL);', '    if (sh->ld && sh->ld->n >= 2 && lumiv_ok(rv)) sh->ld->rot = (float) rotate_value(c, rv, sh->i, sh->total, NULL) + 1.0f;')]
SHAPES_AT_INDEX_ZERO = [(SHAPES, '    uintptr_t position = lumiv_ok(at) ? at_pos(context, at, index, total, NULL) : 0;', '    uintptr_t position = lumiv_ok(at) ? at_pos(context, at, 0 * index, total, NULL) : 0;')]
SHAPES_DIRTY_FLUSH_TWICE = [(SHAPES, '#if LUMILANG_RECORDS\n        group_invalidate(g, &a);\n#else', '#if LUMILANG_RECORDS\n        group_invalidate(g, &a);\n        group_invalidate(g, &a);\n#else')]
SHAPES_DIRTY_FULL_DROPS = [(SHAPES, '    else area_join(&d->a[best], r);\n}', '    else (void) best;\n}')]
SHAPES_GROUP_CHILDREN_RECORDED = [(TREE_BUILD, '    if (!tree_container(&s_tree.n[at]) || kind == TK_SPACER) return true;', '    if ((!tree_container(&s_tree.n[at]) && kind != TK_SHAPES) || kind == TK_SPACER) return true;')]
SHAPES_OLD_SCOPES_KEPT = [(LUMILANG, '    lumis_free(&s_scopes_owned);\n    s_doc_owned   = p->doc;', '    const lumilang_scopes_t *kept = s_scopes_owned;\n    s_doc_owned   = p->doc;'), (LUMILANG, '    s_scopes_building = NULL;\n    s_state_building = NULL;', '    s_scopes_building = kept;\n    s_state_building = NULL;')]
SHAPES_OWN_STYLE_SIZE_UNREAD = [(SHAPES, '    if (!c->scopes->sizes_own || (lumiv_ok(own) && states_size(own.d, own.h))) return P(c, node, key);', '    if (!c->scopes->sizes_own) return P(c, node, key);\n    (void) own;')]
SHAPES_PATCH_AS_FRAME = [(SHAPES, '    if (frame && !was_hidden && !(sh->paint_dyn & READ_TICK) && !box_clamped(&sh->box)) {', '    if ((1 || frame) && !was_hidden && !(sh->paint_dyn & READ_TICK) && !box_clamped(&sh->box)) {')]
SHAPES_PATCH_INSTANCE_ZERO = [(PROPERTY, '    *i = (int32_t) (u & 0xFFu);', '    *i = 0 * (int32_t) (u & 0xFFu);')]
SHAPES_PERCENT_SHORT = [(SHAPES, '    if (lumiv_vocab(v) == LUMIVV_PCT) return full * luminode_int(v.d, v.h) / 10000;', '    if (lumiv_vocab(v) == LUMIVV_PCT) return full * luminode_int(v.d, v.h) / 10001;')]
SHAPES_PLACES_PLUS_ONE = [(SHAPES, '    int32_t dx = places ? places[2u * at] : (int32_t) instance * table->step_x;', '    int32_t dx = places ? places[2u * at] + 1 : (int32_t) instance * table->step_x;')]
SHAPES_RANGE_DRAWS_LAST = [(SHAPES, '    for (uint16_t k = from; k < to; k++) {\n        if (shape_is_text(g, k)) {', '    for (uint16_t k = from; k + 1 < to; k++) {\n        if (shape_is_text(g, k)) {')]
SHAPES_RUN_DRAW_LAST_FRAMED = [(SHAPES, '        for (uint32_t instance = from; instance < to; instance++)\n            if (frame_meets(&places[instance], top, bottom)) run_draw_one(', '        for (uint32_t instance = from; instance + 1 < to; instance++)\n            if (frame_meets(&places[instance], top, bottom)) run_draw_one(')]
SHAPES_STEP_X_PLUS_ONE = [(SHAPES, '    int32_t dx = places ? places[2u * at] : (int32_t) instance * table->step_x;', '    int32_t dx = places ? places[2u * at] : (int32_t) instance * (table->step_x + 1);'), (SHAPES, '    int32_t dx = (int32_t) instance * table->step_x, dy', '    int32_t dx = (int32_t) instance * (table->step_x + 1), dy')]
SHAPES_STROKES_WIDE_NEVER = [(SHAPES, 'static bool strokes_wide(ctx_t *context, lumiv_t node)\n{', 'static bool strokes_wide(ctx_t *context, lumiv_t node)\n{\n    if (lumiv_ok(node)) return false;')]
SHAPES_VIS_IGNORES_HIDDEN = [(SHAPES, '    sh->vis = !sh->hidden && (sh->ld ?', '    sh->vis = (sh->ld ?')]
SHAPES_FILL_TOKEN_SHIFTED = [(SHAPES, '        p->bg = token_of(v);\n        p->bg_opa = LV_OPA_COVER;\n        shape_hairline(', '        p->bg = token_of(v);\n        p->bg.red ^= 0x10;\n        p->bg_opa = LV_OPA_COVER;\n        shape_hairline(')]
SHAPES_COMPILES_LEAKED = [(LUMILANG, '    names_free(&s_names_owned);\n    lumis_free(&s_scopes_owned);\n    s_doc_owned   = p->doc;', '    names_free(&s_names_owned);\n    s_scopes_owned = NULL;\n    s_doc_owned   = p->doc;')]
SHAPES_FRAME_MARKS_UNMOVED = [(SHAPES, '    if (!moved || all) return;\n    shape_moving(g, k, sh);\n    shape_dirty(d, sh, had, &before, &paint);', '    if ((!moved && !frame) || all) return;\n    shape_moving(g, k, sh);\n    if (moved) shape_dirty(d, sh, had, &before, &paint);\n    else dirty_add(d, &sh->drawn);')]
SHAPES_WORD_PICKED_REFUSED = [(SCOPE, 'static lumiv_t class_by_name(const ctx_t *c, lumiv_t v, const char *nm, unsigned len)\n{\n', 'static lumiv_t class_by_name(const ctx_t *c, lumiv_t v, const char *nm, unsigned len)\n{\n    const char *word = nm;\n    unsigned word_length = len;\n    for (int key = 0; word && key < LUMIK__COUNT; key++)\n        if (lumilang_value_id(key, word, word_length) != LUMIVV_FREE) return lumiv_none();\n')]
SHAPES_WORD_PLAIN_REFUSED = [(PROPERTY, 'static __attribute__((noinline)) lumiv_t class_named(const ctx_t *context, lumiv_t name)\n{\n', 'static __attribute__((noinline)) lumiv_t class_named(const ctx_t *context, lumiv_t name)\n{\n    unsigned word_length = 0;\n    const char *word = lumiv_span(name, &word_length);\n    for (int key = 0; word && key < LUMIK__COUNT; key++)\n        if (lumilang_value_id(key, word, word_length) != LUMIVV_FREE) return lumiv_none();\n')]
SHAPES_CAP_TIGHT = (SHAPES, '    if (n > LUMILANG_SHAPES_MAX) {\n', '    if (n >= LUMILANG_SHAPES_MAX) {\n')
SHAPES_CAP_LOOSE = (SHAPES, '    if (n > LUMILANG_SHAPES_MAX) {\n', '    if (n > LUMILANG_SHAPES_MAX + 1) {\n')
MUTATIONS = {
    "test_lumilang_action": [
        ("the thinned rail's count goes with its points", 'the drawn segments are fewer than the chords the router flattened', [
            (ROUTE, '    ld->n = w;\n}',
             '    ld->n = n;\n}')]),
        ('the start of the path is its first point', 'the start of the path is its first point', [
            (FLOW, '        double fraction = (target - (index ? path->segment[index - 1].end : 0)) / segment->length;',
             '        double fraction = (target - (index ? path->segment[index - 1].end : -10)) / segment->length;'),
        ]),
        ('the end of the path is its last point', 'the end of the path is its last point', [
            (FLOW, '    uint8_t low = 0, high = (uint8_t) (line->n - 2);',
             '    uint8_t low = 0, high = (uint8_t) (line->n - 3);'),
        ]),
        ('two different names are two different arena slots', 'two different names are two different arena slots, both reachable', [
            (TREE_VALUES, '    return part || !given || whole >= capacity ? out : given;',
             '    return part || !given || whole >= capacity || out ? out : given;'),
        ]),
        ('the note and the id are one arena slot', 'the note and the id are one arena slot, not two copies', [
            (TREE_VALUES, '    return part || !given || whole >= capacity ? out : given;',
             '    return part || !given || whole >= capacity || out ? out : given;'),
        ]),
        ('a decoded name already in the arena is returned', 'a decoded name already in the arena is returned, not copied again', [
            (ACTION, '        if (!strcmp(n->buf + at, s)) return n->buf + at;',
             '        if (0 && !strcmp(n->buf + at, s)) return n->buf + at;'),
        ]),
        ('two points is one segment', 'two points is one segment', [
            (LINE_DRAW, '    uint8_t segs = ld->closed ? ld->n : ld->n - 1;',
             '    uint8_t segs = ld->closed ? ld->n : ld->n - 2;'),
        ]),
        ('the first point is 0%,50% of a 40x10 box: (0,5)', 'the first point is 0%,50% of a 40x10 box: (0,5)', [
            (LINE_DRAW, '        lv_value_precise_t x1 = start->x + area->x1, y1 = start->y + area->y1;',
             '        lv_value_precise_t x1 = start->x + area->x1, y1 = start->y + area->y1 - (segment ? 0 : 4);'),
        ]),
        ('the second is 100%,50%: (40,5)', 'the second is 100%,50%: (40,5)', [
            (LINE_DRAW, '        lv_value_precise_t x2 = end->x + area->x1, y2 = end->y + area->y1;',
             '        lv_value_precise_t x2 = end->x + area->x1, y2 = end->y + area->y1 - (segment + 1 < segs ? 0 : 4);'),
        ]),
        ('the default stroke width is 2px, unstyled', 'the default stroke width is 2px, unstyled', [
            (BUILD, '    line->width = LUMILANG_PX(2);',
             '    line->width = LUMILANG_PX(3);'),
        ]),
        ('three points is two segments', 'three points is two segments', [
            (LINE_DRAW, '    uint8_t segs = ld->closed ? ld->n : ld->n - 1;',
             '    uint8_t segs = ld->closed ? ld->n : ld->n > 2 ? ld->n - 2 : ld->n - 1;'),
        ]),
        ('line_w reaches the second segment too, not only the first', 'line_w reaches the second segment too, not only the first', [
            (LINE_DRAW, '                 track, opacity, ld->width, true, NULL);',
             '                 track, opacity, segment ? LUMILANG_PX(2) : ld->width, true, NULL);'),
        ]),
        ('one point is not a line, drawn or not', 'one point is not a line, drawn or not', [
            (BUILD, '    if (n < 2) {\n        LUMILOG(W, 24, "line has fewer than 2 points; nothing to draw");\n        c->rep->ignored_props++;',
             '    if (n < 1) {\n        LUMILOG(W, 24, "line has fewer than 2 points; nothing to draw");\n        c->rep->ignored_props++;'),
            (LINE_DRAW, '    uint8_t segs = ld->closed ? ld->n : ld->n - 1;',
             '    uint8_t segs = ld->closed || ld->n == 1 ? ld->n : ld->n - 1;'),
            (LINE_DRAW, '    if (ld->n < 2 || !line_in_pass(ld, layer, area) || opacity <= LV_OPA_MIN) return;',
             '    if (ld->n < 1 || !line_in_pass(ld, layer, area) || opacity <= LV_OPA_MIN) return;'),
        ]),
        ('and is reported the same way', 'and is reported the same way', [
            (BUILD, '    if (n < 2) {\n        LUMILOG(W, 24, "line has fewer than 2 points; nothing to draw");\n        c->rep->ignored_props++;',
             '    if (n < 2) {\n        LUMILOG(W, 24, "line has fewer than 2 points; nothing to draw");'),
        ]),
        ('an unclipped 3-point polygon fills in spans, no triangle draw', 'an unclipped 3-point polygon fills in spans, no triangle draw', [
            (LINE_DRAW, '    rast_fill(layer, fx, n, color, opa, snap, clip, 0);',
             '    if (clip) rast_fill(layer, fx, n, color, opa, snap, clip, 0);'),
        ]),
        ('a clipped 3-point polygon fills in spans too', 'a clipped 3-point polygon fills in spans too', [
            (LINE_DRAW, '    rast_fill(layer, fx, n, color, opa, snap, clip, 0);',
             '    if (!clip) rast_fill(layer, fx, n, color, opa, snap, clip, 0);'),
        ]),
        ('a 4-point polygon fills one span per row of its 40px box', 'a 4-point polygon fills one span per row of its 40px box', [
            (LINE_DRAW, '    for (uint8_t i = 0; i < n; i++) fx[i] = (rast_pt_t) { (int32_t) pt[i].x * RAST_PX, (int32_t) pt[i].y * RAST_PX };',
             '    for (uint8_t i = 0; i < n; i++) fx[i] = (rast_pt_t) { (int32_t) pt[i].x * RAST_PX, (int32_t) pt[i].y * RAST_PX - (n == 4 ? i / 2 * RAST_PX : 0) };'),
        ]),
        ('a zero-area 3-point polygon draws nothing', 'a zero-area 3-point polygon draws nothing', [
            (LINE_DRAW, '    rast_fill(layer, fx, n, color, opa, snap, clip, 0);',
             '    if (n == 3) fx[1].x += 8 * RAST_PX;\n    rast_fill(layer, fx, n, color, opa, snap, clip, 0);'),
        ]),
        ("moved to (200,80), the first point is the object's position plus its own local (0,5)", "moved to (200,80), the first point is the object's position plus its own local (0,5)", [
            (LINE_DRAW, '        lv_value_precise_t x1 = start->x + area->x1, y1 = start->y + area->y1;',
             '        lv_value_precise_t x1 = start->x + (segment ? area->x1 : 0), y1 = start->y + (segment ? area->y1 : 0);'),
        ]),
        ('and the second is the position plus (40,5)', 'and the second is the position plus (40,5)', [
            (LINE_DRAW, '        lv_value_precise_t x2 = end->x + area->x1, y2 = end->y + area->y1;',
             '        lv_value_precise_t x2 = end->x, y2 = end->y;'),
        ]),
        ('halfway by length is 40 along the 60-unit leg, not the vertex', 'halfway by length is 40 along the 60-unit leg, not the vertex', [
            (FLOW, '    double along = loops + (double) particle / count;',
             '    double along = loops + (double) particle / (count + 1);'),
        ]),
        ('the connector takes no flex cell', 'the connector takes no flex cell', [
            (TREE_LAYOUT, 'static bool tree_placed(const tree_node_t *r) { return tree_shown(r) && !tree_routed(r); }',
             'static bool tree_placed(const tree_node_t *r) { return tree_shown(r); }'),
        ]),
        ('one line is routed', 'one line is routed\n', [
            (ROUTE, '    if (fp == s_rt->fp) return s_rt->n;',
             '    if (fp == s_rt->fp) return 0;'),
            (ROUTE, '    for (line_draw_t *ld = s_route_head; ld; ld = ld->x->r_next) route_take(ld);\n    return s_rt->n;',
             '    for (line_draw_t *ld = s_route_head; ld; ld = ld->x->r_next) route_take(ld);\n    return 0;'),
        ]),
        ("the route leaves a's east side centre (40,10)", "the route leaves a's east side centre (40,10)", [
            (ROUTE, '        ld->pt[k].x = (lv_value_precise_t) (r->pt[k].x - a.x1);',
             '        ld->pt[k].x = (lv_value_precise_t) (r->pt[k].x - a.x1 - (k ? 0 : 20));'),
        ]),
        ("and arrives at b's west side centre (0,10)", "and arrives at b's west side centre (0,10)", [
            (ROUTE, '        ld->pt[k].x = (lv_value_precise_t) (r->pt[k].x - a.x1);',
             '        ld->pt[k].x = (lv_value_precise_t) (r->pt[k].x - a.x1 + (k + 1 < n ? 0 : 20));'),
        ]),
        ('no side ran out of room', 'no side ran out of room', [
            (ROUTE, '    int n = s_rt->out.n_findings;',
             '    int n = s_rt->out.n_findings + 1;'),
        ]),
        ('and that route is dropped, not drawn', 'and that route is dropped, not drawn', [
            (TREE_ROUTE, '    return found == TREE_NONE ? 0 : (uint16_t) (found + 1u);',
             '    return (uint16_t) ((found == TREE_NONE ? 0u : found) + 1u);'),
        ]),
        ('the oldest sample is at the left edge, 0 at the bottom', 'the oldest sample is at the left edge, 0 at the bottom', [
            (LINE_GEOM, '        ld->pt[i].y = (lv_value_precise_t) (h - lumim_scale_truncated(h, sign * (v - ld->x->trend_min), LV_MAX(sign * range, 1)));',
             '        ld->pt[i].y = (lv_value_precise_t) ((i ? h : 0) - lumim_scale_truncated(h, sign * (v - ld->x->trend_min), LV_MAX(sign * range, 1)));'),
        ]),
        ('and the newest is at the right edge, still at the bottom', 'and the newest is at the right edge, still at the bottom', [
            (LINE_GEOM, '        ld->pt[i].x = (lv_value_precise_t) (i * w / (ld->x->trend_count - 1));',
             '        ld->pt[i].x = (lv_value_precise_t) (i * w / ld->x->trend_count);'),
        ]),
        ('its oldest sample is at the top too - seeded, not spiking from zero', 'its oldest sample is at the top too - seeded, not spiking from zero', [
            (BUILD, '    for (int32_t index = 0; index < count; index++) ld->trend_val[index] = first_reading;',
             '    for (int32_t index = 0; index < count; index++) ld->trend_val[index] = index ? first_reading : range.min;'),
        ]),
        ('and so is its newest', 'and so is its newest', [
            (BUILD, '    for (int32_t index = 0; index < count; index++) ld->trend_val[index] = first_reading;',
             '    for (int32_t index = 0; index < count; index++) ld->trend_val[index] = index + 1 < count ? first_reading : range.min;'),
        ]),
        ("a button's `on.tap` verb is read back off the widget", "a button's `on.tap` verb is read back off the widget", [
            (TREE_DUMP, '    row->tap = tree_verb_text(&c, lumiv_get(P(&c, node, LUMIK_ON), LUMIK_TAP), tap, sizeof tap);',
             '    row->tap = tree_verb_text(&c, lumiv_get(P(&c, node, LUMIK_ON), LUMIK_HOLD), tap, sizeof tap);'),
        ]),
        ("a slider's `on.change` verb is read back off the widget", "a slider's `on.change` verb is read back off the widget", [
            (TREE_DUMP, '    row->change = tree_kind_changes(r->kind) ? tree_verb_text(&c, lumiv_get(P(&c, node, LUMIK_ON), LUMIK_CHANGE), change, sizeof change) : NULL;',
             '    row->change = tree_kind_changes(r->kind) ? tree_verb_text(&c, lumiv_get(P(&c, node, LUMIK_ON), LUMIK_TAP), change, sizeof change) : NULL;'),
        ]),
        ('an `on.hold` verb is read back off the widget', 'an `on.hold` verb is read back off the widget', [
            (TREE_DUMP, '    row->hold = tree_verb_text(&c, lumiv_get(P(&c, node, LUMIK_ON), LUMIK_HOLD), hold, sizeof hold);',
             '    row->hold = tree_verb_text(&c, lumiv_get(P(&c, node, LUMIK_ON), LUMIK_TAP), hold, sizeof hold);'),
        ]),
        ('a node with no action carries no tap verb', 'a node with no action carries no tap verb', [
            (TREE_DUMP, '    row->tap = tree_verb_text(&c, lumiv_get(P(&c, node, LUMIK_ON), LUMIK_TAP), tap, sizeof tap);',
             '    row->tap = tree_verb_text(&c, lumiv_get(P(&c, node, LUMIK_ON), LUMIK_TAP), tap, sizeof tap);\n    if (!row->tap) row->tap = "stray";'),
        ]),
        ("a node's `note` is read back off the widget", "a node's `note` is read back off the widget", [
            (TREE_DUMP, '    row->note = tree_dump_note(&c, node);',
             '    row->note = tree_dump_note(&c, node) ? "stray" : NULL;'),
        ]),
        ('and carries no note at all', 'and carries no note at all', [
            (TREE_DUMP, '    return length ? name_of(c, note) : NULL;',
             '    return length || lumiv_is_str(note) ? name_of(c, note) : NULL;'),
        ]),
        ('a `nav` target arrives at the reader as `nav.<target>`', 'a `nav` target arrives at the reader as `nav.<target>`', [
            (ACTION, '        const char *verb = names_printf(c->names, "nav.%.*s", (int) len, sp);',
             '        const char *verb = names_printf(c->names, "%.*s", (int) len, sp);'),
        ]),
        ('and without `components` a leading slash is part of it', 'and without `components` a leading slash is part of it', [
            (ACTION, '    return !c->scopes->rewrites || (!s && !slash);',
             '    (void) c;\n    return !s && !slash;'),
        ]),
        ("and carries the state's verb, not the binding", "and carries the state's verb, not the binding", [
            (ACTION, '    lumiv_t named = bound(context, emit);',
             '    lumiv_t named = emit;'),
        ]),
        ('a node with a tap verb is made clickable', 'a node with a tap verb is made clickable', [
            (TREE_DUMP, '    row->clickable = tree_takes_press(r) || row->drag',
             '    row->clickable = (tree_takes_press(r) && r->kind == TK_SLIDER) || row->drag'),
        ]),
        ('it is built checked exactly when its binding is true', 'it is built checked exactly when its binding is true', [
            (TREE_DUMP, '    row->checked = (r->state & TST_CHECKED) != 0;',
             '    row->checked = (r->state & TST_CHECKED) == 0;'),
        ]),
        ('and `cols` on a col is reported by build()', 'and `cols` on a col is reported by build()', [
            (BUILD, '        LUMILOG(W, 34, "\'columns\' on a %.*s is not read here; it is a row\'s",\n                 (int) tlen, tname);\n        c->rep->ignored_props++;',
             '        LUMILOG(W, 34, "\'columns\' on a %.*s is not read here; it is a row\'s",\n                 (int) tlen, tname);'),
        ]),
        ('and `span` outside a grid is reported by build()', 'and `span` outside a grid is reported by build()', [
            (BUILD, '"col" : "non-container");\n    c->rep->ignored_props++;\n}',
             '"col" : "non-container");\n    (void) c;\n}'),
        ]),
        ('the simplified rail still starts where the route starts',
         'the simplified rail still starts where the route starts', [
            (ROUTE, '        ld->pt[k].x = (lv_value_precise_t) (r->pt[k].x - a.x1);',
             '        ld->pt[k].x = (lv_value_precise_t) (r->pt[k].x - a.x1 - (k ? 0 : 20));'),
        ]),
        ('and still ends where it ends', 'and still ends where it ends', [
            (ROUTE, '        ld->pt[k].x = (lv_value_precise_t) (r->pt[k].x - a.x1);',
             '        ld->pt[k].x = (lv_value_precise_t) (r->pt[k].x - a.x1 + (k + 1 < n ? 0 : 20));'),
        ]),
        ("and it is the object's ONE callback, so no repeat was registered",
         "and it is the object's ONE callback, so no repeat was registered", [
            (TREE_INPUT, '        tree_fire(c, pressed, LUMIK_HOLD);\n',
             '        tree_fire(c, pressed, LUMIK_HOLD);\n        tree_fire(c, pressed, LUMIK_HOLD);\n'),
        ]),
        ('and that is not counted: a key the state does not hold keeps the default quietly',
         'and that is not counted: a key the state does not hold keeps the default quietly', [
            (TREE_BUILD, '    if (tree_action_fires(lumiv_get(on, LUMIK_TAP))) r->flags |= TF_TAP;     /* values: a `set` to write or a verb to report */',
             '    if (tree_action_fires(lumiv_get(on, LUMIK_TAP)) && (action_verb(c, lumiv_get(on, LUMIK_TAP)) || true)) r->flags |= TF_TAP;     /* values: a `set` to write or a verb to report */'),
        ]),
    ],
    "test_lumilang_expr": [
        ("arithmetic", "1+2 = 3", [(NUMBER, "return number_hold(a + b);", "return number_hold(a - b);")]),
        ("+ - * / are IEEE single", "IEEE single on 40,000", [
            (NUMBER, "return number_hold(a * b);", "return number_hold(a * b * 1.0000001f);")]),
        ("comparisons", "3 == 3 = 1", [
            (VALUE, "value_equal(c, a, b) == (op == OP_EQUAL)", "value_equal(c, a, b) == (op == OP_UNEQUAL)")]),
        ("a pick and its last branch", "0 ? 1 : 0 ? 2 : 3 = 3", [
            (VALUE, "top[-1] = value_truthy(c, top[-1]) ? top[0] : top[1];",
             "top[-1] = value_truthy(c, top[-1]) ? top[1] : top[0];")]),
        ("|| and && give the deciding operand", "zero || 50 is 50", [
            (VALUE, "top[-1] = value_truthy(c, a) == (op == OP_OR) ? a : b;",
             "top[-1] = value_truthy(c, a) == (op == OP_OR) ? b : a;")]),
        ("functions", "min(3, -2) = -2", [(NUMBER, "case OP_MIN:           return first < second ? a : b;",
                                          "case OP_MIN:           return first > second ? a : b;")]),
        ("out of a domain a stated 0", "sqrt(-1) = 0", [
            (NUMBER, "if (!(value > 0.0f) || !float_parts(value, &mantissa, &exponent)) return 0.0f;",
             "if (!(value > -2.0f) || !float_parts(value, &mantissa, &exponent)) return 0.0f;")]),
        ("functions within their bounds", "hypot(x, y) within", [
            (NUMBER, "return number_square_root(number_hold(a * a + b * b));",
             "return number_square_root(number_hold(a * a + b * b)) * 1.000001f;")]),
        ("lumilang_round_float() is lroundf", "lumilang_round_float() is lroundf", [
            (MATH, "return whole + (int32_t) ((value - (float) whole) * 2.0f);",
             "return whole + (int32_t) ((value - (float) whole) * 2.5f);")]),
        ("trig results computed each time", "and each one is computed", [
            (NUMBER, "LUMILANG_COUNT(s_fx_trig_runs++);", "LUMILANG_COUNT((void) 0);")]),
        ("a key named three times is one key", "a key named three times is one key", [
            (VALUE, "        while (k < c->keys && c->ids[k] != id) k++;", "        k = c->keys;")]),
        ("window-blinds' edges", "window-blinds' slat edges", [
            (NUMBER, "case OP_MAX:           return first > second ? a : b;",
             "case OP_MAX:           return first < second ? a : b;")]),
        ("units", "50% is a half", [(VALUE, "number_hold(x * s_percent_full) / 100.0f", "number_hold(x * s_percent_full) / 99.0f")]),
        ("g.uptime wraps", "and wraps at 15,120,000 ms", [
            (VALUE, "(int32_t) (c->uptime % UPTIME_WRAP_MS)", "(int32_t) c->uptime")]),
        ("rand()'s seed is its floor", "a seed's floor decides", [
            (NUMBER, "number_hash((uint32_t) (int32_t) number_whole(OP_FLOOR,",
             "number_hash((uint32_t) (int32_t) number_whole(OP_ROUND,")]),
        ("a malformed program is refused", "\"@\" is refused", [
            (VALUE, "if (!is_letter(ch) && ch != '/' && ch != '.') return false;",
             "if (!is_letter(ch) && ch != '/' && ch != '.' && ch != '@') return false;")]),
        ("eight keys at most", "eight keys are one program's most", [
            (VALUE, "if (k >= VALUE_KEYS || ++c->texts > VALUE_TEXTS)", "if (k >= VALUE_KEYS - 1 || ++c->texts > VALUE_TEXTS)")]),
        ("seven levels of nesting", "eight are refused", [
            (VALUE, "if (++c->depth > VALUE_DEPTH_MAX || !compile_binary(c)) return false;",
             "if (++c->depth > VALUE_DEPTH_MAX + 1 || !compile_binary(c)) return false;")]),
        ("a literal keeps its nonzero bytes", "0.5 is 3 program bytes", [
            (VALUE, "unsigned bytes = bits ? 4 - (unsigned) __builtin_ctz(bits) / 8 : 0;", "unsigned bytes = bits ? 4 : 0;")]),
        ("a constant program is folded", "level + 1", [
            (VALUE, "return code->valid && !code->n_names && !value_holds(code, OP_INDEX, OP_PERCENT)",
             "return code->valid && !value_holds(code, OP_INDEX, OP_PERCENT)")]),
        ("index classes", "i * i is class 0", [(VALUE, "        return !(under.indexed && top.indexed);", "        return true;")]),
        ("a compile short of memory", "a compile short of memory says so", [
            (VALUE, "? VALUE_NO_MEMORY : VALUE_REFUSED;", "? VALUE_REFUSED : VALUE_REFUSED;"),
            (VALUE, "    if (!program) return VALUE_NO_MEMORY;", "    if (!program) return VALUE_REFUSED;")]),
        ("a number past the float's range is held", "no operator makes NaN or infinity", [
            (NUMBER, "return bits & 0x7FFFFFu ? 0.0f : number_held(bits >> 31);", "return value;")]),
        ("a literal reads as strtof() reads it", "100,000 decimals read as strtof()", [
            (VALUE, "uint32_t bits = float_bits(number_of_text(from, (unsigned) (c->at - from)));",
             "uint32_t bits = float_bits(number_of_text(from, (unsigned) (c->at - from)) * 1.0000001f);")]),
        ("a number's text", "{fixed(3.14159, 20)}", [
            (VALUE, "c->decimals = (int8_t) (whole < 6 ? whole : 6);", "c->decimals = (int8_t) (whole < 5 ? whole : 5);")]),
    ],
    "test_lumilang_value_v5": [
        ("a label shows fixed()'s decimals", "1 thermostat: fixed() keeps one decimal", [
            (VALUE, "c->decimals = (int8_t) (whole < 6 ? whole : 6);", "c->decimals = (int8_t) (whole < 5 ? whole + 1 : 6);")]),
        ("a label shows pad()'s zeros", "2 clock: pad() zero-fills", [
            (VALUE, "c->pad = (int8_t) (whole > 0 ? whole : 0);", "c->pad = (int8_t) (whole > 1 ? whole - 1 : 0);")]),
        ("a width in px", "3 a width in px", [(VALUE, '{ "px", "px", 0 }', '{ "px", "px", OP_MM }')]),
        ("a width in mm", "6 a width in mm", [
            (VALUE, "float_bits(op == OP_MM ? number_of_mm(x) :", "float_bits(op == OP_MM ? number_of_mm(x) * 2.0f :")]),
        ("a bare number is px", "a bare number is px", [
            (BUILD, "    out->px = size_round(r.number);", "    out->px = size_round(r.number * 2.0f);")]),
        ("a text result goes through the width's reader", "11 a text result", [
            (BUILD, "        if (value_size_text(r.chars, r.length, out)) return true;",
             "        if (0 && value_size_text(r.chars, r.length, out)) return true;")]),
        ("a pick between two classes", "4 a pick between two classes", [
            (SCOPE, "return lumiv_ok(own) ? own : lumiv_get_name(c->styles, nm, len);", "return lumiv_ok(own) ? own : lumiv_none();")]),
        ("a pick on a text state", "5 a pick on a text state", [
            (VALUE, "            && !memcmp(c->text[VALUE_TEXT_INDEX(a)].chars,", "            || !memcmp(c->text[VALUE_TEXT_INDEX(a)].chars,")]),
        ("a hidden flag", "9 a hidden flag", [
            (TREE_READ, "hidden = lumiv_ok(hv) && (lumiv_is_true(hv) || truthy(c, hv));", "hidden = lumiv_ok(hv) && lumiv_is_true(hv);")]),
    ],
    "test_lumilang_press": [
        ("pressed is 1 from touch-down", "pressed is 1 from touch-down", [
            (DRAG, 'local_put(s_drag.flag, (unsigned) strlen(s_drag.flag), "1", true);',
             'local_put(s_drag.flag, (unsigned) strlen(s_drag.flag), "0", true);')]),
        ("a moving finger's value is not snapped", "while the finger moves the value is the finger's", [
            (DRAG, "    for (int k = 0; k < s_drag.n; k++) local_put_num(s_drag.key[k], s_drag.v[k], held);",
             "    for (int k = 0; k < s_drag.n; k++) local_put_num(s_drag.key[k], held ? drag_snap(&s_drag.axis[k], s_drag.v[k]) : s_drag.v[k], held);")]),
        ("on.drag reports the snapped value", "on.drag reports the snapped value once", [
            (DRAG, "        float v = drag_snap(&s_drag.axis[k], s_drag.v[k]);\n        if (v == s_drag.emitted[k])",
             "        float v = s_drag.v[k];\n        if (v == s_drag.emitted[k])")]),
        ("not again within 250 ms", "and not again within 250 ms", [
            (DRAG, "if (now - s_drag.emitted_ms < 250) return;", "if (now - s_drag.emitted_ms < 10) return;")]),
        ("again after 250 ms when the snapped value moved", "and again after it, when the snapped value moved", [
            (DRAG, "if (now - s_drag.emitted_ms < 250) return;", "if (now - s_drag.emitted_ms < 500) return;")]),
        ("not when the snapped value did not move", "but not when the snapped value did not move", [
            (DRAG, "        if (v == s_drag.emitted[k]) continue;", "        if (0) continue;")]),
        ("the lift reports where the finger lifted", "the lift reports once, the snapped value at the point", [
            (DRAG, "    drag_track();   /* read where the finger left", "    (void) 0;   /* read where the finger left")]),
        ("keep holds the snapped value", "keep: the key holds the snapped value", [
            (DRAG, "        s_drag.v[k] = to;\n", "        (void) to;\n")]),
        ("restore puts back what the press replaced", "restore puts back the value the press replaced", [
            (DRAG, "if (s_drag.release == DRAG_RESTORE || s_drag.release == DRAG_CLEAR || !s_drag.n) {",
             "if (s_drag.release == DRAG_CLEAR || !s_drag.n) {")]),
        ("clear reports nothing and leaves the server's value", "the server's value shows, and reports nothing", [
            (DRAG, "if (s_drag.release == DRAG_RESTORE || s_drag.release == DRAG_CLEAR || !s_drag.n) {",
             "if (s_drag.release == DRAG_RESTORE || !s_drag.n) {")]),
        ("restore puts back an earlier drag's value", "restore puts back an earlier drag's value", [
            (DRAG, 'drag_put_back(s_drag.key[k], s_drag.release == DRAG_RESTORE ? s_drag.before[k] : "");',
             'drag_put_back(s_drag.key[k], "");')]),
        ("clear leaves no earlier drag's value", "clear leaves none, so the server's value shows\n", [
            (DRAG, 'drag_put_back(s_drag.key[k], s_drag.release == DRAG_RESTORE ? s_drag.before[k] : "");',
             "drag_put_back(s_drag.key[k], s_drag.before[k]);")]),
        ("a tap on an absolute drag sets the value", "a tap on an absolute drag sets the value", [
            (DRAG, "if (!s_drag.n || s_drag.relative || s_drag.axis[0].kind > DRAG_Y || drag_on_tap()) {", "if (1) {")]),
        ("a tap on a relative drag moves nothing", "on a relative drag a tap moves nothing", [
            (DRAG, "if (!s_drag.n || s_drag.relative || s_drag.axis[0].kind > DRAG_Y || drag_on_tap()) {",
             "if (!s_drag.n || s_drag.axis[0].kind > DRAG_Y || drag_on_tap()) {")]),
        ("a press taken away is a cancel", "a drag taken away reports on.drag-cancel", [
            (TREE_INPUT, "    else tree_drag_end(LV_EVENT_PRESS_LOST);\n    s_tree.scroller = -1;",
             "    else tree_drag_end(LV_EVENT_RELEASED);\n    s_tree.scroller = -1;")]),
        ("a cancel puts the flag back", "and puts the key and the flag back", [
            (DRAG, "        drag_report(verb, s_drag.key[k], s_drag.v0[k]);\n    }\n    drag_flag(false);",
             "        drag_report(verb, s_drag.key[k], s_drag.v0[k]);\n    }")]),
        ("a lift taps", "its lift reports the tap", [
            (TREE_INPUT, "else if (!tree_sheet(pressed)) tree_fire(c, pressed, LUMIK_TAP);", "else (void) 0;")]),
        ("a pressed node looks pressed", "the button looks pressed from touch-down", [
            (TREE_INPUT, "tree_pressed((int16_t) (scroller > hit && s_tree.n[scroller].kind == TK_BUTTON ? scroller : hit));",
             "(void) scroller;")]),
        ("a finger slid off still taps", "and the lift off the button still taps", [
            (TREE_INPUT, "if (!pressed || s_tree.dragging) return;", "if (!pressed || s_tree.dragging || s_pointer.at.x > 400) return;")]),
        ("a hold comes at 400 ms", "it comes once, at 400 ms", [(TREE, "#define TREE_HOLD_MS 400 ", "#define TREE_HOLD_MS 500 ")]),
        ("a hold ends the press", "and the lift after it reports nothing", [
            (TREE_INPUT, "        s_pointer.lost = true;   /* lumilang_input_cancel()", "        (void) 0;   /* lumilang_input_cancel()"),
            (TREE_INPUT, "|| s_tree.held || s_press_claimed", "|| s_press_claimed")]),
        ("a run's lift reports nothing", "and its lift reports nothing", [
            (TREE_INPUT, "|| s_press_claimed || s_repeat.steps) return;", "|| s_press_claimed) return;")]),
        ("only a button runs", "a box's on.repeat never runs", [
            (TREE_INPUT, "s_tree_run.runs = pressed->kind == TK_BUTTON && ", "s_tree_run.runs = ")]),
        ("an e-paper runs slower", "an e-paper's run steps at 600 ms", [
            (ACTION, "? 3 * LUMILANG_REPEAT_MS : LUMILANG_REPEAT_MS;", "? LUMILANG_REPEAT_MS : LUMILANG_REPEAT_MS;")]),
        ("a scroll takes the tap", "and reports no tap and no hold", [
            (TREE_INPUT, "if (!pressed || s_tree.dragging) return;", "if (!pressed) return;")]),
        ("a drag takes the tap", "a drag under the button takes a press", [
            (TREE_INPUT, "|| s_press_claimed || s_repeat.steps) return;", "|| s_repeat.steps) return;"),
            (TREE_INPUT, "&& !s_press_claimed && lv_tick_get()", "&& lv_tick_get()")]),
        ("a taken press is not lifted as a tap", "the host taking the press", [
            (LUMILANG, "pointer_send(s_pointer.lost ? LV_EVENT_PRESS_LOST : LV_EVENT_RELEASED);", "pointer_send(LV_EVENT_RELEASED);")]),
        ("disabling takes the press", "disabling the button takes it", [
            (TREE_INPUT, "|| (pressed->state & TST_DISABLED) || s_tree.held", "|| s_tree.held"),
            (TREE_INPUT, "&& !(pressed->state & TST_DISABLED) && !s_tree.held", "&& !s_tree.held")]),
        ("a cross-axis first travel is the scroll's", "a first travel across the axis gives the press to the scroll", [
            (DRAG, "    if (verdict == DRAG_YIELD) drag_yield();\n    else if (verdict == DRAG_TAKE) drag_claim();",
             "    if (verdict == DRAG_YIELD) drag_claim();\n    else if (verdict == DRAG_TAKE) drag_claim();")]),
    ],
    "test_lumilang_bind": [
        ("a fractional key reads to two places beside bind", "bind reads a fractional key", [
            (VALUE, "c->decimals = (int8_t) (whole < 6 ? whole : 6);", "c->decimals = (int8_t) (whole < 5 ? whole + 1 : 6);")]),
        ("a bound slider follows a server value", "and follows a server value when no finger holds it", [
            (KINDS, "    int32_t reading = LV_CLAMP(low, raw, high);", "    int32_t reading = LV_CLAMP(low, have->value, high);")]),
        ("a finger writes the key continuously", "a finger writes the key and every bound node follows", [
            (DRAG, "    for (int k = 0; k < s_drag.n; k++) local_put_num(s_drag.key[k], s_drag.v[k], held);",
             "    for (int k = 0; k < s_drag.n; k++) local_put_num(s_drag.key[k], drag_snap(&s_drag.axis[k], s_drag.v[k]), held);")]),
        ("a bound label reads the landing value", "and a bound label reads the value a release would land on", [
            (DRAG, '        snprintf(buf, cap, "%.6g", drag_snap(a, lumiv_dbl(value)));', '        snprintf(buf, cap, "%.6g", lumiv_dbl(value));')]),
        ("a step of 0.5 reads in halves", "a step of 0.5 reads in halves", [
            (DRAG, "    a->step = num_or(lumiv_get(part, LUMIK_STEP), 0.0);", "    a->step = num_or(lumiv_get(part, LUMIK_STEP), 0.0) * 2.0;")]),
        ("a release lands on the step", "a release lands on the step", [
            (DRAG, "        double to = drag_snap(a, s_drag.v[k]);", "        double to = s_drag.v[k];")]),
        ("bind reports nothing by itself", "bind never reaches the outside by itself", [
            (DRAG, "    if (verb) lumiev_report(NULL, verb, key, &v);", '    lumiev_report(NULL, verb ? verb : "bound", key, &v);')]),
        ("a held key keeps back a server value", "a server value for a key the finger holds is kept back", [
            (LOCAL, "        if (!l->held && gives) local_drop(l);", "        if (l->held || gives) local_drop(l);")]),
        ("a lifted key is pending", "after the lift the local value is pending", [
            (LOCAL, "        if (!l->held && gives) local_drop(l);", "        if (!l->held && (gives || 1)) local_drop(l);")]),
        ("a tap on a bound track sets the value", "a tap on the track sets the value where it landed", [
            (DRAG, "if (!s_drag.n || s_drag.relative || s_drag.axis[0].kind > DRAG_Y || drag_on_tap()) {", "if (1) {")]),
        ("a tall slider runs bottom to top", "a slider taller than wide runs bottom to top", [
            (DRAG, "    axis->reverse = axis->kind == DRAG_Y || (axis->kind == DRAG_X", "    axis->reverse = false || (axis->kind == DRAG_X")]),
        ("bind makes an arc a drag", "bind makes an arc adjustable", [
            (TREE_ZONE, "    bool binds = r->kind == TK_SLIDER || r->kind == TK_ARC;",
             "    bool binds = r->kind == TK_SLIDER;")]),
        ("a finger on the ring writes by its angle", "a finger on the ring writes the key by its angle", [
            (TREE_DRAG, "        arc_track_in(&ring, axis);", "        (void) ring, (void) axis;")]),
        ("an arc lands on a fractional step", "and lands on a fractional step", [
            (DRAG, "        double to = drag_snap(a, s_drag.v[k]);", "        double to = s_drag.v[k];")]),
        ("an instance's bound key is its scope's", "an instance's bound key is composed in its scope", [
            (SET, "    return lumis_compose(s_scopes_owned, LUMIS_INDEX(fs), LUMIS_KEY, k, klen, out, cap) >= 0;",
             "    return lumis_compose(s_scopes_owned, LUMIS_INDEX(fs * 0), LUMIS_KEY, k, klen, out, cap) >= 0;")]),
        ("a key's commit writes the bound key", "a key's commit writes the bound key", [
            (TREE_FOCUS, "    if (reading) bind_write(", "    if (reading && 0) bind_write(")]),
        ("beside value, bind is ignored and counted", "beside value, bind is ignored and counted", [
            (TREE_ZONE, "    bind_refused(c, bind, bound);", "    bind_refused(c, lumiv_none(), bound);")]),
        ("a bar takes no bind", "a bar takes no bind", [
            (TREE_ZONE, "    bind_refused(c, bind, bound);", "    bind_refused(c, lumiv_none(), bound);")]),
    ],
    "test_lumilang_fling": [
        ("a flung release starts one sweep", "a flung release starts one sweep, reports nothing yet", [
            (DRAG, '        else anim_run(&s_drag_anim_var, drag_fling_cb, 0, (int32_t) m.ms, m, 0);', "        else drag_fling_cb(&s_drag_anim_var, (int32_t) m.ms);")]),
        ("a fling runs for some time", "and runs for some time", [
            (DRAG, "        if (!spring) ms = LV_MAX(ms, drag_fling_ms(a,", "        if (!spring) ms = LV_MAX(ms, 0 * drag_fling_ms(a,")]),
        ("a fling follows the decay", "the value follows the decay", [
            (DRAG_MATH, "1099511627776.0 / DRAG_FLING_TAU_MS + 0.5))", "1099511627776.0 / (2 * DRAG_FLING_TAU_MS) + 0.5))")]),
        ("every fling frame moves less than the last", "and every frame moves it on, by no more than the one before", [
            (DRAG_MATH, "    return start + (to - start) * ((float) fraction * 0x1p-30f);",
             "    return start + (to - start) * ((float) fraction * 0x1p-30f) + (float) ((elapsed / 33) & 1);")]),
        ("a fling reports nothing before it lands", "nothing is reported before it lands", [
            (DRAG, "        s_drag.cur[k] = drag_keep(&s_drag.axis[k], drag_fling_at((float) s_drag.v0[k], (float) s_drag.to[k], t, s_drag.fling_ms));",
             "        s_drag.cur[k] = drag_keep(&s_drag.axis[k], drag_fling_at((float) s_drag.v0[k], (float) s_drag.to[k], t, s_drag.fling_ms));"
             " drag_report(drag_verb(drag_node(), LUMIK_DRAG_END), s_drag.key[k], s_drag.cur[k]);")]),
        ("a fling lands and reports once", "it lands on the rest, and on.drag-end reports it once", [
            (DRAG, "            local_put_num(s_drag.key[k], v, false);\n            drag_report(verb, s_drag.key[k], v);",
             "            local_put_num(s_drag.key[k], v, false);\n            (void) verb;")]),
        ("a faster finger rests at the cap", "a faster finger rests at the cap", [
            (DRAG_MATH, "#define DRAG_FLING_RANGES_PER_S 2.5f", "#define DRAG_FLING_RANGES_PER_S 3.5f")]),
        ("a fling stops at the end", "a fling past the end stops at the end", [
            (DRAG_MATH, "    return a->wrap ? t : drag_clamp(t, a->min, a->max);", "    return t;"),
            (DRAG_MATH, "    if (!wrap) return drag_clamp(v, a->min, a->max);", "    if (!wrap) return v;")]),
        ("a stopped finger does not fling", "a finger that stopped before lifting stays where it lifted", [
            (DRAG, "while (i < last && s_drag.hist_ms[last] - s_drag.hist_ms[i] > 100) i++;",
             "while (i < last && s_drag.hist_ms[last] - s_drag.hist_ms[i] > 1000) i++;")]),
        ("a fling is under way after the lift", "setup: the fling is under way", [
            (DRAG, '        else anim_run(&s_drag_anim_var, drag_fling_cb, 0, (int32_t) m.ms, m, 0);', "        else drag_fling_cb(&s_drag_anim_var, (int32_t) m.ms);")]),
        ("a touch stops a fling where it stands", "a touch stops it where it stands", [
            (DRAG, "    if (!lv_anim_get(&s_drag_anim_var, drag_ease_cb) && !lv_anim_get(&s_drag_anim_var, drag_fling_cb)) return;",
             "    if (1) return;")]),
        ("the lift's own sample is read", "a flick whose last move is in the lift's own sample", [
            (DRAG, "    drag_track();   /* read where the finger left", "    (void) 0;   /* read where the finger left")]),
    ],
    "test_lumilang_shift": [
        ("every Latin-1 character takes its Unicode capital", "every character of U+0001..U+00FF takes its Unicode capital", [
            (KEYS, "out[0] = (char) (first - 32);", "out[0] = (char) (first - 31);")]),
        ("a character with no capital stays", "a character with no capital in the faces", [
            (KEYS, "second <= 0xBE && second != 0xB7", "second <= 0xBF && second != 0xB7")]),
        ("shift is for one capital", "shift is for one capital", [
            (INPUT, "    if (s_live->shift == 1) s_live->shift = 0;\n}", "    if (0) s_live->shift = 0;\n}")]),
        ("shift tapped again is off", "shift tapped again before a letter is off", [
            (INPUT, "s_live->shift = hold ? 2 : s_live->shift ? 0 : 1;", "s_live->shift = hold ? 2 : 1;")]),
        ("shift carries to the accents page", "shift carries to the accents page", [
            (INPUT, "    if (key->action == KEY_PAGE) {\n", "    if (key->action == KEY_PAGE) {\n        s_live->shift = 0;\n")]),
        ("a held shift is for all", "a held shift is for all", [
            (INPUT, "s_live->shift = hold ? 2 : s_live->shift ? 0 : 1;", "s_live->shift = hold ? 1 : s_live->shift ? 0 : 1;")]),
        ("a tap lets go of a held shift", "and a tap on shift lets go of it", [
            (INPUT, "s_live->shift = hold ? 2 : s_live->shift ? 0 : 1;", "s_live->shift = hold ? 2 : s_live->shift == 1 ? 0 : 1;")]),
    ],
    "test_lumilang_swipe": [
        ("a swipe's set shows its page", "a left swipe shows page 1", [
            (ACTION, "bool reported = s_swipe[i].set && swipe_set(", "bool reported = 0 && s_swipe[i].set && swipe_set(")]),
        ("a literal set shows its page", "a right swipe's literal set", [
            (SET, "    if (!lumiv_is_expr_binding(value)) return literal_text(value, out, cap);",
             "    if (!lumiv_is_expr_binding(value)) return ((void) literal_text(value, out, cap), false);")]),
        ("swipes move one page each", "five swipes are five changes", [
            (SET, "bool wrote = local_put(key, (unsigned) strlen(key), text, false);",
             'bool wrote = local_put(key, (unsigned) strlen(key), "1", false);')]),
        ("a set-only swipe is claimed with no verb", "a set-only swipe is claimed", [
            (ACTION, 'return s_swipe[i].verb ? s_swipe[i].verb : "";', "return s_swipe[i].verb ? s_swipe[i].verb : NULL;")]),
        ("a page shows alone", "page 0 at first", [
            (TREE_READ, "hidden = lumiv_ok(hv) && (lumiv_is_true(hv) || truthy(c, hv));", "hidden = lumiv_ok(hv) && lumiv_is_true(hv);")]),
        ("a second swipe in the frame reads the first's write", "two swipes inside one frame still move two pages", [
            (SCOPE, "        v = local_get(name, len);\n    } else if", "        v = lumiv_none();\n    } else if")]),
        ("an emit beside a set reports the value set", "then one report: page.show", [
            (SET, "        double num = lumiv_dbl(now);", "        double num = lumiv_dbl(now) + 1;")]),
        ("an emit-only swipe emits from swipe.<dir>", "emits its verb from swipe.left", [
            (ACTION, "verb_report(NULL, s_swipe[i].verb, SWIPE_FROM[i]);",
             "verb_report(NULL, s_swipe[i].verb, SWIPE_FROM[(i + 1) % 3]);")]),
        ("an emit-only swipe writes nothing", "the page stays where the server put it", [
            (ACTION, "verb_report(NULL, s_swipe[i].verb, SWIPE_FROM[i]);",
             'verb_report(NULL, s_swipe[i].verb, SWIPE_FROM[i]);\n        local_put("page", 4, "1", false);\n'
             '        local_repaint(false, false);')]),
        ("a deleted screen claims no swipe", "by nobody once its screen is deleted", [
            (LUMILANG, "    memset(s_swipe, 0, sizeof(s_swipe));\n}", "}")]),
    ],
    "test_lumilang_snap": [
        # the snap code removed: no scroller snaps
        ("one page forward", "a throw past the next page from page 1 stops at page 2", [
            (TREE_SCROLL, "    if ((r->flags & (TF_SCROLL_X | TF_SCROLL_Y)) && lumiv_is_str(snap) && lumiv_vocab(snap) == LUMIVV_CHILD)",
             "    if (0 && (r->flags & (TF_SCROLL_X | TF_SCROLL_Y)) && lumiv_is_str(snap) && lumiv_vocab(snap) == LUMIVV_CHILD)")]),
        ("one page back", "a throw back past the previous page from page 3 stops at page 2", [
            (TREE_SCROLL, "    if ((r->flags & (TF_SCROLL_X | TF_SCROLL_Y)) && lumiv_is_str(snap) && lumiv_vocab(snap) == LUMIVV_CHILD)",
             "    if (0 && (r->flags & (TF_SCROLL_X | TF_SCROLL_Y)) && lumiv_is_str(snap) && lumiv_vocab(snap) == LUMIVV_CHILD)")]),
        ("a slow release rests on the nearest page", "a release between the neighbours rests on the nearest page", [
            (TREE_SCROLL, "    if ((r->flags & (TF_SCROLL_X | TF_SCROLL_Y)) && lumiv_is_str(snap) && lumiv_vocab(snap) == LUMIVV_CHILD)",
             "    if (0 && (r->flags & (TF_SCROLL_X | TF_SCROLL_Y)) && lumiv_is_str(snap) && lumiv_vocab(snap) == LUMIVV_CHILD)")]),
        ("counted from the nearer page, forward", "a swipe begun nearer page 1 than page 2 counts from page 1", [
            (TREE_SCROLL, "    if ((r->flags & (TF_SCROLL_X | TF_SCROLL_Y)) && lumiv_is_str(snap) && lumiv_vocab(snap) == LUMIVV_CHILD)",
             "    if (0 && (r->flags & (TF_SCROLL_X | TF_SCROLL_Y)) && lumiv_is_str(snap) && lumiv_vocab(snap) == LUMIVV_CHILD)")]),
        ("counted from the nearer page, back", "a swipe begun nearer page 2 than page 1 counts from page 2", [
            (TREE_SCROLL, "    if ((r->flags & (TF_SCROLL_X | TF_SCROLL_Y)) && lumiv_is_str(snap) && lumiv_vocab(snap) == LUMIVV_CHILD)",
             "    if (0 && (r->flags & (TF_SCROLL_X | TF_SCROLL_Y)) && lumiv_is_str(snap) && lumiv_vocab(snap) == LUMIVV_CHILD)")]),
        ("the first page goes one on", "a throw forward from the first page stops at the second", [
            (TREE_SCROLL, "    if ((r->flags & (TF_SCROLL_X | TF_SCROLL_Y)) && lumiv_is_str(snap) && lumiv_vocab(snap) == LUMIVV_CHILD)",
             "    if (0 && (r->flags & (TF_SCROLL_X | TF_SCROLL_Y)) && lumiv_is_str(snap) && lumiv_vocab(snap) == LUMIVV_CHILD)")]),
        ("the last page goes one back", "a throw back from the last page stops at the one before", [
            (TREE_SCROLL, "    if ((r->flags & (TF_SCROLL_X | TF_SCROLL_Y)) && lumiv_is_str(snap) && lumiv_vocab(snap) == LUMIVV_CHILD)",
             "    if (0 && (r->flags & (TF_SCROLL_X | TF_SCROLL_Y)) && lumiv_is_str(snap) && lumiv_vocab(snap) == LUMIVV_CHILD)")]),
        ("a row's travel down is not judged", "travel down a row is not judged", [
            (TREE_SCROLL, "    if ((r->flags & (TF_SCROLL_X | TF_SCROLL_Y)) && lumiv_is_str(snap) && lumiv_vocab(snap) == LUMIVV_CHILD)",
             "    if (0 && (r->flags & (TF_SCROLL_X | TF_SCROLL_Y)) && lumiv_is_str(snap) && lumiv_vocab(snap) == LUMIVV_CHILD)")]),
        ("one page down", "a throw down past the next page stops at it", [
            (TREE_SCROLL, "    if ((r->flags & (TF_SCROLL_X | TF_SCROLL_Y)) && lumiv_is_str(snap) && lumiv_vocab(snap) == LUMIVV_CHILD)",
             "    if (0 && (r->flags & (TF_SCROLL_X | TF_SCROLL_Y)) && lumiv_is_str(snap) && lumiv_vocab(snap) == LUMIVV_CHILD)")]),
        ("one page up", "a throw up past the previous page stops at it", [
            (TREE_SCROLL, "    if ((r->flags & (TF_SCROLL_X | TF_SCROLL_Y)) && lumiv_is_str(snap) && lumiv_vocab(snap) == LUMIVV_CHILD)",
             "    if (0 && (r->flags & (TF_SCROLL_X | TF_SCROLL_Y)) && lumiv_is_str(snap) && lumiv_vocab(snap) == LUMIVV_CHILD)")]),
        ("a col's travel across is not judged", "travel across a col is not judged", [
            (TREE_SCROLL, "    if ((r->flags & (TF_SCROLL_X | TF_SCROLL_Y)) && lumiv_is_str(snap) && lumiv_vocab(snap) == LUMIVV_CHILD)",
             "    if (0 && (r->flags & (TF_SCROLL_X | TF_SCROLL_Y)) && lumiv_is_str(snap) && lumiv_vocab(snap) == LUMIVV_CHILD)")]),
        ("both ways: the flow is held", "both axes are held, each to its own page", [
            (TREE_SCROLL, "    if ((r->flags & (TF_SCROLL_X | TF_SCROLL_Y)) && lumiv_is_str(snap) && lumiv_vocab(snap) == LUMIVV_CHILD)",
             "    if (0 && (r->flags & (TF_SCROLL_X | TF_SCROLL_Y)) && lumiv_is_str(snap) && lumiv_vocab(snap) == LUMIVV_CHILD)")]),
        ("both ways: a slow release on its page", "one axis inside its neighbours, the other thrown", [
            (TREE_SCROLL, "    if ((r->flags & (TF_SCROLL_X | TF_SCROLL_Y)) && lumiv_is_str(snap) && lumiv_vocab(snap) == LUMIVV_CHILD)",
             "    if (0 && (r->flags & (TF_SCROLL_X | TF_SCROLL_Y)) && lumiv_is_str(snap) && lumiv_vocab(snap) == LUMIVV_CHILD)")]),
        ("a swipe mid-sweep is judged", "an animation's end mid-drag does not cancel the swipe", [
            (TREE_SCROLL, "    if ((r->flags & (TF_SCROLL_X | TF_SCROLL_Y)) && lumiv_is_str(snap) && lumiv_vocab(snap) == LUMIVV_CHILD)",
             "    if (0 && (r->flags & (TF_SCROLL_X | TF_SCROLL_Y)) && lumiv_is_str(snap) && lumiv_vocab(snap) == LUMIVV_CHILD)")]),
        ("a scroll no finger made is not snapped", "a scroll nobody's finger is on is left alone", [
            (TREE_SCROLL, "    tree_scroll_put(scroller, tree_clamp(0, offset, end));\n    return end;",
             "    offset = tree_clamp(0, offset, end);\n    if (record_get_press_kind(scroller) & TIN_SNAP) offset -= "
             "tree_snap_point(scroller, LV_COORD_MIN, LV_COORD_MAX, record_get_scroll(scroller) - offset);\n"
             "    tree_scroll_put(scroller, offset);\n    return end;")]),
        ("a swipe counts from its own press", "a drag LVGL reset is not judged by the next throw", [
            (TREE_SCROLL, "    s_tree_scroll.start = tree_sweep_end(r);",
             "    static int32_t kept;\n    s_tree_scroll.start = kept;\n    kept = tree_sweep_end(r);")]),
        # a patch never begins a drag again on records; the drag limit and the press's start both hold the page
        ("a patch mid-drag does not move the swipe's start", "a patch in one press does not move where the swipe began", [
            (TREE_SCROLL, "static int32_t tree_scroll_limit(int32_t taken, int32_t diff)\n{\n",
             "static int32_t tree_scroll_limit(int32_t taken, int32_t diff)\n{\n    return diff;\n"),
            (TREE_SCROLL, "    tree_scroll_move(vect);\n}",
             "    s_tree_scroll.start = tree_sweep_end(&s_tree.n[s_tree.scroller]);\n    tree_scroll_move(vect);\n}")]),
        # a hidden record has no box to rest on, so only the start counted from it (the next claim) shows the skip
        ("a hidden child is no page", "a hidden child is no page", [
            (TREE_SCROLL, "    if ((r->flags & (TF_SCROLL_X | TF_SCROLL_Y)) && lumiv_is_str(snap) && lumiv_vocab(snap) == LUMIVV_CHILD)",
             "    if (0 && (r->flags & (TF_SCROLL_X | TF_SCROLL_Y)) && lumiv_is_str(snap) && lumiv_vocab(snap) == LUMIVV_CHILD)")]),
        ("a swipe counts from a shown page", "a swipe is counted from a visible page", [
            (TREE_SCROLL, "        if (kid->flags & TF_HIDDEN) continue;", "        if (0) continue;")]),
    ],
    "test_ota_screen": [
        ("an update lets the document go", "an accepted update clears the glass before it writes", [
            (OTA, "    lumilang_unload();\n    panel_display_full_next();", "    panel_display_full_next();")]),
        ("the notice is the ground alone", "the ground alone is the screen up, and costs less", [
            (LUMILANG, "    lv_obj_add_event_cb(screen, ground_draw,", "    lv_obj_create(screen);\n    lv_obj_add_event_cb(screen, ground_draw,")]),
        ("the notice costs less than the document", "the ground alone is the screen up, and costs less", [
            (LUMILANG, "    screen_forget();   /* the ground alone", "    (void) 0;   /* the ground alone")]),
        ("the notice says the update started", "it says the update started", [
            (LUMILANG, "strcmp(s_said, notice) && text_keep(&s_said, notice))", "strcmp(s_said, notice) && 0)")]),
        ("the rig reads the ground's words", "it says the update started", [
            (LUMILANG, "{ return s_said ? s_said : \"\"; }", "{ return \"\"; }")]),
        ("the top layer is hidden", "and the top layer is hidden", [
            (LUMILANG, "    lv_obj_add_flag(lv_layer_top(), LV_OBJ_FLAG_HIDDEN);\n    ground_say",
             "    lv_obj_add_flag(lv_layer_top(), 0);\n    ground_say")]),
        ("a render while it holds the glass is refused", "a render while the update holds the glass is refused", [
            (LUMILANG, "    if (s_unloaded) return LUMILANG_ERR_INVALID_STATE;", "    if (0) return LUMILANG_ERR_INVALID_STATE;")]),
        ("a backlit panel shows each percentage", "a backlit panel shows each percentage", [
            (OTA, "panel_display_is_epd() ? percent / EPD_STEP * EPD_STEP : percent", "percent / EPD_STEP * EPD_STEP")]),
        ("e-paper shows 0, 50 and 100 %", "e-paper changes its text only", [
            (OTA, "panel_display_is_epd() ? percent / EPD_STEP * EPD_STEP : percent", "panel_display_is_epd() ? percent : percent")]),
        ("a failure is said", "a failure is said on the indicator", [
            (OTA, "    lumilang_unload_notice(text);\n    s_restore_ms", "    s_restore_ms")]),
        ("the failure stays 3 s", "for 3 s, with the document still let go", [
            (OTA, "    s_restore_ms = now_ms() + FAILED_MS;", "    s_restore_ms = now_ms() + FAILED_MS / 2;")]),
        ("the view and input come back", "then the app renders again, the indicator is gone and input is back", [
            (LUMILANG, "    if (s_hid_top) lv_obj_remove_flag(lv_layer_top(), LV_OBJ_FLAG_HIDDEN);",
             "    if (s_hid_top) lv_obj_remove_flag(lv_layer_top(), 0);")]),
        ("no app gets the lock screen", "with no app in front the lock screen comes back", [
            (OTA, "    else ui_lock_show();", "    else (void) 0;")]),
        ("a failure with nothing cleared changes nothing", "a failure with no update cleared leaves the glass alone", [
            (OTA, "    } else if (!updating && s_phase == SHOWN) {\n        fail();",
             "    } else if (!updating && s_phase != FAILED) {\n        if (s_phase == IDLE) clear();\n        fail();")]),
        ("a stalled update fails", "two minutes without progress is a failure", [
            (OTA, "        if ((int32_t) (now_ms() - heard) > STALL_MS) ota_screen_failed(",
             "        if (0 && heard) ota_screen_failed(")]),
        ("progress read after the clock is no stall", "progress that lands while the service reads the clock", [
            (OTA, "        if ((int32_t) (now_ms() - heard) > STALL_MS) ota_screen_failed(",
             "        uint32_t now = now_ms();\n        heard = atomic_load(&s_heard_ms);\n"
             "        if (now - heard > STALL_MS) ota_screen_failed(")]),
        ("a store version clears once", "a store version clears once unasked", [
            (OTA, "    return asked || !again;", "    return asked || again;")]),
    ],
    "test_lumilang_stamp": [
        ("a tap's emit carries origin 'p'", "a tap writes the local page and reports it", [(STAMP, "    *origin = 'p';", "    *origin = 'h';")]),
        ("an older patch is dropped whole", "a patch older than the tap's stamp is dropped whole", [
            (STAMP, "        if (!stamp_beats(carried, rec)) return false;", "        (void) stamp_beats(carried, rec);")]),
        ("a newer patch replaces the tap", "a newer patch replaces the tap", [
            (LOCAL, "            if (!l->held && (adopted >> sh) & 1u) local_drop(l);", "            (void) adopted;")]),
        ("and in place", "a newer patch replaces the tap", [
            (LUMILANG, "    if (same_keys() && patch_or_skip(state_json, report)) return LUMILANG_OK;",
             "    if (0 && same_keys() && patch_or_skip(state_json, report)) return LUMILANG_OK;")]),
        ("a late copy cannot undo a tap", "a late copy of the state cannot undo a tap", [
            (LOCAL, "            l->server = sig;\n            if (!l->held && (adopted >> sh) & 1u) local_drop(l);",
             "            if (!l->held && ((adopted >> sh) & 1u || sig != l->server)) local_drop(l);\n"
             "            l->server = sig;")]),
        ("the other keys of that state still land", "the other keys of that state still land", [
            (LUMILANG, "    if (!state_json && !s_state_owned) {", "    if (s_local_count || (!state_json && !s_state_owned)) {")]),
        ("the record's own stamp is not dropped", "a state whose page is older than the record is dropped", [
            (STAMP, "        if (stamp_same(carried, rec)) continue;", "        (void) stamp_same(carried, rec);")]),
        ("counters compare modulo 2^16", "counters compare modulo 2^16", [(STAMP, "    return d && d < 0x8000u;", "    return d && a > b;")]),
        ("an unstamped message counts as the newest", "an unstamped one naming one counts as the newest", [
            (STAMP, "        stamp_t carried = stamp_carried(per, msg, k, len);\n",
             "        stamp_t carried = stamp_carried(per, msg, k, len);\n        if (!msg.ok) return false;\n")]),
        ("an unshared key is never stamped", "a key the document did not list as shared is never stamped", [
            (STAMP, "        if (s_shared[i].h == h) return (int) i;\n    return -1;",
             "        if (s_shared[i].h == h) return (int) i;\n    return cnt ? 0 : -1;")]),
        ("the counter passes every stamp it sees", "a panel's counter goes past the largest stamp", [
            (STAMP, "    if (msg.ok) clock_see(msg.n);", "    if (0) clock_see(msg.n);")]),
        ("a new document starts the records over", "a new document drops the records", [
            (STAMP, "        atomic_store(&s_shared[n].rec, 0);\n", "")]),
    ],
    "test_lumilang_oom": [
        ("a document with room builds", "with room, the big document builds", [
            (LUMILANG, "    if (s_memory_refused == mark) return LUMILANG_OK;", "    if (s_memory_refused == mark && 0) return LUMILANG_OK;")]),
        ("the reserve is never touched", "refused for memory, the reserve never touched", [
            (LUMINODE, "    size_t want = n + LUMINODE_HEAP_RESERVE, free_now", "    size_t want = n, free_now")]),
        ("a refusal does not stick", "with the memory back, the same document builds", [
            (LUMILANG, "    if (s_memory_refused == mark) return LUMILANG_OK;", "    if (s_memory_refused == mark && !s_memory_refused) return LUMILANG_OK;")]),
        ("a failed allocation refuses the document", "failed in turn, refuses the document whole", [
            (LUMILANG, "    if (s_memory_refused == mark) return LUMILANG_OK;", "    if (s_memory_refused == mark || 1) return LUMILANG_OK;")]),
        ("a sheet short of memory is refused", "a layer is refused the same", [
            (LUMILANG, "        tree_layers_drop();   /* never records pointing into the document freed next */\n        parsed_free(&p);",
             "        tree_layers_drop();   /* never records pointing into the document freed next */\n        (void) p;")]),
    ],
    "test_lumilang_value_corpus": [
        ("every corpus case reads as the corpus says", "every corpus case reads", [
            (NUMBER, "return number_hold(a + b);", "return number_hold(a - b);")]),
        ("each case's keys and refusal", "keys and refusal are what the compiler extracts", [
            (VALUE, "if (length >= VALUE_KEY_LENGTH) return false;", "if (length >= 4) return false;")]),
    ],
    "test_lumilang_python_caps": [
        ("python is not announced before it is up", "python is not announced before", [
            (LUMILANG, "    if (lumilang_python_ready()) return CAPS_NAMED(", "    if (1) return CAPS_NAMED(")]),
        ("it comes up", "it comes up", [
            (PYTHON, "    return cap_python_up(&PYTHON_HOST);", "    return (void) cap_python_up(&PYTHON_HOST), false;")]),
        ("and is announced once it is", "and is announced once it is", [
            (LUMILANG, "    if (lumilang_python_ready()) return CAPS_NAMED(", "    if (0) return CAPS_NAMED(")]),
    ],
    "test_lumilang_python_frame": [
        ("a script with no timer wakes none", "a script with no timer runs its top level and wakes none", [
            (PYTHON, "    if (!cap_python_due(now, &wait, &frame)) {", "    if (!cap_python_due(now, &wait, &frame) && 0) {"),
            (PYTHON, "        lv_timer_set_period(s_python_timer, wait);", "        lv_timer_set_period(s_python_timer, 33);")]),
        ("every(1000) wakes once a second", "every(1000) wakes 10 times in 10 s", [
            (PYTHON, "        lv_timer_set_period(s_python_timer, wait);", "        lv_timer_set_period(s_python_timer, 33);")]),
        ("a newer, shorter every() wakes early", "an every(40) registered at 1000 ms runs at 1040 ms", [
            (PYTHON, "        lv_timer_set_period(s_python_timer, wait);",
             "        lv_timer_set_period(s_python_timer, wait < 1000 ? 1000 : wait);")]),
        ("each drawn frame runs the handler", "each frame drawn runs the handler once", [
            (TREE_REFRESH, "    if (s_python_hook) s_python_hook(PYTHON_FRAME, NULL);", "    (void) 0;")]),
        ("a handler at rest asks for no frame", "a handler that changed nothing asks for no frame", [
            (PYTHON, "        if (cap_python_frame(lv_tick_get())) python_arm();",
             "        if (cap_python_frame(lv_tick_get())) python_arm(), surface_frame_request();")]),
    ],
    "test_lumilang_cc": [
        ("a source naming no test macro is one object", "is one object for every test", [
            (LUMILANG_CC, "    made = _object(source, shared)", "    made = _object(source, flags)")]),
        ("a test's macros reach only the sources that name them", "a source naming one is built with the test's flags", [
            (LUMILANG_CC, "    return _object(source, flags) if _names_any(", "    return _object(source, flags) if False and _names_any(")]),
        ("an unlisted deprecated call fails", "no row lists fails", [
            (LUMILANG_CC, "for key, count in (found - listed).items()]", "for key, count in (found - found).items()]")]),
        ("a row whose call is gone fails", "a row whose call is gone fails", [
            (LUMILANG_CC, "for key, count in (listed - found).items()]", "for key, count in (listed - listed).items()]")]),
        ("the records build is another object", "the records build is another object", [
            (LUMILANG_CC, '    if records:\n        return [*flags, "-DLUMILANG_RECORDS=1"', '    if False:\n        return [*flags, "-DLUMILANG_RECORDS=1"')]),
    ],
    "test_lumilang_scope": [
        ("a copy's scope ends _<i>", "a, a.p, then a copy per i", [
            (SCOPE, "    if (up.copy) sn += snprintf(", "    if (0 && up.copy) sn += snprintf(")]),
        ("every fixture's scopes are lumilangexpand.js's", "equal lumilangexpand.js", [
            (SCOPE, "    if (i >= total || b->err) return false;", "    if (i >= total - (total > 2) || b->err) return false;")]),
        ("a key takes its scope's prefix", "lvl in a reads a.lvl", [
            (SCOPE, "    LUMILANG_TRACE_READ(pre, plen, name, len);", "    LUMILANG_TRACE_READ(pre, plen, name, len);\n    plen = 0;")]),
        ("/key reads the document's key", "/lvl in a is the document's lvl", [
            (SCOPE, "    if (*n && **p == '/') { (*p)++; (*n)--; return 0; }", "    if (0 && *n && **p == '/') { (*p)++; (*n)--; return 0; }")]),
        (".key is the key as written", ".it in a is the key as written", [
            (SCOPE, "    return !verb && (local || (*n && **p == '.')) ? 0 : s;", "    return !verb && local ? 0 : s;")]),
        ("a prefix past 96 is refused", "a prefix past 96 is refused", [
            (SCOPE, "    if (up.plen + idn + 5u >= XP_PREFIX) {", "    if (0 && up.plen + idn + 5u >= XP_PREFIX) {")]),
        ("nesting stops at eight", "a 9th nests no further", [
            (SCOPE, "!ids || up.depth >= XP_DEPTH) return false;", "!ids || up.depth >= XP_DEPTH + 1) return false;")]),
        ("the written-out document nests at most 32", "and one a level deeper is refused", [
            (SCOPE, "    if (b->level + 1 > LUMINODE_MAX_DEPTH) { b->err = LUMINODE_E_TOO_DEEP; return; }\n",
             "    if (b->level + 1 > LUMINODE_MAX_DEPTH + 1) { b->err = LUMINODE_E_TOO_DEEP; return; }\n")]),
        ("at most 12 files name a component scope", "file(s) name a component scope (at most", [
            (MATH, "#ifndef LUMILANG_MATH_H\n", "#ifndef LUMILANG_MATH_H\n/* lumis_build() */\n")]),
        ("at most 5 places read a state name", "lumis_state call(s) (at most", [
            (SCOPE, "    v = lumis_state(state, t, s, name, len, local);\n",
             "    v = lumis_state(state, t, s, name, len, local);\n    v = lumis_state(state, t, s, name, len, local);\n")]),
        ("one call puts a scope's prefix on a name", "a scope's prefix is put on a name by one call", [
            (SCOPE, "    if (!lumiv_ok(v)) v = lumiv_get_name2(state, pre, plen, name, len);\n",
             "    if (!lumiv_ok(v)) v = lumiv_get_name2(state, pre, plen, name, len);\n"
             "    if (!lumiv_ok(v)) v = lumiv_get_name2(state, pre, plen, name, len);\n")]),
    ],
    "test_lumilang_global": [
        ('a global with no host value shows its default', 'shows its declared default, not a state key of that name', [
            (GLOBAL, '    *out = fed ? lumiv_of(s_global_document, slot->node) : declared;',
             '    *out = fed ? lumiv_of(s_global_document, slot->node) : lumiv_none();')]),
        ('a moved global reads again only its readers', 'a moved global reads again only the record that reads it', [
            (SCOPE, '        if (keys_noting()) rd_bucket((uint8_t) (global - 1));',
             '        if (keys_noting()) rd_bucket(0);')]),
        ('a moved global is patched, nothing built', 'a moved global is patched into the widget bound to it', [
            (LUMILANG, '    bool patched = fast_patch(s_state_owned);\n    s_wr_on = s_server_pass = false;\n    if (patched) {',
             '    bool patched = false;\n    s_wr_on = s_server_pass = false;\n    if (patched) {')]),
        ('a patched global starts its look', 'a patched global starts the look whose condition it makes true', [
            (TREE_LOOKS, '            else if (en->cond == LC_BIND || en->cond == LC_CHANGE) any |= look_eval(&n, en, c, now);',
             '            else if (en->cond == LC_CHANGE) any |= look_eval(&n, en, c, now);')]),
        ('a feed under another screen patches nothing', "a feed while the document's screen is not the one shown", [
            (LUMILANG, '    if (!retained_up()) return 0;\n    s_wr_on = s_server_pass = true;',
             '    s_wr_on = s_server_pass = true;')]),
        ('an undeclared global costs nothing', 'an unchanged or undeclared global is no patch, no build and no redraw', [
            (GLOBAL, '    if (s_global_want & (1u << slot))   /* the buckets global_of notes */\n        s_global_moved |=',
             '    s_global_moved |=')]),
        ('the host asks which keys are wanted', 'the host can ask which keys the document on the glass wants', [
            (GLOBAL, '    return g && (s_global_want & (1u << (g - s_global)));',
             '    return g != NULL;')]),
        ('the want callback only on a change', 'the want callback is silent for a document with no globals', [
            (GLOBAL, '        if (s_global_want_callback) s_global_want_callback();',
             '        (void) s_global_want_callback;')]),
        ('a hidden flip is one patch pass', 'a global that flips a `hidden` is one patch pass', [
            (LUMILANG, '    bool patched = fast_patch(s_state_owned);\n    s_wr_on = s_server_pass = false;\n    if (patched) {',
             '    bool patched = false;\n    s_wr_on = s_server_pass = false;\n    if (patched) {')]),
        ('a component reads the global unscoped', "inside a component a declared global is the host's", [
            (SCOPE, '    unsigned global = global_of(lumis_globals(t), name, len, &g);',
             '    unsigned global = LUMIS_INDEX(s) == 0 ? global_of(lumis_globals(t), name, len, &g) : 0;')]),
        ('a set naming a global is dropped', "a `set` naming a global is dropped: the host's value stays", [
            (LOCAL, '    if (global_is(owned_globals(), key, klen)) {\n',
             '    if (global_is(owned_globals(), key, klen)) {\n        char name[LUMILANG_NAME_LENGTH];\n        snprintf(name, sizeof name, "%.*s", (int) klen, key);\n        return lumilang_value_set_number(name, atof(lit)) && lumilang_values_apply() >= 0;\n')]),
        ('the registry refuses past its bounds', 'past LUMILANG_GLOBAL_MAX keys or 15 bytes a set is refused', [
            (GLOBAL, 'strpbrk(key, "\\"\\\\")',
             'strpbrk(key, "\\\\")')]),
        ('unchanged sets make one patch', 'a hundred thousand unchanged sets make at most one patch', [
            (GLOBAL, '        return true;\n    bool was_fed',
             '        (void) 0;\n    bool was_fed')]),
    ],
    "test_panel_globals": [
        ('an hour document is fed once a minute', 'binding only g.time.hour, an hour of seconds is one patch', [
            (PANEL_GLOBALS, ': (uint32_t) (60000 - ms % 60000) + 20;',
             ': 1000u;')]),
        ('no time global, no timer', 'a document that declares no time global costs no feeding at all', [
            (PANEL_GLOBALS, ' : !want ? 0 :',
             ' : !want ? 60000 :')]),
        ('seconds tick only while declared', 'g.time.second is a 1 s timer only while a document declares it', [
            (PANEL_GLOBALS, '    s_period = each_second ? 1000 :',
             '    s_period = each_second ? 2000 :')]),
        ('before a sync only valid is fed', 'an unsynced clock shows the declared defaults and valid 0', [
            (PANEL_GLOBALS, '        if (valid || k == K_VALID) lumilang_value_set_number(KEY[k], v[k]);',
             '        if (valid || k != K_VALID) lumilang_value_set_number(KEY[k], v[k]);')]),
        ('the table is the contract', "the injector's keys are globals.json's time, battery and system keys", [
            (PANEL_GLOBALS, '[K_WEEKDAY] = "g.time.weekday"',
             '[K_WEEKDAY] = "g.time.wday"')]),
        ('no system key, no figure read', 'a document that declares no system key reads no system figure', [
            (PANEL_GLOBALS, '    feed_system(s_system_want);',
             '    feed_system(wanted_of(SYSTEM_KEY, S_N) | 1u);')]),
        ('system keys ride the clock pass', 'declared system keys are fed once a second in the clock', [
            (PANEL_GLOBALS, '    feed_system(s_system_want);\n    bool each_second',
             '    bool each_second'),
            (PANEL_GLOBALS, '    feed_and_plan();\n    lumilang_values_apply();\n    return true;',
             '    feed_and_plan();\n    lumilang_values_apply();\n    feed_system(s_system_want);\n    lumilang_values_apply();\n    return true;')]),
        ('an unmoved figure is no patch', 'a system figure that did not move makes no patch', [
            (GLOBAL, '        return true;\n    bool was_fed',
             '        (void) 0;\n    bool was_fed')]),
        ('a figure the board lacks stays cleared', 'stay cleared where the board has none', [
            (PANEL_GLOBALS, '    s_system_want = wanted_of(SYSTEM_KEY, S_N) & s_system_readable;',
             '    s_system_want = wanted_of(SYSTEM_KEY, S_N);')]),
        ('an LCD level moves once a minute', 'a discharge from 100 to 0 % estimated from the voltage', [
            (PANEL_GLOBALS, '#define LCD_LEVEL_MS 60000',
             '#define LCD_LEVEL_MS 0')]),
        ('e-paper levels are steps of 10', 'a discharge from 100 to 0 % on e-paper is at most 11 level steps', [
            (PANEL_GLOBALS, 'unsigned step = paper ? 10 :',
             'unsigned step = paper ? 5 :')]),
        ('no battery key, no patch', 'a discharge while no document declares a battery key makes no patch', [
            (PANEL_GLOBALS, '    return s_clock && wanted_of(BATTERY_KEY, B_N);\n}',
             '    return s_clock != NULL;\n}')]),
        ('no cell feeds present 0 only', 'a board that measures no cell feeds g.batt.present 0', [
            (PANEL_GLOBALS, '        else lumilang_value_clear(BATTERY_KEY[at]);',
             '        else lumilang_value_set_number(BATTERY_KEY[at], 0);')]),
        ('a step while asleep is a new glass', 'a step that moved while the panel slept is a new glass at the next wake', [
            (PANEL_GLOBALS, '.estimate = (facts >> 5) & 3u, .shown',
             '.estimate = (facts >> 4) & 3u, .shown')]),
        ('a level moves past its margin', 'a step moves once the reading passes its boundary by 2 points', [
            (PANEL_GLOBALS, 'margin = paper ? 3 : 2,',
             'margin = paper ? 3 : 1,')]),
        ('a clock stepped back still feeds', 'a clock stepped back is fed again at once', [
            (PANEL_GLOBALS, '    if (ms < s_due && s_due - ms <= s_period) return false;',
             '    if (ms < s_due) return false;')]),
        ('a zone is a POSIX rule or refused', 'a POSIX rule is taken and anything else refused', [
            (PANEL_TIME, '0123456789+-,./:<>"',
             '0123456789+-,./:<>%"')]),
        ('an ignored set patches nothing', 'a million sets of a key nothing declares patch nothing', [
            (GLOBAL, '    if (s_global_want & (1u << slot))   /* the buckets global_of notes */\n        s_global_moved |=',
             '    s_global_moved |=')]),
    ],
    "test_lumilang_guard": [
        ('a percent of a hugging parent is counted', 'a 50% height in a hugging col is a fixed share of the col measured', [
            (TREE_LAYOUT, '        s_guard.percent_of_content += counts && tree_hugs(parent, axis == 0);',
             '        s_guard.percent_of_content += counts && tree_hugs(parent, axis == 0) && !counts;'),
        ]),
        ("an app's five events reach the host, none local", 'a state-bound emit reach the host, none marked local', [
            (REPORT, '    return s_doc_local;\n}',
             '    return true;\n}')]),
        ('a local load marks all five local', 'all five marked local', [
            (LUMILANG, '    p->local = s_loading_local;\n',
             '    p->local = false;\n')]),
        ("an app's state cannot patch a local screen", "an app's state cannot patch a local screen", [
            (LUMILANG, '    if (!retained_up() || s_doc_local) return LUMILANG_ERR_INVALID_STATE;',
             '    if (!retained_up()) return LUMILANG_ERR_INVALID_STATE;')]),
        ("a local text sent by an app is rebuilt as the app's", 'is rebuilt as its own, not patched into the local one', [
            (LUMILANG, ' && fp == s_doc_fingerprint && s_doc_local == s_loading_local;',
             ' && fp == s_doc_fingerprint;')]),
        ("a local sheet's events are local, an app pane's not", 'a local sheet over an app marks its events local', [
            (REPORT, 'if (s_sheets[slot].at == at) return s_sheets[slot].p.local;',
             'if (s_sheets[slot].at == at) return s_doc_local;')]),
        ('a document swipe reaches the host, not local', 'a document swipe reaches the host, not marked local', [
            (ACTION, '    if (!reported && s_swipe[i].verb) verb_report(',
             '    if (reported && s_swipe[i].verb) verb_report(')]),
        ('a verb reaches the host as written', 'a verb, however it is spelled, reaches the host unchanged', [
            (REPORT, 'LUMILANG_EVENT_VALUE : LUMILANG_EVENT_VERB, .verb = verb, .from = from,',
             "LUMILANG_EVENT_VALUE : LUMILANG_EVENT_VERB, .verb = verb + (*verb == '.'), .from = from,")]),
        ('a huge bound width is held at 4096', 'n_width_state_huge.lumi.json: its size is 4096 px', [
            (DISPLAY, '    double held = v > LUMILANG_SIZE_MAX ? LUMILANG_SIZE_MAX : lo;',
             '    double held = v > LUMILANG_SIZE_MAX ? LUMILANG_SIZE_MAX - 1 : lo;')]),
        ('a negative bound width is held at 0', 'n_width_state_neg.lumi.json: its size is 0 px', [
            (DISPLAY, '    double held = v > LUMILANG_SIZE_MAX ? LUMILANG_SIZE_MAX : lo;',
             '    double held = v > LUMILANG_SIZE_MAX ? LUMILANG_SIZE_MAX : lo + 1;')]),
        ('a huge computed width is held at 4096', 'n_width_expr_huge.lumi.json: its size is 4096 px', [
            (DISPLAY, '    double held = v > LUMILANG_SIZE_MAX ? LUMILANG_SIZE_MAX : lo;',
             '    double held = v > LUMILANG_SIZE_MAX ? LUMILANG_SIZE_MAX - 1 : lo;')]),
        ('4096 px is kept', '4096 px is the edge itself: kept, not counted', [
            (DISPLAY, '    if (v >= lo && v <= LUMILANG_SIZE_MAX) return v;',
             '    if (v >= lo && v < LUMILANG_SIZE_MAX) return v;'),
            (DISPLAY, '    return v >= lo && v <= LUMILANG_SIZE_MAX ? v :',
             '    return v >= lo && v < LUMILANG_SIZE_MAX ? v :')]),
        ('4097 px is held and counted', '4097 px is held at 4096 and counted', [
            (DISPLAY, '    s_guard.sizes_clamped++;\n    LUMILOG(W, 129,',
             '    LUMILOG(W, 129,')]),
        ('an expression of 4096 is kept', 'an expression of 4096 is the edge too', [
            (DISPLAY, '    if (v >= lo && v <= LUMILANG_SIZE_MAX) return v;',
             '    if (v >= lo && v < LUMILANG_SIZE_MAX) return v;'),
            (DISPLAY, '    return v >= lo && v <= LUMILANG_SIZE_MAX ? v :',
             '    return v >= lo && v < LUMILANG_SIZE_MAX ? v :')]),
        ('an expression of 4097 is held and counted', 'an expression of 4097 is held at 4096 and counted', [
            (DISPLAY, '    s_guard.sizes_clamped++;\n    LUMILOG(W, 129,',
             '    LUMILOG(W, 129,')]),
        ('100mm is 591 px', '100mm is 591 px at 150 dpi: kept, not counted', [
            (DISPLAY, '    return LUMILANG_PX((int32_t) lumim_millimetres_px(milli, dpi));',
             '    return LUMILANG_PX((int32_t) lumim_millimetres_px(milli, dpi) + 1);')]),
        ('1000mm is held at 4096 and counted', '1000mm is 5906 px: held at 4096 and counted', [
            (DISPLAY, '        return LUMILANG_PX(size_in_range_int((int32_t) (milli / 25400u * dpi + milli % 25400u * dpi / 25400u), 0));',
             '        return LUMILANG_PX(LUMILANG_SIZE_MAX);')]),
        ('max-lines 1e30 is held at 16', 'max-lines 1e30 is held at 16', [
            (BUILD, '    s_guard.sizes_clamped++;\n    LUMILOG(W, 133,',
             '    LUMILOG(W, 133,')]),
        ("a line's height hug is its group's", "a line's height 'hug' is its group's", [
            (SHAPES, '        s_guard.sizes_clamped++;\n        LUMILOG(W, 132,',
             '        LUMILOG(W, 132,')]),
        ("a repeat's count 1000 is held at 255", "a repeat's count 1000 is held at 255", [
            (BUILD, '        s_guard.sizes_clamped++;\n        LUMILOG(W, 171,',
             '        LUMILOG(W, 171,')]),
        ("a shapes group's repeat count 1000 is held at 255", "a shapes group's repeat count 1000 is held at 255", [
            (BUILD, '        s_guard.sizes_clamped++;\n        LUMILOG(W, 171,',
             '        LUMILOG(W, 171,')]),
        ('a repeated member name is refused and counted', 'a corpus document with a repeated member name is refused', [
            (LUMINODE, '__atomic_add_fetch(&luminode_duplicates_refused, 1u, __ATOMIC_RELAXED);',
             '__atomic_add_fetch(&luminode_duplicates_refused, 0u, __ATOMIC_RELAXED);')]),
        ('a state with a repeated key is not read', 'a state with a repeated key is not read', [
            (LUMINODE, '    fail(b, LUMINODE_E_DUPLICATE);',
             '    (void) b;')]),
        ('a 72 KB state is refused as a load and a patch', 'a 72 KB state is refused as a load and as a patch', [
            (LUMILANG, '    if (bytes <= LUMILANG_STATE_MAX_BYTES) return false;',
             '    if (bytes <= 3u * LUMILANG_STATE_MAX_BYTES) return false;')]),
        ("the readings example's state goes through", 'the example state ha_widgets_readings', [
            (LUMILANG, '    if (bytes <= LUMILANG_STATE_MAX_BYTES) return false;',
             '    if (bytes <= LUMILANG_STATE_MAX_BYTES / 256u) return false;')]),
        ("the camera example's state goes through", 'the example state ha_widgets_camera', [
            (LUMILANG, '    if (bytes <= LUMILANG_STATE_MAX_BYTES) return false;',
             '    if (bytes <= LUMILANG_STATE_MAX_BYTES / 256u) return false;')]),
        ('a camera past its range is held and counted', 'are held at 1000 and 1000, four counted', [
            (SCENE, '        s_guard.camera_held++;\n',
             '')]),
    ],
    "test_lumilang_line_points": [
        ('points land within 1 px of a reference', 'turned, polar and plain points land within 1 px of a reference', [
            (LINE_GEOM, '    return (int32_t) (value >= 0 ? (value + 32768) >> 16 : -((-value + 32768) >> 16));',
             '    return (int32_t) (value >= 0 ? (value + 49152) >> 16 : -((-value + 32768) >> 16));'),
        ]),
    ],
    "test_lumilang_dev3": [
        ('a state-only change builds nothing', 'a state-only change does not rebuild the tree', [SAME_DOCUMENT_REBUILT]),
        ('a patch reports the screen up', 'and answers with the report of the screen that is up', [
            (LUMILANG, '    if (fed && server_pass(st)) {\n        *report = s_last_report;',
             '    if (fed && server_pass(st)) {\n        (void) s_last_report;')]),
        ('the bound widgets move', 'a state-only change updates the widgets bound to it', [TEXT_PATCH_DROPPED]),
        ('and move back', 'and moves them back when the state moves back', [
            (TREE_READ, '    r->state &= (uint8_t) ~(r->kind == TK_TOGGLE ? TST_DISABLED : TST_DISABLED | TST_CHECKED);',
             '    r->state &= (uint8_t) ~(r->kind == TK_TOGGLE ? 0 : TST_CHECKED);')]),
        ('a checked flip is patched', 'a checked flip patches the node without a rebuild', [
            (TREE_READ, '    if (lumiv_ok(chk) && (lumiv_is_true(chk) || truthy(c, chk))) r->state |= TST_CHECKED;',
             '    if (0) r->state |= TST_CHECKED;')]),
        ('and unchecked', 'and back\n', [
            (TREE_READ, '    r->state &= (uint8_t) ~(r->kind == TK_TOGGLE ? TST_DISABLED : TST_DISABLED | TST_CHECKED);',
             '    r->state &= (uint8_t) ~(r->kind == TK_TOGGLE ? TST_DISABLED : TST_DISABLED);')]),
        ('a conditional flip is patched', 'a conditional flip is patched in place, nothing built', [
            (TREE_DOCUMENT, '    if (!(s_tree.n[at].bound & TREE_READS_HIDDEN)) return true;   /* a `hidden` that reads no state stays */',
             '    if (1) return true;   /* a `hidden` that reads no state stays */')]),
        ('a class pick is patched', 'a conditional style class is patched in place, nothing built', [
            (TREE_DOCUMENT, '    if (fold == r->picks) return true;\n    if (*held)',
             '    if (1) return true;\n    if (*held)')]),
        ('a border pick is patched', 'a pick that moves a border its always-on class states', [
            (TREE_DOCUMENT, '    if (fold == r->picks) return true;\n    if (*held)',
             '    if (1) return true;\n    if (*held)')]),
        ('a value beside a list is patched', 'a value beside an `each` whose rows read only their item is patched', [SAME_DOCUMENT_REBUILT]),
        ('rows that read a key read it', 'and a list whose rows read a state key reads its new value', [TEXT_PATCH_DROPPED]),
        ('a changed document is built', 'a changed document falls back to a rebuild', [CHANGED_DOCUMENT_KEPT]),
        ('a bound height is patched', 'a bound height patches without rebuilding', [SAME_DOCUMENT_REBUILT]),
        ('the box takes the new height', 'and moves the box to the new height', [HEIGHT_PATCH_DROPPED]),
        ('an absent height builds at min', 'a bound height with no state value uses `min` at build', [
            (BUILD, '    int32_t min = lumiv_ok(a) ? lumiv_int(a, 0) : 0;',
             '    int32_t min = lumiv_ok(a) ? lumiv_int(a, 0) + 1 : 0;')]),
        ('an absent height stays on a patch', 'and the same absent value does not move it on a patch', [
            (LUMILANG, '    if (state_unchanged(st)) {\n        luminode_free(st);\n        *report = s_last_report;\n        return true;',
             '    if (state_unchanged(st)) {\n        luminode_free(st);\n        *report = s_last_report;\n        return false;')]),
        ('an expression height is patched', 'an expr-arm bound height patches without rebuilding', [SAME_DOCUMENT_REBUILT]),
        ('an unresolved expression height builds at min', 'an expr-arm bound height with no state value uses `min` at build', [
            (BUILD, '    int32_t min = lumiv_ok(a) ? lumiv_int(a, 0) : 0;',
             '    int32_t min = lumiv_ok(a) ? lumiv_int(a, 0) + 1 : 0;')]),
        ('an unresolved expression height stays on a patch', 'and the same unresolved name does not move it on a patch', [
            (LUMILANG, '    if (state_unchanged(st)) {\n        luminode_free(st);\n        *report = s_last_report;\n        return true;',
             '    if (state_unchanged(st)) {\n        luminode_free(st);\n        *report = s_last_report;\n        return false;')]),
        ('a patch needs no document text', 'lumilang_patch() moves bound values with the document text freed', [
            (LUMILANG, '    if (same_keys() && patch_or_skip(state_json, report)) return LUMILANG_OK;\n    WHY_SCREEN("keys");',
             '    if (0 && same_keys() && patch_or_skip(state_json, report)) return LUMILANG_OK;\n    WHY_SCREEN("keys");')]),
        ('a structural state is patched', 'a structural state is patched from the retained parsed tree, nothing built', [
            (TREE_DOCUMENT, '    if (!(s_tree.n[at].bound & TREE_READS_HIDDEN)) return true;   /* a `hidden` that reads no state stays */',
             '    if (1) return true;   /* a `hidden` that reads no state stays */')]),
        ('and the bar comes back', 'and the bar comes back when the state moves back', [
            (TREE_READ, '    r->flags = (uint8_t) (hidden ? r->flags | TF_HIDDEN : r->flags & ~TF_HIDDEN);',
             '    r->flags = (uint8_t) (hidden || was ? r->flags | TF_HIDDEN : r->flags & ~TF_HIDDEN);')]),
        ('the same text is not parsed again', 'the same text with a structural state is patched, the text not parsed again', [SAME_DOCUMENT_REBUILT]),
        ('a hidden flip hides that subtree alone', 'a `hidden` that flips hides that subtree alone, kept', [
            (TREE_DOCUMENT, '    if (!(s_tree.n[at].bound & TREE_READS_HIDDEN)) return true;   /* a `hidden` that reads no state stays */',
             '    if (1) return true;   /* a `hidden` that reads no state stays */')]),
        ('flipping back shows the same subtree', 'flipping back shows the same subtree in its place', [
            (TREE_READ, '    r->flags = (uint8_t) (hidden ? r->flags | TF_HIDDEN : r->flags & ~TF_HIDDEN);',
             '    r->flags = (uint8_t) (hidden || was ? r->flags | TF_HIDDEN : r->flags & ~TF_HIDDEN);')]),
        ('the shown subtree is patched', 'and the subtree it shows is patched like the rest', [TEXT_PATCH_DROPPED]),
        ('a gate after a connector screen hides in place', 'a gate on the screen that replaced a connector screen hides in place', [
            (TREE_DOCUMENT, '    if (!(s_tree.n[at].bound & TREE_READS_HIDDEN)) return true;   /* a `hidden` that reads no state stays */',
             '    if (1) return true;   /* a `hidden` that reads no state stays */')]),
        ('a button text whose key leaves prints nothing', "a button's text whose key leaves the state prints nothing in place", [TEXT_PATCH_DROPPED]),
        ('and its new text when the key comes back', 'and shown with its new text when the key comes back', [TEXT_PATCH_DROPPED]),
        ('a button built without its key shows it later', "a button built without its text's key shows it when the key comes", [TEXT_PATCH_DROPPED]),
        ('a text list builds joined', 'a text list builds joined: keys, expressions with digits, a step', [
            (VALUE, '    unsigned length = number_text(value, decimals < 0 ? 4 : decimals, pad, out);',
             '    unsigned length = number_text(value, decimals < 0 ? 4 : decimals + 1, pad, out);')]),
        ('text lists are patched in place', 'a state that moved their keys patches them in place, building nothing', [TEXT_PATCH_DROPPED]),
        ('another key passes every list over', 'a state that moved another key passes every list over', [
            (TREE_DOCUMENT, '    if (!keys || (keys & write_mask())) return false;',
             '    if (keys || !(keys & write_mask())) return false;')]),
        ('a key with no value prints nothing', 'a key with no value prints nothing, in place', [
            (VALUE, '    else if (v != VALUE_ABSENT) value_format(',
             '    else value_format(')]),
        ('a moved verb is patched', 'a bound verb that moves inside a subtree its `hidden` gates is patched in place', [
            (LUMILANG, '    if (same_keys() && patch_or_skip(state_json, report)) return LUMILANG_OK;\n    WHY_SCREEN("keys");',
             '    if (0 && same_keys() && patch_or_skip(state_json, report)) return LUMILANG_OK;\n    WHY_SCREEN("keys");')]),
        ('a hidden animation stops redrawing', 'a subtree that animates stops redrawing when its `hidden` hides it', [
            (TREE_DOCUMENT, '    if (!(s_tree.n[at].bound & TREE_READS_HIDDEN)) return true;   /* a `hidden` that reads no state stays */',
             '    if (1) return true;   /* a `hidden` that reads no state stays */')]),
        ('a page its key leaves hides', 'a page its key leaves is hidden and the next one shown', [
            (TREE_DOCUMENT, '    if (!(s_tree.n[at].bound & TREE_READS_HIDDEN)) return true;   /* a `hidden` that reads no state stays */',
             '    if (1) return true;   /* a `hidden` that reads no state stays */')]),
        ('a value under a layer is patched', 'a value under an open layer patches the screen and the layer', [
            (TREE_DOCUMENT, '        if (scrim == TREE_NONE || s_tree.n[scrim].node != layer.h) return true;',
             '        if (1) return true;')]),
        ('a dismissed layer goes', 'and dismissing the layer takes it away', [
            (TREE_DOCUMENT, '    return scrim != TREE_NONE;\n}',
             '    return false;\n}')]),
        ('a layer goes with its screen', "a layer is gone from the top layer once its screen's document is dropped", [
            (LUMILANG, '    screen_forget();   /* the ground alone', '    swap_out();   /* the ground alone')]),
        ("a sheet leaves the screen's patching", "a sheet rendered over the screen does not make the screen's next value rebuild", [
            (LUMILANG, '    sheet_clear(parent, true);\n    parsed_t p;\n    lumilang_err_t err = adopt_doc(doc, fp, len, state_json, &p);',
             '    sheet_clear(parent, true);\n    s_fp_describes_screen = false;\n    parsed_t p;\n    lumilang_err_t err = adopt_doc(doc, fp, len, state_json, &p);')]),
        ('a render reports its depth', 'a render reports the widget levels the document nests', [
            (LUMILANG, '    report->depth = s_tree_deepest;',
             '    report->depth = s_tree_deepest / 4;')]),
        ('the build holds the depth limit', 'the build takes LUMILANG_MAX_DEPTH widget levels, refuses one more, a repeat counting as one, and keeps the screen', [
            (TREE_BUILD, '    if (s_tree_depth > LUMILANG_MAX_DEPTH) {', '    if (s_tree_depth > LUMILANG_MAX_DEPTH + 1) {')]),
        ('a repeat is a level', 'the build takes LUMILANG_MAX_DEPTH widget levels, refuses one more, a repeat counting as one, and keeps the screen', [
            (TREE_SHAPES, '        s_tree_depth++;   /* a repeat is a level of LUMILANG_MAX_DEPTH, as lumilangcheck counts it */', '        /* a repeat is a level of LUMILANG_MAX_DEPTH, as lumilangcheck counts it */'),
            (TREE_SHAPES, '        s_tree_depth--;\n        return copied;', '        return copied;')]),
        ('a foreign screen is refused', 'lumilang_patch() refuses a screen lumilang_load() did not build', [
            (LUMILANG, '    if (!retained_up() || s_doc_local) return LUMILANG_ERR_INVALID_STATE;',
             '    if (s_doc_local) return LUMILANG_ERR_INVALID_STATE;')]),
        ('a streamed document is the same', 'a document read in five-byte pieces renders as its text does', [
            (LUMILANG, '    s_doc_fingerprint = p->doc_fingerprint;',
             '    s_doc_fingerprint = p->doc_fingerprint + 1;')]),
        ('a state tree is patched', 'a state given as a tree patches in place as its text does', [
            (LUMILANG, '    luminode_doc_t *st = given ? given_state() : state_json ?',
             '    luminode_doc_t *st = given ? NULL : state_json ?')]),
        ('a structural state tree is patched', 'and a structural one given as a tree is patched in place too', [
            (LUMILANG, '    luminode_doc_t *st = given ? given_state() : state_json ?',
             '    luminode_doc_t *st = given ? NULL : state_json ?')]),
        ('a refusal says where', 'a document that does not parse is refused at its line and column', [
            (LUMILANG, '    if (doc) return render_tree_doc(doc, fp, len, state_json, report);\n    broke_at(report, at);',
             '    if (doc) return render_tree_doc(doc, fp, len, state_json, report);\n    (void) at;')]),
    ],
    "test_lumilang_shapes": [
        ('a full list first drops the areas another holds', 'twenty bars that grow keep 24 areas on the bars', [
            (DISPLAY, '    if (d->inv_p >= LV_INV_BUF_SIZE) {\n        uint16_t count = 0;', '    if (false) {\n        uint16_t count = 0;')]),
        ('a still full list joins into the bounds', 'a 33rd area apart joins all into their bounds', [
            (DISPLAY, '        surface_dirty_as_one(d, &a);\n', '        surface_dirty_as_one(d, &a);\n        a = surface_area();\n')]),
        ('templates count to the cap', 'four templates of 16 x 16 boxes: 1024 drawn', [SHAPES_CAP_TIGHT]),
        ('one past the cap beside templates', 'one box more beside the templates, 1025: none drawn', [SHAPES_CAP_LOOSE]),
        ('nested instances count to the cap', '16 rows of 16 instances of 4 boxes: 1024 drawn', [SHAPES_CAP_TIGHT]),
        ('one past the cap nested', 'one box more, 1025: none drawn', [SHAPES_CAP_LOOSE]),
        ('240 repeat entries draw', '16 rows of 15 inner repeats, 240 entries: 240 drawn', [(SHAPES, '    if (reps > SHAPES_REPS_MAX) {   /* a shape past the table would lose its outer index */\n',
             '    if (reps > SHAPES_REPS_MAX / 2) {   /* a shape past the table would lose its outer index */\n')]),
        ('256 repeat entries draw nothing', '16 rows of 16, 256 entries: none drawn (F113)', [(SHAPES, '    if (reps > SHAPES_REPS_MAX) {   /* a shape past the table would lose its outer index */\n',
             '    if (reps > SHAPES_REPS_MAX + 32) {   /* a shape past the table would lose its outer index */\n')]),
        ('a third level is counted', 'a repeat three deep is not drawn, its siblings are (F112)', [(SHAPES, '                LUMILOG(W, 112, "a repeat nests one level deep in a shapes group; this one is not drawn");\n                c->rep->ignored_props++;\n', '                LUMILOG(W, 112, "a repeat nests one level deep in a shapes group; this one is not drawn");\n                (void) c;\n')]),
        ('an even box holds no heap', 'a box placed in even steps holds no heap an instance', [SHAPES_NO_TEMPLATE]),
        ('a cosine box holds its place', 'one placed by a cosine holds its place, 4 B an instance', [SHAPES_NO_TEMPLATE]),
        ('a hidden instance holds a bit', 'one hidden by a bound value holds a bit, 1 B at most, an instance', [SHAPES_NO_TEMPLATE]),
        ('a sized instance holds 8 B', 'one sized by its index holds its size and its place, 8 B at most, an instance', [SHAPES_NO_TEMPLATE]),
        ('a label instance holds 8 B', "one label holds its place and its text's start, 8 B at most, an instance", [SHAPES_NO_TEMPLATE]),
        ('a level change patches the group without a', 'a level change patches the group without a rebuild\n', SHAPES_REBUILD),
        ('cells 5..7 relight: the marked areas cover them', 'cells 5..7 relight: the marked areas cover them and no other cell\n', SHAPES_FLUSH_WHOLE),
        ('never the whole group', 'never the whole group\n', SHAPES_FLUSH_WHOLE),
        ('the frame after, drawing only those areas, redraws', 'the frame after, drawing only those areas, redraws only the relit cells\n', SHAPES_FLUSH_WHOLE),
        ('a key the group never reads changes nothing', 'a key the group never reads changes nothing on the glass\n', SHAPES_REBUILD),
        ('cell 4 takes the class stating width 18:', 'cell 4 takes the class stating width 18: its area grows to it\n', SHAPES_DIRTY_NEW_DROPPED),
        ("a record's moved box invalidates its old area", "a record's moved box invalidates its old area and its new one, patched\n", SHAPES_FLUSH_WHOLE),
        ('hidden, it invalidates the area it painted', 'hidden, it invalidates the area it painted\n', SHAPES_DIRTY_OLD_DROPPED),
        ('hidden and moved, it invalidates nothing', 'hidden and moved, it invalidates nothing\n', SHAPES_REBUILD),
        ('shown again, it invalidates where it now is', 'shown again, it invalidates where it now is\n', SHAPES_DIRTY_NEW_DROPPED),
        ('instances 3 and 4 hide: the marked areas', 'instances 3 and 4 hide: the marked areas cover their rows, no other\n', SHAPES_DIRTY_OLD_DROPPED),
        ('resized to 200 px by a patch, the', 'resized to 200 px by a patch, the three shown re-place by their own i\n', SHAPES_REBUILD),
        ('a moved box and an unchanged class: nothing', 'a moved box and an unchanged class: nothing over the polygon is marked\n', SHAPES_SAME_PIXELS_MOVED),
        ('seven coordinates reading `k` look `k` up once', 'seven coordinates reading `k` look `k` up once a patch, and the polygon moves\n', SHAPES_DIRTY_NEW_DROPPED),
        ('with a device-written key held, still once a', 'with a device-written key held, still once a patch\n', SHAPES_DIRTY_NEW_DROPPED),
        ('a device key written next, the polygon reads', 'a device key written next, the polygon reads its value\n', SHAPES_DIRTY_NEW_DROPPED),
        ('a patch of a key no shape reads', 'a patch of a key no shape reads evaluates no coordinate, the group looking once at each key it reads\n', SHAPES_MOVED_KEYS_ALL),
        ('a moved global its polygon reads patches it:', 'a moved global its polygon reads patches it: the polygon is read again and drawn where it now is\n', SHAPES_DIRTY_NEW_DROPPED),
        ('hidden, its three coordinates are not evaluated', 'hidden, its three coordinates are not evaluated\n', SHAPES_HIDDEN_EVALUATED),
        ('shown, it is evaluated and marks where it', 'shown, it is evaluated and marks where it now is, the shape whose keys stayed not read (#1608)\n', SHAPES_TRACE_EVERY_KEY),
        ('a box hidden through a patch of its', 'a box hidden through a patch of its width shows at that width on the frame the clock shows it\n', SHAPES_DIRTY_NEW_DROPPED),
        ('`k` moving within one branch resolves no class,', '`k` moving within one branch resolves no class, and both polygons move\n', SHAPES_PICK_SAME_RESOLVED),
        ('`k` past 50 resolves the one class that', '`k` past 50 resolves the one class that reads it\n', SHAPES_REBUILD),
        ('`v` resolves the class that reads it, and', '`v` resolves the class that reads it, and its polygon is repainted where it stands\n', SHAPES_REBUILD),
        ('eight instances flipping to one branch resolve it', 'eight instances flipping to one branch resolve it once\n', SHAPES_REBUILD),
        ('twelve instances hidden by `v` read no box,', 'twelve instances hidden by `v` read no box, so walk no class\n', SHAPES_REBUILD),
        ('each coordinate compares at most two binary searches', 'each coordinate compares at most two binary searches of compiles: 20 for 1000, 12 for 64\n', SHAPES_COMPILE_LOOKUP_LINEAR),
        ("4 lines whose points read the repeat's `as`", "4 lines whose points read the repeat's `as` draw the pixels of the 4 lines written out\n", SHAPES_RUN_PIXELS_FIRST),
        ('a patch moving `x0`, not a rebuild, moves', 'a patch moving `x0`, not a rebuild, moves them as it moves the lines written out\n', SHAPES_RUN_PIXELS_FIRST),
        ('4 lines whose points read only `as` draw', '4 lines whose points read only `as` draw the lines written out, and again resized\n', SHAPES_RUN_PIXELS_FIRST),
        ('4 lines whose x reads only `as` and', '4 lines whose x reads only `as` and y a key draw the lines written out, fresh and patched\n', SHAPES_RUN_PIXELS_FIRST),
        ('4 kept lines near band edges draw in', '4 kept lines near band edges draw in each of ten bands what the written-out lines draw\n', SHAPES_RUN_PIXELS_FIRST),
        ('4 bars reading keys in points, turn, class', '4 bars reading keys in points, turn, class and hiding draw and mark as written out over 6 patches\n', SHAPES_RUN_HIDDEN_FIRST),
        ('3 spokes whose points read the box draw', '3 spokes whose points read the box draw the spokes written out, and again resized\n', SHAPES_RUN_SHARED_ANY_SIZE),
        ('a repeat hidden by a bound value, patched', 'a repeat hidden by a bound value, patched 4 times, draws and marks as its instances written out\n', SHAPES_RUN_BOX_FIRST),
        ('a repeat placed by a key, patched 4', 'a repeat placed by a key, patched 4 times, draws and marks as its instances written out\n', SHAPES_RUN_BOX_FIRST),
        ('a repeat turned by a key, patched 3', 'a repeat turned by a key, patched 3 times, draws and marks as its instances written out\n', SHAPES_EASED_RECORDABLE),
        ('a repeat turned by a line of its', 'a repeat turned by a line of its index, patched 2 times, draws and marks as its instances written out\n', SHAPES_RUN_TURN_FIRST),
        ('a repeat turned by a line of both', 'a repeat turned by a line of both its indexes, patched 1 times, draws and marks as its instances written out\n', SHAPES_RUN_TURN_FIRST),
        ('a repeat turned by a line of one', 'a repeat turned by a line of one index and bent by the other, patched 1 times, draws and marks as its instances written out\n', SHAPES_RUN_TURN_FIRST),
        ('a repeat turned by a line and hidden', 'a repeat turned by a line and hidden by its index, patched 2 times, draws and marks as its instances written out\n', SHAPES_RUN_TURN_FIRST),
        ('a repeat hidden by its index and a', 'a repeat hidden by its index and a key, patched 2 times, draws and marks as its instances written out\n', SHAPES_RUN_TURN_STEP),
        ('a repeat a closed polygon turned and hidden', 'a repeat a closed polygon turned and hidden by its index, patched 3 times, draws and marks as its instances written out\n', SHAPES_RUN_TURN_STEP),
        ('a repeat lit by a condition on its', 'a repeat lit by a condition on its index and a bound value, patched 4 times, draws and marks as its instances written out\n', SHAPES_RUN_BOX_FIRST),
        ('one document: two line compiles for three coordinates', 'one document: two line compiles for three coordinates and one name\n', SHAPES_COMPILE_NEVER_FOUND),
        ('four template nodes read two texts: two compiles,', 'four template nodes read two texts: two compiles, each instance draws both boxes\n', SHAPES_COMPILE_NEVER_FOUND),
        ('a frame widens the box whose width reads', 'a frame widens the box whose width reads the clock from 10 to 30 px\n', SHAPES_COMPILE_NEVER_FOUND),
        ('such a line holds under 64 B of', 'such a line holds under 64 B of heap an instance on the host\n', SHAPES_FLOATS_NOT_KEPT),
        ('and each holds under 80 B of heap', 'and each holds under 80 B of heap on the host\n', SHAPES_FLOATS_NOT_KEPT),
        ('and such a bar holds under 128 B', 'and such a bar holds under 128 B of heap an instance on the host\n', SHAPES_FLOATS_NOT_KEPT),
        ('a repeat turned by a step a float', 'a repeat turned by a step a float cannot add, patched 1 times, draws and marks as its instances written out\n', SHAPES_TURN_OFF_BY_ONE),
        ('a `shapes` group of 14 cells is one', 'a `shapes` group of 14 cells is one record and none for the cells\n', SHAPES_GROUP_CHILDREN_RECORDED),
        ('and draws all 14 cells itself', 'and draws all 14 cells itself\n', SHAPES_RUN_DRAW_LAST_FRAMED),
        ('seven scattered cells relight in at most 4', 'seven scattered cells relight in at most 4 marked areas\n', SHAPES_DIRTY_FLUSH_TWICE),
        ('and between them the areas still cover every', 'and between them the areas still cover every relit cell\n', SHAPES_DIRTY_FULL_DROPS),
        ("a box's expr class in a bindingless repeat", "a box's expr class in a bindingless repeat is re-read per instance: cells 1..3 go dim, one lit cell left\n", SHAPES_PATCH_INSTANCE_ZERO),
        ('and is not drawn: the static box alone', 'and is not drawn: the static box alone\n', SHAPES_VIS_IGNORES_HIDDEN),
        ("both boxes are drawn in the new theme's", "both boxes are drawn in the new theme's `ok`\n", SHAPES_FILL_TOKEN_SHIFTED),
        ('five instances, each at its own i', 'five instances, each at its own i\n', SHAPES_AT_INDEX_ZERO),
        ('a box 70,000 px high covers the group,', 'a box 70,000 px high covers the group, not a 16-bit remainder of it\n', SHAPES_PATCH_AS_FRAME),
        ('defaults stated or not, the same three boxes', 'defaults stated or not, the same three boxes\n', SHAPES_PERCENT_SHORT),
        ('a class stating width 10 leaves the stated', "a class stating width 10 leaves the stated 100%: the boxes are the group's width\n", SHAPES_PERCENT_SHORT),
        ('so does an own style stating width 10', 'so does an own style stating width 10\n', SHAPES_PERCENT_SHORT),
        ('a width 10 an own style states under', 'a width 10 an own style states under a size class still sizes the box\n', SHAPES_OWN_STYLE_SIZE_UNREAD),
        ('three replacements later, an empty screen holds no', 'three replacements later, an empty screen holds no entry or name\n', SHAPES_OLD_SCOPES_KEPT),
        ("instance a's box sits at its x 20,", "instance a's box sits at its x 20, b's at its x 80: 60 px apart in groups 100 wide\n", SHAPES_RANGE_DRAWS_LAST),
        ('a frame moves the box from y 20', 'a frame moves the box from y 20 % to 70 % and reads no state key\n', SHAPES_PATCH_AS_FRAME),
        ('a patch still re-reads the width: the box', 'a patch still re-reads the width: the box widens to 20 px where it stands, repainting the sides it gained\n', SHAPES_PATCH_AS_FRAME),
        ('a 2x4 nested grid draws the 8 boxes', 'a 2x4 nested grid draws the 8 boxes written out draws, where it draws them\n', SHAPES_PLACES_PLUS_ONE),
        ('a patch hiding row 1 leaves the 4', 'a patch hiding row 1 leaves the 4 boxes of row 0, as written out\n', SHAPES_PLACES_PLUS_ONE),
        ('off the hundredths grid, the lines still draw', 'off the hundredths grid, the lines still draw\n', SHAPES_RANGE_DRAWS_LAST),
        ('and each holds under 300 B of heap', 'and each holds under 300 B of heap on the host\n', SHAPES_GROUP_CHILDREN_RECORDED),
        ('a repeat of 4 boxes placed in even', 'a repeat of 4 boxes placed in even steps draws them written out, fresh and resized\n', SHAPES_AT_INDEX_ZERO),
        ('a repeat of 4 boxes placed by a', 'a repeat of 4 boxes placed by a cosine, odd ones hidden draws them written out, fresh and resized\n', SHAPES_PLACES_PLUS_ONE),
        ('a repeat of 3 boxes placed in even', 'a repeat of 3 boxes placed in even steps draws them written out, fresh and resized\n', SHAPES_AT_INDEX_ZERO),
        ('a repeat of 2 boxes placed by a', 'a repeat of 2 boxes placed by a cosine, the odd one hidden draws them written out, fresh and resized\n', SHAPES_VIS_IGNORES_HIDDEN),
        ('4 lines off the hundredths grid draw what', '4 lines off the hundredths grid draw what the same lines reading a key draw, and again resized\n', SHAPES_RANGE_DRAWS_LAST),
        ('but one reading an eased binding, or whose', 'but one reading an eased binding, or whose class strokes past 255 px, stays a whole shape (over 200 B)\n', SHAPES_STROKES_WIDE_NEVER),
        ('a repeat box that turns by a line,', 'a repeat box that turns by a line, which a box does not use, patched 1 times, draws and marks as its instances written out\n', SHAPES_STEP_X_PLUS_ONE),
        ('a repeat sized by its index, patched 1', 'a repeat sized by its index, patched 1 times, draws and marks as its instances written out\n', SHAPES_PLACES_PLUS_ONE),
        ('a document with no expression, after it, holds', 'a document with no expression, after it, holds no compile\n', SHAPES_COMPILES_LEAKED),
        ('a frame that lands it on the same', 'a frame that lands it on the same pixels marks nothing\n', SHAPES_FRAME_MARKS_UNMOVED),
        ('and the next frame keeps that width', 'and the next frame keeps that width\n', SHAPES_FRAME_MARKS_UNMOVED),
        ('every vocabulary word names a class as a', 'every vocabulary word names a class as a condition in a list\n', SHAPES_WORD_PICKED_REFUSED),
        ('every vocabulary word names a class as a', 'every vocabulary word names a class as a condition in a list, 40 classes before it (indexed)\n', SHAPES_WORD_PICKED_REFUSED),
        ('every vocabulary word names a class as a', 'every vocabulary word names a class as a plain name\n', SHAPES_WORD_PLAIN_REFUSED),
        ('every vocabulary word names a class as a', 'every vocabulary word names a class as a plain name, 40 classes before it (indexed)\n', SHAPES_WORD_PLAIN_REFUSED),
    ],
    "test_lumilang_repeat": [
        ('instances take numbered ids', 'a `repeat` block builds `count` instances with `<id>_<n>` ids', [(BUILD, '    snprintf(id, sizeof id, "%.*s_%d", (int) (ilen > 19 ? 19u : ilen), isp, n);',
             '    snprintf(id, sizeof id, "%.*s-%d", (int) (ilen > 19 ? 19u : ilen), isp, n);')]),
        ('no fourth instance', "and no fourth instance, no shared 'slat' id", [(BUILD, '    w->rs = (repeat_scope_t) { true, -1, repeat_count(node), lumiv_get(node, LUMIK_BINDING) };',
             '    w->rs = (repeat_scope_t) { true, -1, repeat_count(node) + 1, lumiv_get(node, LUMIK_BINDING) };')]),
        ('each instance reads its own i', "each instance's own `h`-expr resolves against its OWN `i`", [(SCOPE, '        *i = c->repeat_i;\n',
             '        *i = c->repeat_i / 4;\n')]),
        ('noise builds nothing', 'a `repeat` document does not rebuild on an unrelated state change', [SAME_DOCUMENT_REBUILT]),
        ('noise moves no height', 'and the heights this noise does not touch stay put', [(TREE_SHAPES, '    return tree_frame_add(first, end, lumip_repeat_pack(c->repeat_i, c->repeat_total, c->repeat_binding.h));',
             '    return tree_frame_add(first, end, lumip_repeat_pack(c->repeat_i / 4, c->repeat_total, c->repeat_binding.h));')]),
        ('a patch moves the instance sel leaves', 'moving `sel` off instance 0 does not rebuild, and patches only it', [HEIGHT_PATCH_DROPPED]),
        ('a patch moves only the instance sel reaches', 'moving `sel` onto instance 2 moves only instance 2', [(TREE_SHAPES, '    return tree_frame_add(first, end, lumip_repeat_pack(c->repeat_i, c->repeat_total, c->repeat_binding.h));',
             '    return tree_frame_add(first, end, lumip_repeat_pack(c->repeat_i / 4, c->repeat_total, c->repeat_binding.h));')]),
        ('a swap takes the instances down', 'swapping away from a `repeat` document tears down its instances', [CHANGED_DOCUMENT_KEPT]),
        ('swapping back builds them again', 'and swapping back rebuilds a fresh set of instances', [CHANGED_DOCUMENT_KEPT]),
        ('window blinds built', 'the real window-blinds h-expr builds all 9 slats correctly', [(SCOPE, '        *i = c->repeat_i;\n',
             '        *i = c->repeat_i / 4;\n')]),
        ('window blinds patched', 'a drop/tilt-equivalent state change (edge0/pitch) patches all 9', [HEIGHT_PATCH_DROPPED]),
        ('window blinds swapped away', 'swapping away from window-blinds tears down all 9 instances', [CHANGED_DOCUMENT_KEPT]),
        ("a patch reads the instance's binding slot", "an h-expr reads its instance's binding slot on a patch too", [(TREE_SHAPES, '    return tree_frame_add(first, end, lumip_repeat_pack(c->repeat_i, c->repeat_total, c->repeat_binding.h));',
             '    return tree_frame_add(first, end, lumip_repeat_pack(c->repeat_i, c->repeat_total, c->repeat_binding.h & 0));')]),
        ('a text from its own slot', 'a string array in repeat.binding labels each instance from its own slot', [(SCOPE, '    return repeat_binding_el(c->repeat_binding, name, len, c->state, c->scopes, c->repeat_i, entry);',
             '    return repeat_binding_el(c->repeat_binding, name, len, c->state, c->scopes, c->repeat_i / 4, entry);')]),
        ('a changed label patched', 'a changed label array patches only its instance', [TEXT_PATCH_DROPPED]),
        ('a verb from its own slot', "each instance's tap emits its own slot of the verb array", [(SCOPE, '    return repeat_binding_el(c->repeat_binding, name, len, c->state, c->scopes, c->repeat_i, entry);',
             '    return repeat_binding_el(c->repeat_binding, name, len, c->state, c->scopes, c->repeat_i / 4, entry);')]),
        ('the same state builds nothing', 'the identical state again builds nothing', [SAME_DOCUMENT_REBUILT]),
        ('a changed verb array is taken', 'and a changed verb array has app_2 emit its new verb', [(SCOPE, '    return repeat_binding_el(c->repeat_binding, name, len, c->state, c->scopes, c->repeat_i, entry);',
             '    return repeat_binding_el(c->repeat_binding, name, len, c->state, c->scopes, c->repeat_i / 4, entry);')]),
        ('two children give pairs in order', 'a repeat of two children puts count pairs, in order, in its parent', [(BUILD, '    snprintf(id, sizeof id, "%.*s_%d", (int) (ilen > 19 ? 19u : ilen), isp, n);',
             '    snprintf(id, sizeof id, "%.*s-%d", (int) (ilen > 19 ? 19u : ilen), isp, n);')]),
        ('at polar and cartesian', '`at` {radius 40, angle 90} and [50, 90] sit 40% of the content below its centre', [(BUILD, '    *dx = lumim_scale_rounded(x, w, 100 * AT_UNIT);',
             '    *dx = lumim_scale_rounded(x, w, 100 * AT_UNIT) + 1;')]),
        ('at in a row reported', 'and inside a row it is not placed, and is reported', [(BUILD, '    LUMILOG(W, 37, "\'at\' places a widget in a box, not a row, col or grid; not placed");\n    c->rep->ignored_props++;',
             '    LUMILOG(W, 37, "\'at\' places a widget in a box, not a row, col or grid; not placed");\n    (void) c;')]),
        ('a resized box places its at child again', 'a resized box moves its `at` child', [(TREE_LAYOUT, '    at_offset(tree_lay(q)->at, f->cw, f->ch, &dx, &dy);',
             '    at_offset(tree_lay(q)->at, f->cw, f->ch > 100 ? 100 : f->ch, &dx, &dy);')]),
        ('an unchanged size redraws nothing', 'and a patch that leaves its size unchanged redraws nothing', [(TREE_DOCUMENT, '    if (moved) tree_invalidate(r, 0);\n}',
             '    if (1) tree_invalidate(r, 0);\n}')]),
        ('a written at: half', 'FAIL  half\n', [(BUILD, '    *dy = lumim_scale_rounded(y, h, 100 * AT_UNIT);',
             '    *dy = y * h / (100 * AT_UNIT);')]),
        ('a written at: held', 'FAIL  held\n', [(BUILD, '    *dy = lumim_scale_rounded(y, h, 100 * AT_UNIT);',
             '    *dy = y * h / (100 * AT_UNIT);')]),
        ('a written at: whole', 'FAIL  whole\n', [(BUILD, '    *dy = lumim_scale_rounded(y, h, 100 * AT_UNIT);',
             '    *dy = y * h / (100 * AT_UNIT);')]),
        ('a written at: exponent', 'FAIL  exponent\n', [(BUILD, '    *dx = lumim_scale_rounded(x, w, 100 * AT_UNIT);',
             '    *dx = lumim_scale_rounded(x, w, 100 * AT_UNIT) + 1;')]),
        ('at: plain_0', 'FAIL  plain_0\n', [(BUILD, '    *dx = lumim_scale_rounded(x, w, 100 * AT_UNIT);',
             '    *dx = lumim_scale_rounded(x, w, 100 * AT_UNIT) + 1;')]),
        ('at: plain_1', 'FAIL  plain_1\n', [(BUILD, '    *dx = lumim_scale_rounded(x, w, 100 * AT_UNIT);',
             '    *dx = lumim_scale_rounded(x, w, 100 * AT_UNIT) + 1;')]),
        ('at: plain_2', 'FAIL  plain_2\n', [(BUILD, '    *dx = lumim_scale_rounded(x, w, 100 * AT_UNIT);',
             '    *dx = lumim_scale_rounded(x, w, 100 * AT_UNIT) + 1;')]),
        ('a unit in at: step_0', 'FAIL  step_0\n', [(BUILD, '            v = 0.0;\n            at_unit_refused();',
             '            v = 50.0;\n            at_unit_refused();')]),
        ('a unit in at: step_1', 'FAIL  step_1\n', [(BUILD, '            v = 0.0;\n            at_unit_refused();',
             '            v = 50.0;\n            at_unit_refused();')]),
        ('a unit in at: step_2', 'FAIL  step_2\n', [(BUILD, '            v = 0.0;\n            at_unit_refused();',
             '            v = 50.0;\n            at_unit_refused();')]),
        ('a unit in at: fifty', 'FAIL  fifty\n', [(BUILD, '            v = 0.0;\n            at_unit_refused();',
             '            v = 50.0;\n            at_unit_refused();')]),
        ('a unit in at: mm', 'FAIL  mm\n', [(BUILD, '            v = 0.0;\n            at_unit_refused();',
             '            v = 50.0;\n            at_unit_refused();')]),
        ('a unit in at: wide', 'FAIL  wide\n', [(BUILD, '            v = 0.0;\n            at_unit_refused();',
             '            v = 50.0;\n            at_unit_refused();')]),
        ('a unit in at: down', 'FAIL  down\n', [(BUILD, '            v = 0.0;\n            at_unit_refused();',
             '            v = 50.0;\n            at_unit_refused();')]),
        ('a unit in at: ring', 'FAIL  ring\n', [(BUILD, '            v = 0.0;\n            at_unit_refused();',
             '            v = 50.0;\n            at_unit_refused();')]),
        ('a unit in at: state', 'FAIL  state\n', [(BUILD, '            v = 0.0;\n            at_unit_refused();',
             '            v = 50.0;\n            at_unit_refused();')]),
        ('a refused coordinate counted once', 'each refused coordinate is counted once at build', [(BUILD, '    unsigned counted = ++s_guard.units_refused;',
             '    unsigned counted = s_guard.units_refused;')]),
        ('a refused coordinate stays put', 'and a refused coordinate stays put when the state it names changes', [(BUILD, '        if (s_units_read && !(s_group_width >= 0 && s_units_read == UNIT_MM)) {',
             '        if (s_units_read && reads && !(s_group_width >= 0 && s_units_read == UNIT_MM)) {')]),
        ('counted: a width', 'a width is counted 1 time(s) at build', [(DISPLAY, '    unsigned counted = ++s_guard.kinds_refused;',
             '    unsigned counted = s_guard.kinds_refused;')]),
        ('counted: a height', 'a height is counted 1 time(s) at build', [(DISPLAY, '    unsigned counted = ++s_guard.kinds_refused;',
             '    unsigned counted = s_guard.kinds_refused;')]),
        ('counted: a flag', 'a flag is counted 1 time(s) at build', [(DISPLAY, '    unsigned counted = ++s_guard.kinds_refused;',
             '    unsigned counted = s_guard.kinds_refused;')]),
        ("counted: a bar's value", "a bar's value is counted 1 time(s) at build", [(DISPLAY, '    unsigned counted = ++s_guard.kinds_refused;',
             '    unsigned counted = s_guard.kinds_refused;')]),
        ("counted: a toggle's value", "a toggle's value is counted 1 time(s) at build", [(DISPLAY, '    unsigned counted = ++s_guard.kinds_refused;',
             '    unsigned counted = s_guard.kinds_refused;')]),
        ('counted: a rotation', 'a rotation is counted 1 time(s) at build', [(DISPLAY, '    unsigned counted = ++s_guard.kinds_refused;',
             '    unsigned counted = s_guard.kinds_refused;')]),
        ('counted: an at coordinate', 'an at coordinate is counted 1 time(s) at build', [(DISPLAY, '    unsigned counted = ++s_guard.kinds_refused;',
             '    unsigned counted = s_guard.kinds_refused;')]),
        ("counted: an expression's name", "an expression's name is counted 1 time(s) at build", [(DISPLAY, '    unsigned counted = ++s_guard.kinds_refused;',
             '    unsigned counted = s_guard.kinds_refused;')]),
        ("counted: an expression's name read again", "an expression's name read again is counted 2 time(s) at build", [(DISPLAY, '    unsigned counted = ++s_guard.kinds_refused;',
             '    unsigned counted = s_guard.kinds_refused;')]),
        ("counted: an expression's name read in each copy of a repeat", "an expression's name read in each copy of a repeat is counted 3 time(s) at build", [(DISPLAY, '    unsigned counted = ++s_guard.kinds_refused;',
             '    unsigned counted = s_guard.kinds_refused;')]),
        ("counted: a key three of a line's points read", "a key three of a line's points read is counted 1 time(s) at build", [(DISPLAY, '    unsigned counted = ++s_guard.kinds_refused;',
             '    unsigned counted = s_guard.kinds_refused;')]),
        ('counted: a boolean', 'a boolean is counted 1 time(s) at build', [(DISPLAY, '    unsigned counted = ++s_guard.kinds_refused;',
             '    unsigned counted = s_guard.kinds_refused;')]),
        ('counted: a null', 'a null is counted 1 time(s) at build', [(DISPLAY, '    unsigned counted = ++s_guard.kinds_refused;',
             '    unsigned counted = s_guard.kinds_refused;')]),
        ('counted: a string a parameter hands an expression', 'a string a parameter hands an expression is counted 1 time(s) at build', [(DISPLAY, '    unsigned counted = ++s_guard.kinds_refused;',
             '    unsigned counted = s_guard.kinds_refused;')]),
        ('counted: a boolean a parameter hands an expression', 'a boolean a parameter hands an expression is counted 1 time(s) at build', [(DISPLAY, '    unsigned counted = ++s_guard.kinds_refused;',
             '    unsigned counted = s_guard.kinds_refused;')]),
        ('counted: an object a parameter hands an expression', 'an object a parameter hands an expression is counted 1 time(s) at build', [(DISPLAY, '    unsigned counted = ++s_guard.kinds_refused;',
             '    unsigned counted = s_guard.kinds_refused;')]),
        ('counted: a string passed on through a second component', 'a string passed on through a second component is counted 1 time(s) at build', [(DISPLAY, '    unsigned counted = ++s_guard.kinds_refused;',
             '    unsigned counted = s_guard.kinds_refused;')]),
        ('counted: a default string an expression reads', 'a default string an expression reads is counted 1 time(s) at build', [(DISPLAY, '    unsigned counted = ++s_guard.kinds_refused;',
             '    unsigned counted = s_guard.kinds_refused;')]),
        ('counted: a required parameter nothing passed, which reads null', 'a required parameter nothing passed, which reads null is counted 1 time(s) at build', [(DISPLAY, '    unsigned counted = ++s_guard.kinds_refused;',
             '    unsigned counted = s_guard.kinds_refused;')]),
        ("not counted: a pick's condition", "a pick's condition is counted 0 time(s) at build", [(VALUE, '    return value_is_text(v) ? c->text[VALUE_TEXT_INDEX(v)].length != 0 : !value_is_tag(v) && v << 1;',
             '    return value_is_text(v) ? (kind_refused(), c->text[VALUE_TEXT_INDEX(v)].length != 0) : !value_is_tag(v) && v << 1;')]),
        ('not counted: a key the state does not hold', 'a key the state does not hold is counted 0 time(s) at build', [(VALUE_USE, '    if (!lumiv_is_str(node)) {\n        if (lumiv_ok(node)) kind_refused();\n        return false;\n    }\n    unsigned n = 0;\n    out->chars',
             '    if (!lumiv_is_str(node)) {\n        kind_refused();\n        return false;\n    }\n    unsigned n = 0;\n    out->chars')]),
        ('not counted: numbers where numbers are read', 'numbers where numbers are read is counted 0 time(s) at build', [(VALUE_USE, '    if (r.is_text) kind_refused();\n    *out = r.number;', '    kind_refused();\n    *out = r.number;')]),
        ("not counted: an image's key the state does not hold", "an image's key the state does not hold is counted 0 time(s) at build", [(TREE_BOUND, '    if (!name && lumiv_is_obj(value)) return reads | tree_picture_inline(context, record, node, value, build);',
             '    if (!name && !lumiv_is_obj(value)) kind_refused();\n    if (!name && lumiv_is_obj(value)) return reads | tree_picture_inline(context, record, node, value, build);')]),
        ('not counted: a picture bound to an object', 'a picture bound to an object is counted 0 time(s) at build', [(TREE_BOUND, '    if (!name && lumiv_is_obj(value)) return reads | tree_picture_inline(context, record, node, value, build);',
             '    if (!name && lumiv_is_obj(value)) return kind_refused(), reads | tree_picture_inline(context, record, node, value, build);')]),
        ('not counted: a number a parameter hands an expression', 'a number a parameter hands an expression is counted 0 time(s) at build', [(SCOPE, '    if (lumiv_is_num(pv)) return *v = lumiv_number(pv), true;',
             '    if (lumiv_is_num(pv)) return kind_refused(), *v = lumiv_number(pv), true;')]),
        ('not counted: a state number a parameter hands an expression', 'a state number a parameter hands an expression is counted 0 time(s) at build', [(VALUE_USE, '        if (!r.is_text) return parameter_memo_keep(memo, !reads, r.number), *out = r, true;',
             '        if (!r.is_text) return kind_refused(), parameter_memo_keep(memo, !reads, r.number), *out = r, true;')]),
        ('a width bound to a string', 'a width bound to a string is 0 wide', [(BUILD, '        if (!value_size(c, v, i, total, &s)) s = (size_val_t) { min, 0, false };',
             '        if (!value_size(c, v, i, total, &s)) s = (size_val_t) { min + 1, 0, false };')]),
        ('a flag bound to a string', 'a flag bound to a string stays off', [(VALUE_USE, '    if (r.is_text) kind_refused();\n    *out = r.number;',
             '    if (r.is_text) kind_refused();\n    *out = r.is_text ? 1.0f : r.number;')]),
        ('a bar bound to a string', 'a bar bound to a string stands at its minimum', [(KINDS, '    int32_t raw = bound_value_reading(c, value, range, range.min);',
             '    int32_t raw = bound_value_reading(c, value, range, range.max);')]),
        ('an at coordinate bound to a string', 'an at coordinate bound to a string is 0 percent', [(VALUE_USE, '    if (r.is_text) kind_refused();\n    *out = r.number;',
             '    if (r.is_text) kind_refused();\n    *out = r.is_text ? 1.0f : r.number;')]),
        ('a width patched to a string', 'a width patched from a number to a string is counted and reads 0', [(DISPLAY, '    unsigned counted = ++s_guard.kinds_refused;',
             '    unsigned counted = s_guard.kinds_refused;')]),
        ('a toggle patched to a string', 'and a toggle patched from a number to a string', [(TREE_TOGGLE, '    lumiv_t reading = bound(c, value);\n    read_as_number(reading);',
             '    lumiv_t reading = bound(c, value);\n    (void) reading;')]),
    ],
    "test_lumilang_ease": [
        ('a steady cadence sweeps for the follow period', 'a steady cadence sweeps for the follow period', [
            (MOTION, '    uint32_t period = follow_step(last_ms, interval_ms);', '    uint32_t period = follow_step(last_ms, interval_ms) * 0;')]),
        ('a retarget 4 h 40 min later starts where the value rests', 'a retarget 4 h 40 min later starts where the value rests', [
            (MOTION, '    if (raw != s->to) ease_go(s, ease_now(s), raw, 0);',
             '    if (raw != s->to) ease_go(s, s->from, raw, 0);')]),
        ('a retarget 4 h 40 min later sweeps for the value role', 'and sweeps for the value role, not a follow period it never had', [
            (PROPERTY, '    if (since < EASE_HELD) return now;', '    if (since < EASE_HELD || since) return now;')]),
        ('the sweep holds every scale in 32 bits', 'the sweep holds a reading (its own grid) exactly in 32 bits', [
            (MATH, '    int32_t whole = from + (span >> 10) * p + (part >> 10), below = part & 1023;', '    int32_t whole = from + (span >> 10) * p, below = part & 1023;')]),
        ('the document builds', 'the document builds', [
            (KINDS, '        have->ease = ease_slot_of(value);\n    }\n    return true;',
             '        have->ease = ease_slot_of(value);\n        tree_refused("ease");\n        return false;\n    }\n    return true;')]),
        ('a document at rest sweeps nothing', 'a document at rest sweeps nothing', [
            (PROPERTY, '    s_ease = grown;\n',
             '    s_ease = grown;\n    { lv_anim_t idle; lv_anim_init(&idle); lv_anim_set_duration(&idle, 400); lv_anim_start(&idle); }\n')]),
        ('one animation per eased binding that moved', 'one animation per eased binding that moved', [
            (MOTION, '    if (m.ms) anim_run(s, s_patch_hooks.ease_frame, 0, EASE_SPAN, m, 0);',
             '    if (m.ms) anim_run(s, s_patch_hooks.ease_frame, 0, EASE_SPAN, m, 0);\n    if (m.ms) anim_run(&s->to, NULL, 0, 1, m, 0);')]),
        ('a sweep starts from where the value was', 'a sweep starts from where the value was', [
            (MOTION, '    s->from = from;',
             '    s->from = to;\n    (void) from;')]),
        ('a frame moves the reader of its own binding', 'a frame moves the reader of its own binding', [
            (KINDS, '        if (have->ease != fed) continue;',
             '        if (have->ease == fed) continue;')]),
        ('and the others stay where their own sweeps are', 'and the others stay where their own sweeps are', [
            (KINDS, '        if (have->ease != fed) continue;',
             '        if (!have->ease) continue;')]),
        ('a binding under a node that shows is a reader too', 'a binding under a node that shows is a reader too', [
            (KINDS, '        if (have->ease != fed) continue;',
             '        if (have->ease != fed) break;')]),
        ('a retarget starts from where the value is, and replaces the sweep', 'a retarget starts from where the value is, and replaces the sweep', [
            (MOTION, '    if (raw != s->to) ease_go(s, ease_now(s), raw, 0);',
             '    if (raw != s->to) ease_go(s, s->to, raw, 0);')]),
        ('and the reader goes on from there', 'and the reader goes on from there', [
            (MOTION, '    if (raw != s->to) ease_go(s, ease_now(s), raw, 0);',
             '    if (raw != s->to) ease_go(s, s->from, raw, 0);')]),
        ('the end of the sweep is the target', 'the end of the sweep is the target', [
            (LUMILANG, '    if (s->p == p) return;',
             '    if (s->p == p || p == EASE_SPAN) return;')]),
        ('the readers outside a hidden node still sweep', 'the readers outside a hidden node still sweep', [
            (KINDS, '    const ease_slot_t *slot = ease_find(binding, ease_key(scope, 0));',
             '    const ease_slot_t *slot = s_tree.unbuilt ? NULL : ease_find(binding, ease_key(scope, 0));')]),
        ('a node shown after the sweep shows the value it ended on', 'a node shown after the sweep shows the value it ended on', [
            (KINDS, '    tree_reading_set(c, have, value, false);\n',
             '    tree_reading_set(c, have, value, false);\n    if (lumiv_eased(value)) have->value = have->min;\n')]),
        ('each instance reads its own entry', 'each instance reads its own entry', [
            (MOTION, '    double raw = lumiv_dbl(el);',
             '    double raw = lumiv_dbl(el) + 1.0;')]),
        ('one animation per eased instance that moved', 'one animation per eased instance that moved', [
            (MOTION, "    if (number_scaled(target, 1, s->shift) != s->to) {   /* a target past the slot's 2^29",
             "    if (s) {   /* a target past the slot's 2^29")]),
        ('an expression reading an eased name reads the eased value, in its own instance', 'an expression reading an eased name reads the eased value, in its own instance', [
            (TREE_DOCUMENT, '(uint16_t) ease_key(LUMIS_INDEX(s_tree.n[at].scope), repeat_i_of(context)) == instance)',
             '(uint16_t) ease_key(LUMIS_INDEX(s_tree.n[at].scope), repeat_i_of(context)) != instance)')]),
        ('and every expression reading it, by the one animation', 'and every expression reading it, by the one animation', [
            (TREE_DOCUMENT, '            tree_patch_record(context, at, node, context->state, now, relayout);',
             '            if (!*relayout) tree_patch_record(context, at, node, context->state, now, relayout);')]),
        ('a position reading it too: `at` puts the centre at that percent of the box', 'a position reading it too: `at` puts the centre at that percent of the box', [
            (BUILD, '        if (!polar) units[k] = (int32_t) lround(v[k] * AT_UNIT);',
             '        if (!polar) units[k] = (int32_t) lround(v[k] * AT_UNIT) + AT_UNIT;')]),
        ('and the target at the end of it', 'and the target at the end of it', [
            (LUMILANG, '    if (s->p == p) return;',
             '    if (s->p == p || p == EASE_SPAN) return;')]),
        ('the other instance sweeps alone', 'the other instance sweeps alone', [
            (TREE_DOCUMENT, '(uint16_t) ease_key(LUMIS_INDEX(s_tree.n[at].scope), repeat_i_of(context)) == instance)',
             '(uint16_t) ease_key(LUMIS_INDEX(s_tree.n[at].scope), 0) == instance)')]),
        ('an ease of 0 ms snaps: no sweep, the target at once', 'an ease of 0 ms snaps: no sweep, the target at once', [
            (MOTION, '    s->p = m.ms ? 0 : EASE_SPAN;',
             '    s->p = 0;')]),
        ('only the coordinate that moved sweeps', 'only the coordinate that moved sweeps', [
            (MOTION, "    if (number_scaled(target, 1, s->shift) != s->to) {   /* a target past the slot's 2^29",
             "    if (s) {   /* a target past the slot's 2^29")]),
        ('an eased x coordinate places the widget through the sweep', 'an eased x coordinate places the widget through the sweep', [
            (TREE_DOCUMENT, '        bool named = (lumiv_ok(comp[0]) && comp[0].h == binding) || (lumiv_ok(comp[1]) && comp[1].h == binding);',
             '        bool named = lumiv_ok(comp[1]) && comp[1].h == binding;')]),
        ('an eased y coordinate does too, and moves only its own widget', 'an eased y coordinate does too, and moves only its own widget', [
            (TREE_DOCUMENT, '        bool named = (lumiv_ok(comp[0]) && comp[0].h == binding) || (lumiv_ok(comp[1]) && comp[1].h == binding);',
             '        bool named = lumiv_ok(comp[0]) && comp[0].h == binding;')]),
        ('a share of its row', 'a share of its row', [
            (MOTION, '    double raw = lumiv_dbl(el);',
             '    double raw = lumiv_dbl(el) + 1.0;')]),
        ('an eased share is placed with its box through the sweep', 'an eased share is placed with its box through the sweep', [
            (TREE_DOCUMENT, '        if (relayout) tree_relayout();\n        tree_leave(was);',
             '        if (relayout && !relayout) tree_relayout();\n        tree_leave(was);')]),
    ],
    "test_lumilang_input": [
        ("the server's value", "FAIL  the server's value\n", [
            (INPUT, '    if (lumiv_ok(value)) input_value(field, bound(c, value));\n}\n#endif',
             '    if (lumiv_ok(value)) (void) bound(c, value);\n}\n#endif')]),
        ('the keyboard is up', 'the keyboard is up', [
            (TREE_FIELD, '        keyboard_show_field(field, tree_field_id(c, at, true, id, sizeof id));',
             '        if (field->kind == LUMIVV_NUMBER) keyboard_show_field(field, tree_field_id(c, at, true, id, sizeof id));')]),
        ('q typed', 'q typed', [
            (INPUT, '    if (key->action == KEY_TYPE || key->action == KEY_SPACE) keyboard_type(',
             '    if (key->action == KEY_SPACE) keyboard_type(')]),
        ('a server change waits while someone types', 'a server change waits while someone types', [
            (INPUT, '    if (field->typed) return false;\n    char text[LUMILANG_INPUT_BYTES];',
             '    char text[LUMILANG_INPUT_BYTES];')]),
        ('max-length refuses the fifth character', 'max-length refuses the fifth character', [
            (KEYS, 'keyboard_char_count(text) >= max_chars ||',
             'keyboard_char_count(text) > max_chars ||')]),
        ('one report with the text', 'one report with the text', [
            (INPUT, '    s_keyboard_hooks.submitted(field);',
             '    if (field->kind != LUMIVV_TEXT) s_keyboard_hooks.submitted(field);')]),
        ('the keyboard closes', 'the keyboard closes', [
            (INPUT, '    keyboard_close();                /* and wipes a draft the rebuild left */',
             '    if (!field || input_secret(field)) keyboard_close();')]),
        ("after enter the server's value shows again, a control character removed", "after enter the server's value shows again, a control character removed", [
            (INPUT, '    unsigned removed = keyboard_clean(text);',
             '    unsigned removed = 0;')]),
        ('the pin shows bullets', 'the pin shows bullets', [
            (INPUT, '    if (!input_secret(field)) return field->text;',
             '    if (field->kind != LUMIVV_PASSWORD) return field->text;')]),
        ('two digits are short of min-length 3: no report', 'two digits are short of min-length 3: no report', [
            (INPUT, '    return keyboard_char_count(field->text) >= field->min_chars && keyboard_pattern_matches(field->text, field->pattern);',
             '    return keyboard_char_count(field->text) >= field->min_chars - 1u && keyboard_pattern_matches(field->text, field->pattern);')]),
        ("'040' reported as text, a secret, the field wiped", "'040' reported as text, a secret, the field wiped", [
            (INPUT, '    if (field && input_secret(field)) memset(field->text, 0, sizeof field->text);',
             '    if (field && field->kind == LUMIVV_PASSWORD) memset(field->text, 0, sizeof field->text);')]),
        ('the placeholder while empty', 'the placeholder while empty', [
            (INPUT, '    if (*placeholder) return field->placeholder;',
             '    if (*placeholder) return "";')]),
        ('three bullets', 'three bullets', [
            (INPUT, 'for (unsigned count = keyboard_char_count(field->text); count-- &&',
             'for (unsigned count = keyboard_char_count(field->text) - 1u; count-- &&')]),
        ('back closes the keyboard', 'back closes the keyboard', [
            (INPUT, '    if (KEYBOARD_DOWN) return false;\n    keyboard_close();\n    return true;',
             '    if (KEYBOARD_DOWN) return false;\n    return true;')]),
        ("a second back is the system's", "a second back is the system's", [
            (INPUT, '    if (KEYBOARD_DOWN) return false;\n    keyboard_close();\n    return true;',
             '    if (KEYBOARD_DOWN) return true;\n    keyboard_close();\n    return true;')]),
        ('z where y is in English', 'z where y is in English', [
            (INPUT, '    s_kb.language = keyboard_language_of(tag);',
             '    s_kb.language = keyboard_language_of(tag + strlen(tag));')]),
        ('four rows of four columns, space two wide', 'four rows of four columns, space two wide', [
            (INPUT, 's_live->form = px_versus_tenth_millimetres(width, 600) >= 0 ? KEYBOARD_FULL : KEYBOARD_COMPACT;',
             's_live->form = px_versus_tenth_millimetres(width, 400) >= 0 ? KEYBOARD_FULL : KEYBOARD_COMPACT;')]),
        ('two taps on abc are b, another key starts a new letter', 'two taps on abc are b, another key starts a new letter', [
            (INPUT, 'bool again = s_live->cycle_key == index &&',
             'bool again = s_live->cycle_key != index &&')]),
        ('72 mm wide: the full rows', '72 mm wide: the full rows', [
            (INPUT, 's_live->form = px_versus_tenth_millimetres(width, 600) >= 0 ? KEYBOARD_FULL : KEYBOARD_COMPACT;',
             's_live->form = px_versus_tenth_millimetres(width, 800) >= 0 ? KEYBOARD_FULL : KEYBOARD_COMPACT;')]),
        ('the typing carried over, the keyboard still up', 'the typing carried over, the keyboard still up', [
            (INPUT, '    memcpy(field->text, before->text, sizeof field->text);\n    field->typed = before->typed;',
             '    field->typed = before->typed;')]),
        ('the keys type into the rebuilt field', 'the keys type into the rebuilt field', [
            (INPUT, '    draft_drop();\n    s_kb.typing = field;\n    return true;',
             '    draft_drop();\n    return true;')]),
        ('no field to type into: the keyboard closed', 'no field to type into: the keyboard closed', [
            (INPUT, '    if (!s_kb.typing) keyboard_close();',
             '    if (!s_kb.typing && KEYBOARD_DOWN) keyboard_close();')]),
        ('the field is gone and so is the keyboard', 'the field is gone and so is the keyboard', [
            (INPUT, '    keyboard_close();                /* and wipes a draft the rebuild left */',
             '    if (field) keyboard_close();'),
            (INPUT, '    if (!s_kb.typing) keyboard_close();',
             '    if (!s_kb.typing && KEYBOARD_DOWN) keyboard_close();')]),
        ("the server's number with one place", "the server's number with one place", [
            (INPUT, '    if (number) snprintf(text, cap, "%.*f", field->decimals, value);',
             '    if (number) snprintf(text, cap, "%.*f", field->decimals + 1, value);')]),
        ('the pad has its sign and point keys', 'the pad has its sign and point keys', [
            (INPUT, '    return (field->min < 0 ? KEYBOARD_NUMBER_SIGN : 0u) | (field->decimals ? KEYBOARD_NUMBER_POINT : 0u);',
             '    return (field->min < -10 ? KEYBOARD_NUMBER_SIGN : 0u) | (field->decimals ? KEYBOARD_NUMBER_POINT : 0u);')]),
        ('four columns across 480 px: a digit over 100 px, the 0 three of them', 'four columns across 480 px: a digit over 100 px, the 0 three of them', [
            (KEYS, '{ .text = "0", .action = KEY_TYPE, .span = 3 }',
             '{ .text = "0", .action = KEY_TYPE, .span = 2 }')]),
        ('one place, one point', 'one place, one point', [
            (KEYS, "    if (character == '.') return decimals > 0 && !point;",
             "    if (character == '.') return decimals > 0;")]),
        ('-21.7 is below min -5: no report, the keyboard stays', '-21.7 is below min -5: no report, the keyboard stays', [
            (INPUT, '&& value >= field->min && value <= field->max;',
             '&& value <= field->max;')]),
        ('21.7 reported once as a number, no text', '21.7 reported once as a number, no text', [
            (INPUT, '    if (!strncmp(field->verb, "nav.", 4) || field->kind == LUMIVV_NUMBER) {',
             '    if (!strncmp(field->verb, "nav.", 4)) {')]),
        ('0 to 100 with no places: no sign, no point', '0 to 100 with no places: no sign, no point', [
            (INPUT, '    return (field->min < 0 ? KEYBOARD_NUMBER_SIGN : 0u) | (field->decimals ? KEYBOARD_NUMBER_POINT : 0u);',
             '    return (field->min < 0 ? KEYBOARD_NUMBER_SIGN : 0u) | KEYBOARD_NUMBER_POINT;')]),
        ('-12.5', 'FAIL  -12.5\n', [
            (KEYS, "    bool negative = *text == '-', point = false;",
             "    bool negative = *text == '+', point = false;")]),
        ('.5', 'FAIL  .5\n', [
            (KEYS, "        if (*text == '.' && !point) {",
             "        if (*text == '.' && !point && digits) {")]),
        ('a lone sign, a lone point, two points', 'a lone sign, a lone point, two points', [
            (KEYS, '    if (!digits) return false;\n    *out =',
             '    if (!digits && !negative) return false;\n    *out =')]),
        ("the label of the server's value", "the label of the server's value", [
            (INPUT, '    return option->label[0] ? option->label : option->value;',
             '    return option->value;')]),
        ('one key per option', 'one key per option', [
            (INPUT, '    if (input_choice(field)) return field->choices->count | (field->kind == LUMIVV_MULTISELECT ? KEYBOARD_CHOICES_ENTER : 0u);',
             '    if (input_choice(field)) return (field->choices->count + 1u) | (field->kind == LUMIVV_MULTISELECT ? KEYBOARD_CHOICES_ENTER : 0u);')]),
        ('the value reported once as text, the list closed', 'the value reported once as text, the list closed', [
            (INPUT, '        input_pick(field, key->page);\n        keyboard_submit(field);',
             '        input_pick(field, key->page);\n        keyboard_invalidate_preview();')]),
        ("the server's next value shows", "the server's next value shows", [
            (INPUT, '    if (field) field->typed = false;\n    keyboard_close();',
             '    if (field && !input_choice(field)) field->typed = false;\n    keyboard_close();')]),
        ('a value no option has shows nothing chosen', 'a value no option has shows nothing chosen', [
            (INPUT, '        LUMILOG(W, 158, "input: a choice field\'s value is not one of its options; none shows chosen");',
             '        { snprintf(field->text, sizeof field->text, "%s", field->choices->option[0].value); LUMILOG(W, 158, "input: a choice field\'s value is not one of its options; none shows chosen"); }')]),
        ('cool reported, no keyboard', 'cool reported, no keyboard', [
            (TREE_FIELD, '0,\n                       field->choices->count - 1);',
             '0,\n                       field->choices->count - 2);')]),
        ('the ticked label', 'the ticked label', [
            (INPUT, '"%s%s", at ? ", " : "", input_option_label(field, index));',
             '"%s%s", at ? ", " : "", field->choices->option[index].value);')]),
        ('three options and OK', 'three options and OK', [
            (INPUT, '    if (input_choice(field)) return field->choices->count | (field->kind == LUMIVV_MULTISELECT ? KEYBOARD_CHOICES_ENTER : 0u);',
             '    if (input_choice(field)) return field->choices->count | (field->kind == LUMIVV_MULTISELECT ? 0u : 0u);')]),
        ("ticked in the options' order, nothing sent yet", "ticked in the options' order, nothing sent yet", [
            (INPUT, '        if (input_ticked(field, option) == (option != index)) {',
             '        if (input_ticked(field, option) == (option != index) && option != index) {')]),
        ('the ticked values reported once, joined', 'the ticked values reported once, joined', [
            (INPUT, '    if (field->kind == LUMIVV_MULTISELECT) return true;',
             '    if (field->kind == LUMIVV_MULTISELECT) return false;')]),
        ('q is no e-mail address: nothing sent, the keyboard stays', 'q is no e-mail address: nothing sent, the keyboard stays', [
            (INPUT, '    return keyboard_char_count(field->text) >= field->min_chars && keyboard_pattern_matches(field->text, field->pattern);',
             '    return keyboard_char_count(field->text) >= field->min_chars;')]),
        ('name@host.tld', 'name@host.tld', [
            (KEYS, '    return labels >= 2;',
             '    return labels >= 1;')]),
        ('digits, hostname, hexadecimal', 'digits, hostname, hexadecimal', [
            (KEYS, "(character >= 'a' && character <= 'f') || (character >= 'A' && character <= 'F');",
             "(character >= 'a' && character <= 'g') || (character >= 'A' && character <= 'F');")]),
        ("a key board's back reports the layer's dismiss", "a key board's back reports the layer's dismiss", [
            (FOCUS, '    return tree_layers_back();   /* @req UI-111 */',
             '    return false;   /* @req UI-111 */')]),
        ("a touch panel's back does the same", "a touch panel's back does the same", [
            (FOCUS, '    bool took = lumilang_keyboard_back() || tree_layers_back();',
             '    bool took = lumilang_keyboard_back();')]),
        ("a layer dismissed by its own button is not back's: the app's back", "a layer dismissed by its own button is not back's", [
            (TREE_VALUES, '    *asked = lumiv_is_str(dismiss) && lumiv_vocab(dismiss) == LUMIVV_TAP_OUTSIDE;',
             '    *asked = lumiv_is_str(dismiss);')]),
        ("a touch panel's back closes the keyboard first", "a touch panel's back closes the keyboard first", [
            (FOCUS, '    bool took = lumilang_keyboard_back() || tree_layers_back();',
             '    bool took = tree_layers_back();')]),
        ("and with nothing up, back is the app's", "and with nothing up, back is the app's", [
            (FOCUS, '    bool took = lumilang_keyboard_back() || tree_layers_back();',
             '    bool took = lumilang_keyboard_back() || tree_layers_back() || true;')]),
        ('five steps in 1.3 s, none for the release', 'five steps in 1.3 s, none for the release', [
            (ACTION, '#define LUMILANG_REPEAT_MS  200u',
             '#define LUMILANG_REPEAT_MS  100u')]),
        ('a short press is one tap', 'a short press is one tap', [
            (TREE_INPUT, '    s_repeat.steps = 0;\n    s_tree_scroll.sum',
             '    s_repeat.steps = 1;\n    s_tree_scroll.sum')]),
        ('the run stops at 50 steps', 'the run stops at 50 steps', [
            (ACTION, '#define LUMILANG_REPEAT_MAX 50u',
             '#define LUMILANG_REPEAT_MAX 51u')]),
    ],
}


def run(driver):
    """The driver's exit code and output; a run past 15 minutes is a failure."""
    try:
        done = subprocess.run([sys.executable, str(ROOT / "panel" / "test" / f"{driver}.py")], cwd=ROOT,
                              capture_output=True, text=True, timeout=900)
        return done.returncode, done.stdout + done.stderr
    except subprocess.TimeoutExpired:
        return -1, "timed out"


def mutate(edits, kept):
    """Each edit applied to the bytes on disk, the bytes first read of each file kept in `kept` for the restore."""
    for path, old, new in edits:
        text = path.read_text()
        kept.setdefault(path, text)
        if text.count(old) != 1:
            raise ValueError(f"{path.name}: {old[:60]!r} found {text.count(old)} times")
        path.write_text(text.replace(old, new))


def failing(out, text):
    """Whether a FAIL line of `out` carries `text`; a `text` ending in a newline must end the line."""
    return any("FAIL" in line and text in line + "\n" for line in out.splitlines())


def check_driver(driver, only=""):
    """Every claim of `driver`, one line each; the count that did not go red. A mutation several claims share runs once."""
    _, before = run(driver)
    missed = 0
    ran = {}
    for claim, text, edits in (entry for entry in MUTATIONS[driver] if only in entry[0]):
        kept = {}
        if failing(before, text):
            verdict = "NOT GREEN FIRST"
        else:
            key = repr(edits)
            if key not in ran:
                try:
                    mutate(edits, kept)
                    ran[key] = run(driver)
                except ValueError as stale:
                    ran[key] = None, str(stale)
                finally:
                    for path, original in kept.items():
                        path.write_text(original)
            code, out = ran[key]
            broken = code is None or " error: " in out or "lumilang_cc_deprecated.tsv" in out
            verdict = "RED" if failing(out, text) else "BROKEN MUTATION" if broken else "NOT RED"
        missed += verdict != "RED"
        print(f"{verdict:<16} {driver}: {claim}", flush=True)
    return missed


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("drivers", nargs="*", help="the drivers to mutate (default: all)")
    parser.add_argument("--list", action="store_true", help="print each driver's claims and stop")
    parser.add_argument("--claim", default="", help="only the claims whose name holds this text")
    args = parser.parse_args()
    drivers = args.drivers or list(MUTATIONS)
    if args.list:
        for driver in drivers:
            for claim, text, _ in MUTATIONS[driver]:
                print(f"{driver}: {claim} (FAIL line: {text})")
        return 0
    return int(sum(check_driver(driver, args.claim) for driver in drivers) > 0)


if __name__ == "__main__":
    sys.exit(main())
