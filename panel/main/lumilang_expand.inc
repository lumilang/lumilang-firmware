/* lumilang.c part: components (SPEC 6, Components). A document's `components`
 * are written out once per instance, through the parser and its limits,
 * before anything else reads the tree; the renderer never sees one. What the
 * instances then hold alike is held once (luminode_share()). A component's own
 * `classes` are written into the document's as `<component>.<name>`, and a
 * `class` in its body names them first. @req UI-58 @req UI-69 */
#ifndef LUMILANG_AMALGAMATION
#error "lumilang_expand.inc is part of lumilang.c, not a translation unit of its own"
#endif

typedef struct {
    luminode_stream_t *s;
    lumiv_t comps;
    bool ok;
    luminode_err_t err;       /* a refusal of the expander's own: too deep, too long a prefix */
    unsigned n, depth;
    char buf[64];
    char pre[XP_PREFIX];   /* the active scope's prefix is pre[0..plen) */
} xp_t;

/* One instance, or one copy of an unrolled repeat, being written. */
typedef struct xp_scope {
    const struct xp_scope *caller;   /* where a param's value is read */
    lumiv_t inst, params, bind, group;  /* instance node, its definition's params, a repeat's and a shapes group's binding */
    lumiv_t cls;                        /* the definition's own `classes`; none when it declares no style */
    const char *cname;               /* the component's name, which its class names take as a prefix */
    uint8_t cnlen;
    uint8_t plen, depth;
    int8_t sub, total;               /* an unrolled repeat's copy and count; sub -1 outside one */
    bool counted;                    /* `i`/`total` are the copy's numbers, not a nested repeat's */
} xp_scope_t;

static void xp_feed(xp_t *x, const char *p, size_t n)
{
    if (x->ok && n && !luminode_stream_feed(x->s, p, n)) x->ok = false;
}

static void xp_put(xp_t *x, const char *p, size_t n)
{
    if (n > sizeof x->buf - x->n) {
        xp_feed(x, x->buf, x->n);
        x->n = 0;
        if (n > sizeof x->buf) { xp_feed(x, p, n); return; }
    }
    memcpy(x->buf + x->n, p, n);
    x->n += (unsigned) n;
}

static void xp_c(xp_t *x, char c) { xp_put(x, &c, 1); }
static void xp_str0(xp_t *x, const char *s) { xp_put(x, s, strlen(s)); }

static void xp_int(xp_t *x, long v)
{
    char num[16];
    snprintf(num, sizeof num, "%ld", v);
    xp_str0(x, num);
}

static void xp_refuse(xp_t *x, luminode_err_t err)
{
    x->ok = false;
    x->err = err;
}

/* An object or array opened, no deeper than the parser would take it. */
static bool xp_open(xp_t *x, char c)
{
    if (++x->depth > LUMINODE_MAX_DEPTH) xp_refuse(x, LUMINODE_E_TOO_DEEP);
    xp_c(x, c);
    return x->ok;
}

static void xp_close(xp_t *x, char c)
{
    x->depth--;
    xp_c(x, c);
}

/* A comma before every member or element but the first. */
static void xp_sep(xp_t *x, bool *first)
{
    if (!*first) xp_c(x, ',');
    *first = false;
}

static bool xp_is(const char *s, unsigned n, const char *word)
{
    return strlen(word) == n && !memcmp(s, word, n);
}

/* A scalar's text: `held` when the node keeps a short string in itself. */
static const char *xp_text(lumiv_t v, char *held, size_t cap, unsigned *len)
{
    const char *s = lumiv_span(v, len);
    if (lumiv_type(v) == LUMIN_STRING && luminode_is_value(v.d, v.h)) {
        int n = luminode_str_copy(v.d, v.h, held, cap);
        s = held;
        *len = n < 0 ? 0u : (unsigned) n;
    }
    return s;
}

static void xp_scalar(xp_t *x, lumiv_t v)
{
    char held[24];
    unsigned len = 0;
    int type = lumiv_type(v);
    const char *s = xp_text(v, held, sizeof held, &len);
    if (type == LUMIN_STRING) xp_c(x, '"');
    if (type == LUMIN_STRING || type == LUMIN_NUMBER) xp_put(x, s, len);
    else if (type == LUMIN_INT) xp_int(x, (long) luminode_int(v.d, v.h));
    else xp_str0(x, type == LUMIN_TRUE ? "true" : type == LUMIN_FALSE ? "false" : "null");
    if (type == LUMIN_STRING) xp_c(x, '"');
}

/* A state key or a verb in scope: `/k` is global, `.k` an each item's, a
 * repeat's or a group's binding name its own; anything else takes the prefix. */
static void xp_name(xp_t *x, const xp_scope_t *sc, const char *p, unsigned n, bool verb)
{
    if (n && p[0] == '/') { xp_put(x, p + 1, n - 1); return; }
    bool local = !verb && ((n && p[0] == '.') || lumiv_ok(lumiv_get_name(sc->bind, p, n))
                           || lumiv_ok(lumiv_get_name(sc->group, p, n)));
    if (!local) xp_put(x, x->pre, sc->plen);
    xp_put(x, p, n);
}

static void xp_value(xp_t *x, const xp_scope_t *sc, lumiv_t v, int key, int pk);
static void xp_expr(xp_t *x, const xp_scope_t *sc, const char *p, unsigned n);

/* The instance's own prefix segment, written again: a param's value is
 * written in the caller's scope, whose instances overwrite what lies past it.
 * Returns the prefix's length. */
static unsigned xp_restore(xp_t *x, const xp_scope_t *sc)
{
    if (!lumiv_ok(sc->inst)) return sc->plen;
    unsigned n, at = sc->caller->plen;
    const char *id = lumis_text(lumiv_get(sc->inst, LUMIK_ID), &n);
    memcpy(x->pre + at, id, n);
    at += n;
    if (sc->caller->sub >= 0) at += (unsigned) snprintf(x->pre + at, XP_PREFIX - at, "_%d", sc->caller->sub);
    x->pre[at] = '.';
    return at + 1;
}

/* Where param `p` lives, and the scope it is read in. */
static lumiv_t xp_param_at(const xp_scope_t *sc, const char *p, unsigned n, xp_scope_t *in)
{
    lumiv_t v = lumiv_get_name(sc->inst, p, n);
    if (lumiv_ok(v)) { *in = *sc->caller; return v; }
    v = lumiv_get_name(sc->params, p, n);
    *in = *sc;
    in->inst = lumiv_none();   /* a default reads no other param */
    return lumiv_type(v) == LUMIN_NULL ? lumiv_none() : v;
}

/* A param's value, written where the reference sits: under its key, read in
 * the scope the value came from. */
static void xp_param(xp_t *x, const xp_scope_t *sc, lumiv_t ref, int key, int pk)
{
    unsigned n;
    const char *p = lumis_text(lumiv_first(ref), &n);
    xp_scope_t in;
    lumiv_t v = p ? xp_param_at(sc, p, n, &in) : lumiv_none();
    if (lumiv_ok(v)) xp_value(x, &in, v, key, pk);
    else xp_str0(x, "null");
    xp_restore(x, sc);
}

/* A param read by name inside an `expr`: a number, a key or a parenthesised expression. */
static void xp_param_expr(xp_t *x, const xp_scope_t *sc, lumiv_t v)
{
    unsigned n;
    const char *s;
    xp_scope_t in;
    if (lumiv_is_num(v)) {
        xp_c(x, '(');
        xp_scalar(x, v);
        xp_c(x, ')');
    } else if (lumiv_ok(sc->inst) && lumis_is_param_ref(v) && (s = lumis_text(lumiv_first(v), &n))
               && lumiv_ok(v = xp_param_at(sc, s, n, &in))) {
        xp_param_expr(x, &in, v);
    } else if ((s = lumis_text(lumiv_get(v, LUMIK__), &n))) {
        xp_name(x, sc, s, n, false);
    } else if ((s = lumis_text(lumiv_get(v, LUMIK_EXPR), &n))) {
        xp_c(x, '(');
        xp_expr(x, sc, s, n);
        xp_c(x, ')');
    } else {
        xp_c(x, '0');
    }
}

static void xp_expr_name(xp_t *x, const xp_scope_t *sc, const char *p, unsigned n)
{
    bool builtin = xp_is(p, n, "i") || xp_is(p, n, "total");
    xp_scope_t in;
    lumiv_t v;
    if (builtin && sc->counted) xp_int(x, p[0] == 'i' ? sc->sub : sc->total);
    else if (builtin || xp_is(p, n, "tick")) xp_put(x, p, n);
    else if (!lumiv_ok(sc->inst) || !lumiv_ok(lumiv_get_name(sc->params, p, n))) xp_name(x, sc, p, n, false);
    else if (lumiv_ok(v = xp_param_at(sc, p, n, &in))) xp_param_expr(x, &in, v);
    else xp_c(x, '0');
}

/* A word of an `expr` at `i`, written; returns its end. A name before `(`
 * is a function, `/name` where an operand starts a global key. */
static unsigned xp_expr_word(xp_t *x, const xp_scope_t *sc, const char *p, unsigned i, unsigned n, bool *operand)
{
    bool global = p[i] == '/';
    unsigned j = (unsigned) (lumiexpr_name_end(p + i + global, p + n) - p), k = j;
    while (k < n && p[k] == ' ') k++;
    bool call = !global && k < n && p[k] == '(';
    if (global || call) xp_put(x, p + i + global, j - i - global);
    else xp_expr_name(x, sc, p + i, j - i);
    *operand = !call;
    return j;
}

static bool xp_number_at(const char *p, unsigned i, unsigned n)
{
    return lumiexpr_is_digit(p[i]) || (p[i] == '.' && i + 1 < n && lumiexpr_is_digit(p[i + 1]));
}

/* An `expr` with every state name scoped, params read and an unrolled copy's
 * `i`/`total` as numbers. */
static void xp_expr(xp_t *x, const xp_scope_t *sc, const char *p, unsigned n)
{
    bool operand = false;
    for (unsigned i = 0, j; i < n; i = j) {
        char c = p[i];
        if (xp_number_at(p, i, n)) {
            for (j = i + 1; j < n && (lumiexpr_is_alnum(p[j]) || p[j] == '.' || p[j] == '%'); j++) {}
            xp_put(x, p + i, j - i);   /* a number with its unit */
            operand = true;
        } else if (lumiexpr_is_alpha(c) || (c == '/' && !operand && i + 1 < n && lumiexpr_is_alpha(p[i + 1]))) {
            j = xp_expr_word(x, sc, p, i, n, &operand);
        } else {
            j = i + 1;
            xp_c(x, c);
            if (!strchr(" \t\n", c)) operand = c == ')';
        }
    }
}

typedef enum { XP_PLAIN, XP_EXPR, XP_STATE, XP_VERB, XP_REF, XP_ID } xp_kind_t;

/* What a string under member `k` of an object under `pk` names. */
static xp_kind_t xp_kind(int k, int pk)
{
    if (k == LUMIK_EXPR) return XP_EXPR;
    if (k == LUMIK__ || k == LUMIK_SET) return XP_STATE;
    if (k == LUMIK_EMIT || (pk == LUMIK_ON && k != LUMIK_NAV)) return XP_VERB;
    if (k == LUMIK_ID) return XP_ID;
    return pk == LUMIK_ROUTE && (k == LUMIK_FROM || k == LUMIK_TO) ? XP_REF : XP_PLAIN;
}

/* A string value in scope, by the key it sits under. */
static void xp_string(xp_t *x, const xp_scope_t *sc, lumiv_t v, int k, int pk)
{
    unsigned n;
    const char *s = lumis_text(v, &n);
    xp_kind_t kind = s ? xp_kind(k, pk) : XP_PLAIN;
    if (kind == XP_PLAIN) { xp_scalar(x, v); return; }
    xp_c(x, '"');
    if (kind == XP_EXPR) xp_expr(x, sc, s, n);
    else if (kind == XP_STATE || kind == XP_VERB) xp_name(x, sc, s, n, kind == XP_VERB);
    else {
        xp_put(x, x->pre, sc->plen);
        xp_put(x, s, n);
        if (kind == XP_ID && sc->sub >= 0) { xp_c(x, '_'); xp_int(x, sc->sub); }
    }
    xp_c(x, '"');
}

/* `"name":`, the name scoped when it is a state key. */
static void xp_key(xp_t *x, const xp_scope_t *sc, lumiv_t m, bool state)
{
    unsigned len = 0;
    const char *k = luminode_key_span(m.d, m.h, &len);
    xp_c(x, '"');
    if (state) xp_name(x, sc, k, k ? len : 0u, false);
    else xp_put(x, k, k ? len : 0u);
    xp_put(x, "\":", 2);
}

/* A class name: `<component>.<name>` when the scope's component declares it, else as written. */
static void xp_class_name(xp_t *x, const xp_scope_t *sc, lumiv_t v)
{
    char held[40];
    unsigned n = 0;
    const char *s = xp_text(v, held, sizeof held, &n);
    xp_c(x, '"');
    if (s && lumiv_ok(lumiv_get_name(sc->cls, s, n))) {
        xp_put(x, sc->cname, sc->cnlen);
        xp_c(x, '.');
    }
    if (s) xp_put(x, s, n);
    xp_c(x, '"');
}

/* A `class`: a name, a list, a condition's branches or a param, each read in the scope it was written in. */
static void xp_class(xp_t *x, const xp_scope_t *sc, lumiv_t v)
{
    bool first = true;
    if (!x->ok) return;
    if (lumiv_ok(sc->inst) && lumis_is_param_ref(v)) {
        unsigned n;
        const char *p = lumis_text(lumiv_first(v), &n);
        xp_scope_t in;
        lumiv_t pv = p ? xp_param_at(sc, p, n, &in) : lumiv_none();
        if (lumiv_ok(pv)) xp_class(x, &in, pv);
        else xp_str0(x, "null");
        xp_restore(x, sc);
    } else if (lumiv_is_str(v)) {
        xp_class_name(x, sc, v);
    } else if (lumiv_is_arr(v)) {
        if (xp_open(x, '[')) LUMIV_FOREACH(e, v) { xp_sep(x, &first); xp_class(x, sc, e); }
        xp_close(x, ']');
    } else if (lumiv_is_obj(v)) {
        if (xp_open(x, '{')) {
            LUMIV_FOREACH(m, v) {
                xp_sep(x, &first);
                xp_key(x, sc, m, false);
                if (lumiv_key(m) == LUMIK_THEN || lumiv_key(m) == LUMIK_ELSE) xp_class(x, sc, m);
                else xp_value(x, sc, m, lumiv_key(m), LUMIK_CLASS);
            }
        }
        xp_close(x, '}');
    } else {
        xp_scalar(x, v);
    }
}

/* A `set` action's keys are state keys; its values are values. */
static void xp_set_action(xp_t *x, const xp_scope_t *sc, lumiv_t v)
{
    bool first = true;
    if (xp_open(x, '{')) {
        LUMIV_FOREACH(m, v) {
            xp_sep(x, &first);
            xp_key(x, sc, m, true);
            if (lumiv_is_str(m)) xp_scalar(x, m);
            else xp_value(x, sc, m, LUMIK_NONE, LUMIK_SET);
        }
    }
    xp_close(x, '}');
}

/* Member `m` of an object under `pk`, `"key":value`. */
static void xp_member(xp_t *x, const xp_scope_t *sc, lumiv_t m, int pk, bool *first)
{
    xp_sep(x, first);
    xp_key(x, sc, m, false);
    if (lumiv_key(m) == LUMIK_SET && lumiv_is_obj(m) && !lumis_is_param_ref(m)) xp_set_action(x, sc, m);
    else if (lumiv_key(m) == LUMIK_CLASS) xp_class(x, sc, m);
    else xp_value(x, sc, m, lumiv_key(m), pk);
}

/* An object, its members in scope; `key` is the one it sits under. */
static void xp_object(xp_t *x, const xp_scope_t *sc, lumiv_t v, int key)
{
    bool first = true;
    xp_scope_t inner = *sc;
    if (lumiv_vocab(lumiv_get(v, LUMIK_TYPE)) == LUMIVV_REPEAT) {   /* its `i`, `total` and binding names are its own */
        inner.counted = false;
        inner.bind = lumiv_get(v, LUMIK_BINDING);
    }
    if (lumiv_vocab(lumiv_get(v, LUMIK_TYPE)) == LUMIVV_SHAPES) inner.group = lumiv_get(v, LUMIK_BINDING);
    if (xp_open(x, '{')) LUMIV_FOREACH(m, v) xp_member(x, lumiv_key(m) == LUMIK_CHILDREN ? &inner : sc, m, key, &first);
    xp_close(x, '}');
}

/* An instance: its definition's root in a scope of its own, with the
 * instance's id and placement. */
static void xp_instance(xp_t *x, const xp_scope_t *sc, lumiv_t v, lumiv_t def)
{
    unsigned idn;
    lumiv_t root = lumiv_get(def, LUMIK_ROOT);
    const char *id = lumis_text(lumiv_get(v, LUMIK_ID), &idn);
    if (!lumiv_is_obj(root) || !id || sc->depth >= XP_DEPTH) {
        xp_object(x, sc, v, LUMIK_NONE);   /* drawn as the unknown type it is, and reported */
        return;
    }
    if (sc->plen + idn + 5u >= XP_PREFIX) { xp_refuse(x, LUMINODE_E_TOO_BIG); return; }
    xp_scope_t in = { .caller = sc, .inst = v, .params = lumiv_get(def, LUMIK_PARAMS), .depth = (uint8_t) (sc->depth + 1), .sub = -1 };
    unsigned cn;
    in.cname = lumis_text(lumiv_get(v, LUMIK_TYPE), &cn);   /* set: lumis_def_of() found `def` by it */
    in.cnlen = (uint8_t) cn;
    in.cls = lumiv_get(def, LUMIK_CLASSES);
    in.plen = (uint8_t) xp_restore(x, &in);
    xp_scope_t kids = in;   /* a root that is a shapes group names its own bindings */
    if (lumiv_vocab(lumiv_get(root, LUMIK_TYPE)) == LUMIVV_SHAPES) kids.group = lumiv_get(root, LUMIK_BINDING);
    bool first = true;
    if (xp_open(x, '{')) {
        LUMIV_FOREACH(m, root) {
            if (lumiv_key(m) != LUMIK_ID && !(lumis_placement(lumiv_key(m)) && lumiv_ok(lumiv_get(v, lumiv_key(m)))))
                xp_member(x, lumiv_key(m) == LUMIK_CHILDREN ? &kids : &in, m, LUMIK_ROOT, &first);
        }
        xp_sep(x, &first);
        xp_str0(x, "\"id\":\"");
        xp_put(x, x->pre, in.plen - 1u);
        xp_c(x, '"');
        LUMIV_FOREACH(m, v) if (lumis_placement(lumiv_key(m))) xp_member(x, sc, m, LUMIK_NONE, &first);
    }
    xp_close(x, '}');
}

/* A repeat of an instance, written as its copies: copy i's ids end `_<i>`
 * and its `i`/`total` are numbers. */
static void xp_unroll(xp_t *x, const xp_scope_t *sc, lumiv_t rep, bool *first)
{
    int32_t total = lumis_copies(rep);
    for (int32_t i = 0; i < total; i++) {
        xp_scope_t copy = *sc;
        copy.sub = (int8_t) i;
        copy.total = (int8_t) total;
        copy.counted = true;
        LUMIV_FOREACH(k, lumiv_get(rep, LUMIK_CHILDREN)) {
            xp_sep(x, first);
            xp_value(x, &copy, k, LUMIK_NONE, LUMIK_CHILDREN);
        }
    }
}

static void xp_array(xp_t *x, const xp_scope_t *sc, lumiv_t v, int key, int pk)
{
    bool first = true;
    if (xp_open(x, '[')) {
        LUMIV_FOREACH(e, v) {
            /* A repeat does not nest: one inside a copy stays a repeat, and is refused. */
            if (key == LUMIK_CHILDREN && sc->sub < 0 && lumiv_vocab(lumiv_get(e, LUMIK_TYPE)) == LUMIVV_REPEAT
                && lumis_holds(x->comps, lumiv_get(e, LUMIK_CHILDREN))) {
                xp_unroll(x, sc, e, &first);
                continue;
            }
            xp_sep(x, &first);
            xp_value(x, sc, e, LUMIK_NONE, key == LUMIK_NONE ? pk : key);
        }
    }
    xp_close(x, ']');
}

/* `v`, written under member `key` of an object that sits under `pk`. */
static void xp_value(xp_t *x, const xp_scope_t *sc, lumiv_t v, int key, int pk)
{
    lumiv_t def;
    if (!x->ok) return;   /* refused: nothing more is read */
    if (lumiv_ok(sc->inst) && lumis_is_param_ref(v)) xp_param(x, sc, v, key, pk);
    else if ((pk == LUMIK_CHILDREN || key == LUMIK_ROOT) && lumiv_ok(def = lumis_def_of(x->comps, v))) xp_instance(x, sc, v, def);
    else if (lumiv_is_obj(v)) xp_object(x, sc, v, key);
    else if (lumiv_is_arr(v)) xp_array(x, sc, v, key, pk);
    else if (lumiv_is_str(v)) xp_string(x, sc, v, key, pk);
    else xp_scalar(x, v);
}

/* A member the build keys by its handle or keeps a name of - a node, a
 * binding, an ease slot, a trigger, a drag, a route - is never shared. */
static const uint8_t XP_PINNED[] = {
    LUMIK_TYPE, LUMIK__, LUMIK_EXPR, LUMIK_EASE, LUMIK_BINDING, LUMIK_MOTION, LUMIK_ID, LUMIK_NOTE, LUMIK_ON, LUMIK_EMIT,
    LUMIK_NAV, LUMIK_SET, LUMIK_TAP, LUMIK_HOLD, LUMIK_CHANGE, LUMIK_DISMISS, LUMIK_DRAG, LUMIK_DRAG_END,
    LUMIK_DRAG_CANCEL, LUMIK_EACH, LUMIK_ROUTE, LUMIK_POC_TREND, LUMIK_SRC, LUMIK_DATA, LUMIK_LAYERS, LUMIK_PARAM,
};

/* Each component's own classes as `"<component>.<name>":body`, written as the document's are. */
static void xp_component_classes(xp_t *x, const xp_scope_t *top, bool *first)
{
    LUMIV_FOREACH(c, x->comps) {
        unsigned cn = 0, kn = 0;
        const char *comp = luminode_key_span(c.d, c.h, &cn);
        lumiv_t own = lumiv_get(c, LUMIK_CLASSES);
        if (!lumiv_is_obj(own)) continue;
        LUMIV_FOREACH(m, own) {
            const char *name = luminode_key_span(m.d, m.h, &kn);
            xp_sep(x, first);
            xp_c(x, '"');
            xp_put(x, comp, comp ? cn : 0u);
            xp_c(x, '.');
            xp_put(x, name, name ? kn : 0u);
            xp_put(x, "\":", 2);
            xp_value(x, top, m, lumiv_key(m), LUMIK_CLASSES);
        }
    }
}

static bool xp_declares_classes(lumiv_t comps)
{
    LUMIV_FOREACH(c, comps) {
        lumiv_t own = lumiv_get(c, LUMIK_CLASSES);
        if (lumiv_is_obj(own) && lumiv_ok(lumiv_first(own))) return true;
    }
    return false;
}

/* The document's `classes`, then every component's own. */
static void xp_classes(xp_t *x, const xp_scope_t *top, lumiv_t classes)
{
    bool first = true;
    if (xp_open(x, '{')) {
        LUMIV_FOREACH(m, classes) xp_member(x, top, m, LUMIK_CLASSES, &first);
        xp_component_classes(x, top, &first);
    }
    xp_close(x, '}');
}

/* lumilang.h. @req UI-58 */
luminode_doc_t *lumilang_expand(const luminode_doc_t *d, int *err)
{
    lumiv_t doc = lumiv_of(d, luminode_root(d));
    lumiv_t comps = lumiv_is_obj(doc) ? lumiv_get(doc, LUMIK_COMPONENTS) : lumiv_none();
    *err = LUMINODE_OK;
    if (!lumiv_ok(comps)) return NULL;
    xp_t *x = calloc(1, sizeof *x);
    if (!x || !(x->s = luminode_stream_new())) {
        free(x);
        *err = LUMINODE_E_NOMEM;
        return NULL;
    }
    x->comps = comps;
    x->ok = true;
    xp_scope_t top = { .sub = -1 };
    bool first = true;
    if (xp_open(x, '{')) {
        LUMIV_FOREACH(m, doc) {
            if (lumiv_key(m) == LUMIK_COMPONENTS) continue;
            if (lumiv_key(m) != LUMIK_CLASSES || !lumiv_is_obj(m)) { xp_member(x, &top, m, LUMIK_NONE, &first); continue; }
            xp_sep(x, &first);
            xp_key(x, &top, m, false);
            xp_classes(x, &top, m);
        }
        if (!lumiv_ok(lumiv_get(doc, LUMIK_CLASSES)) && xp_declares_classes(comps)) {
            xp_sep(x, &first);
            xp_str0(x, "\"classes\":");
            xp_classes(x, &top, lumiv_none());
        }
    }
    xp_close(x, '}');
    xp_feed(x, x->buf, x->n);
    luminode_doc_t *out = NULL;
    luminode_err_t ferr = x->err;
    if (x->err) luminode_stream_abort(x->s);
    else out = luminode_stream_finish(x->s, &ferr);   /* a feed it refused says why here */
    if (out) {
        uint32_t pinned[8] = { 0 };
        for (size_t k = 0; k < sizeof XP_PINNED; k++) pinned[XP_PINNED[k] >> 5] |= 1u << (XP_PINNED[k] & 31u);
        luminode_share(out, pinned);
    }
    *err = (int) ferr;
    free(x);
    return out;
}
