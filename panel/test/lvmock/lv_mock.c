/*
 * The fake LVGL itself.
 * @req CAP-1
 * @req DEV-9
 *
 * Object identity, parentage, user data, flags, the handful of style values
 * lumilang.c reads back, event descriptors, and a pool account. Nothing else -
 * lv_mock.h's header says where the boundary is and why it is there.
 *
 * The object model is real enough to be worth asserting on: a delete takes
 * its subtree with it and returns its charge to the pool, a clean takes the
 * children and leaves the parent, and a screen knows whether it is loaded.
 * Those three are exactly the operations lumilang_load()'s two orderings are
 * made of, so they are the three that had to be modelled properly rather than
 * recorded and dropped.
 */
#include "lv_mock.h"
#include "lv_obj_struct.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef LVMOCK_REAL_MALLOC
/* Widgets live in LVGL's pool on a device: kept off a test's counted system heap (--wrap=malloc). */
void *__real_malloc(size_t n);
void *__real_calloc(size_t n, size_t m);
void *__real_realloc(void *p, size_t n);
void __real_free(void *p);
#define malloc __real_malloc
#define calloc __real_calloc
#define realloc __real_realloc
#define free __real_free
#endif

struct lv_indev_t { lv_indev_type_t type; lv_indev_state_t state; uint8_t scroll_limit; lv_indev_read_cb_t read_cb; };

/* ------------------------------------------------------------- the world -- */

static lv_obj_t *s_active;
static lv_obj_t *s_top;
static int32_t   s_disp_w = 480, s_disp_h = 320;
static int       s_serial;
static int       s_created;
/* The style-refresh switch and what it gated - see lvgl.h. */
static bool      s_style_refresh = true;
static int       s_style_refreshes;

static struct lv_indev_t s_indev[LVM_MAX_INDEV];
static int s_n_indev;

static size_t s_total = LVMOCK_POOL_TOTAL, s_per = 256, s_used, s_peak;
static size_t s_free_forced;
static bool   s_free_is_forced;
static int    s_mem_calls;

/* Every object with no parent - the screens and the top layer. lvmock_boot()
 * deletes these, which is what takes every subtree with them. */
#define LVM_MAX_ROOTS 64
static lv_obj_t *s_roots[LVM_MAX_ROOTS];
static int s_n_roots;

static char s_trace[LVM_MAX_TRACE][48];
static int  s_n_trace;

const lv_obj_class_t lv_obj_class = { .name = "obj" };
const lv_obj_class_t lv_label_class = { .name = "label" };
const lv_obj_class_t lv_arc_class = { .name = "arc" };
const lv_obj_class_t lv_slider_class = { .name = "slider" };
const lv_obj_class_t lv_switch_class = { .name = "switch" };
const lv_obj_class_t lv_bar_class = { .name = "bar" };
const lv_obj_class_t lv_image_class = { .name = "image" };

/* ---------------------------------------------------------------- trace --- */

static void trace(const char *fmt, ...)
{
    if (s_n_trace >= LVM_MAX_TRACE) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s_trace[s_n_trace], sizeof(s_trace[0]), fmt, ap);
    va_end(ap);
    s_n_trace++;
}

int lvmock_find(const char *line, int from)
{
    for (int i = from < 0 ? 0 : from; i < s_n_trace; i++)
        if (!strcmp(s_trace[i], line)) return i;
    return -1;
}

int lvmock_find_prefix(const char *prefix, int from)
{
    size_t n = strlen(prefix);
    for (int i = from < 0 ? 0 : from; i < s_n_trace; i++)
        if (!strncmp(s_trace[i], prefix, n)) return i;
    return -1;
}

void lvmock_trace_reset(void) { s_n_trace = 0; s_created = 0; }

void lvmock_trace_dump(void)
{
    for (int i = 0; i < s_n_trace; i++) fprintf(stderr, "  %3d  %s\n", i, s_trace[i]);
}

/* ----------------------------------------------------------------- pool --- */

static void charge(size_t bytes)
{
    s_used += bytes;
    if (s_used > s_peak) s_peak = s_used;
}

static void refund(size_t bytes)
{
    s_used = s_used > bytes ? s_used - bytes : 0;
}

void lvmock_pool(size_t total, size_t per_widget)
{
    s_total = total;
    s_per = per_widget;
    s_used = s_peak = 0;
}

size_t lvmock_obj_bytes(void) { return s_per; }
size_t lvmock_pool_used(void) { return s_used; }
size_t lvmock_pool_peak(void) { return s_peak; }
void   lvmock_reset_peak(void) { s_peak = s_used; }

void lvmock_free_report(size_t bytes) { s_free_forced = bytes; s_free_is_forced = true; }
void lvmock_free_measured(void)       { s_free_is_forced = false; }
int  lvmock_mem_calls(void)           { return s_mem_calls; }

void lv_mem_monitor(lv_mem_monitor_t *m)
{
    trace("monitor");
    s_mem_calls++;
    memset(m, 0, sizeof(*m));
    size_t used = s_used > s_total ? s_total : s_used;
    size_t total = s_total, freed = s_total - used;
    if (s_free_is_forced) {
        freed = s_free_forced;
        /* A forced figure may be larger than the pool this build was told it
         * has, and the monitor stays self-consistent rather than clamping:
         * bisecting a document's charge has to be able to walk past the total.
         * lumilang_max_nodes() has long since cached its ceiling from the real
         * total by then, which the_stated_ceiling() is the check on. */
        if (freed > total) total = freed;
        used = total - freed;
    }
    m->total_size = total;
    m->free_size = freed;
    /* One free block: the mock does not model fragmentation, and says so
     * rather than inventing a plausible number. budget_check() decides on
     * free_size and only reports free_biggest_size. */
    m->free_biggest_size = freed;
    m->used_cnt = (uint32_t) (s_per ? used / s_per : 0);
    m->max_used = (uint32_t) s_peak;
    m->used_pct = (uint8_t) (total ? (used * 100) / total : 0);
    m->frag_pct = 0;
}

/* -------------------------------------------------------------- objects --- */

static void margin_forget(const lv_obj_t *object);

static lv_obj_t *make_sized(lv_obj_t *parent, const char *cls, size_t size)
{
    lv_obj_t *o = calloc(1, size > sizeof(*o) ? size : sizeof(*o));   // namecheck: ok the mock's object, `o` as in every function around it
    if (!o) { fprintf(stderr, "lvmock: out of host memory\n"); abort(); }
    margin_forget(o);   /* a new object at a freed one's address */
    o->cls = cls;
    o->serial = ++s_serial;
    o->font = NULL;
    o->w = o->h = 0;
    s_created++;
    charge(s_per);
    if (!parent) {
        if (s_n_roots >= LVM_MAX_ROOTS) { fprintf(stderr, "lvmock: too many screens\n"); abort(); }
        s_roots[s_n_roots++] = o;
    }
    if (parent) {
        if (parent->n_kids == parent->cap_kids) {
            parent->cap_kids = parent->cap_kids ? parent->cap_kids * 2 : 8;
            parent->kids = realloc(parent->kids, parent->cap_kids * sizeof(*parent->kids));
            if (!parent->kids) { fprintf(stderr, "lvmock: out of host memory\n"); abort(); }
        }
        parent->kids[parent->n_kids++] = o;
        o->parent = parent;
    }
    trace("create %s#%d", cls, o->serial);
    /* lv_obj_class_init_obj() ends with lv_obj_enable_style_refresh(true),
     * unconditionally, and one refresh of the new object. Modelled because
     * lumilang.c's batching has to re-arm after every create, and a mock that
     * did not would make forgetting one invisible here. */
    s_style_refresh = true;
    s_style_refreshes++;
    return o;
}

static lv_obj_t *make(lv_obj_t *parent, const char *cls) { return make_sized(parent, cls, 0); }

/* lv_obj_class_create_obj(): the instance is `instance_size` bytes (a class's own fields follow its base's), its parent
 * is its base class's. The style-refresh re-arm and its one refresh belong to lv_obj_class_init_obj(), as in LVGL. */
lv_obj_t *lv_obj_class_create_obj(const lv_obj_class_t *cls, lv_obj_t *parent)
{
    lv_obj_t *object = make_sized(parent, cls->name, cls->instance_size);
    object->own_class = cls;
    s_style_refresh = false;
    s_style_refreshes--;
    return object;
}

/* Constructors run base class first; init ends with the unconditional re-arm. */
static void construct(const lv_obj_class_t *cls, lv_obj_t *object)
{
    if (cls->base_class) construct(cls->base_class, object);
    if (cls->constructor_cb) cls->constructor_cb(cls, object);
}

void lv_obj_class_init_obj(lv_obj_t *object)
{
    if (object->own_class) construct(object->own_class, object);
    s_style_refresh = true;
    s_style_refreshes++;
}

lv_obj_t *lv_obj_create(lv_obj_t *p)    { return make(p, "obj"); }
lv_obj_t *lv_label_create(lv_obj_t *p)  { return make(p, "label"); }
lv_obj_t *lv_button_create(lv_obj_t *p) { return make(p, "button"); }
lv_obj_t *lv_bar_create(lv_obj_t *p)    { return make(p, "bar"); }
lv_obj_t *lv_arc_create(lv_obj_t *p)
{
    lv_obj_t *o = make(p, "arc");
    if (o) { o->arc_from = 135; o->arc_to = 45; o->arc_min = 0; o->arc_max = 100; }
    return o;
}
lv_obj_t *lv_slider_create(lv_obj_t *p) { return make(p, "slider"); }
lv_obj_t *lv_switch_create(lv_obj_t *p) { return make(p, "switch"); }
/* @req UI-31 */
/* @req UI-60 */
lv_obj_t *lv_image_create(lv_obj_t *parent) { return make(parent, "image"); }
void lv_image_set_src(lv_obj_t *img, const void *src) { img->image_src = src; }
/* A picture lumilang_image_object.inc made keeps its source in its own record, right after the lv_obj_t (asserted there). */
typedef struct { lv_obj_t base; const void *source; } lvm_picture_view_t;
const void *lv_image_get_src(lv_obj_t *img)   // namecheck: ok LVGL's own API, as the mock declares it
{
    if (img->own_class && !strcmp(img->own_class->name, "lumilang_image")) return ((const lvm_picture_view_t *) img)->source;
    return img->image_src;
}
/* Per object and state, as LVGL's selector keeps them; beside the objects, so their size and the
 * heap checks built on it stay as they were. @req UI-60 */
#define LVM_MAX_RECOLOR 256
static struct { const lv_obj_t *o; lv_state_t state; uint32_t hex; } s_recolor[LVM_MAX_RECOLOR];

static int recolor_slot(const lv_obj_t *o, lv_state_t st, bool make)
{
    int free_at = -1;
    for (int i = 0; i < LVM_MAX_RECOLOR; i++) {
        if (s_recolor[i].o == o && s_recolor[i].state == st) return i;
        if (!s_recolor[i].o && free_at < 0) free_at = i;
    }
    if (make && free_at >= 0) {
        s_recolor[free_at].o = o;
        s_recolor[free_at].state = st;
    }
    return make ? free_at : -1;
}

void lv_obj_set_style_image_recolor(lv_obj_t *img, lv_color_t colour, lv_style_selector_t selector)
{
    int i = recolor_slot(img, (lv_state_t) (selector & 0xFFFFu), true);
    if (i >= 0) s_recolor[i].hex = colour.hex;
}

/* What LVGL draws: the matching state with the most bits, else the default. */
uint32_t lvmock_image_recolor(const lv_obj_t *img)
{
    int best = -1, bits = -1;
    for (int i = 0; i < LVM_MAX_RECOLOR; i++) {
        lv_state_t st = s_recolor[i].state;
        if (s_recolor[i].o == img && (img->state & st) == st && __builtin_popcount(st) > bits) {
            best = i;
            bits = __builtin_popcount(st);
        }
    }
    return best < 0 ? 0 : s_recolor[best].hex;
}

/* Fires every handler registered for `code` on `o` - shared by every
 * lvmock event firer (fire_delete(), lvmock_fire_draw()/
 * _fire_size_changed(), which used to repeat this loop each). `layer` is
 * NULL for every code but DRAW_MAIN. Same layout as the canonical struct
 * lv_event_t below (cannot be forward-referenced from here) - a handler
 * calling lv_event_get_layer()/get_code() must read something real. */
static bool s_event_stopped;   /* lv_event_stop_processing() during the event being fired */

void lv_event_stop_processing(lv_event_t *e)
{
    (void) e;
    s_event_stopped = true;
}

static void fire_event_param(lv_obj_t *o, lv_event_code_t code, lv_layer_t *layer, void *param)
{
    bool outer = s_event_stopped;
    s_event_stopped = false;
    for (uint32_t i = 0; i < o->n_ev && !s_event_stopped; i++) {
        if ((o->ev[i].code == code || o->ev[i].code == LV_EVENT_ALL) && o->ev[i].cb) {
            struct lv_event_t {
                lv_obj_t *target; void *user_data; lv_layer_t *layer; lv_event_code_t code; void *param;
            } e = { o, o->ev[i].user_data, layer, code, param };
            o->ev[i].cb((lv_event_t *) &e);
        }
    }
    s_event_stopped = outer;
}

void lvmock_fire_with(lv_obj_t *object, lv_event_code_t code, void *parameter) { fire_event_param(object, code, NULL, parameter); }

static void fire_event(lv_obj_t *o, lv_event_code_t code, lv_layer_t *layer)
{
    fire_event_param(o, code, layer, NULL);
}

/* LVGL sends LV_EVENT_DELETE to an object before it goes, and lumilang.c leans
 * on that in three places: on_screen_deleted(), on_layer_deleted() and
 * free_transition(). A mock that skipped it would leak the transition
 * descriptors and, worse, would never clear lumilang.c's screen tracking - so
 * the delete-first ordering would look like it worked for the wrong reason. */
static void fire_delete(lv_obj_t *o)
{
    fire_event(o, LV_EVENT_DELETE, NULL);
}

static void tear_down(const lv_obj_class_t *cls, lv_obj_t *object)
{
    if (cls->destructor_cb) cls->destructor_cb(cls, object);
    if (cls->base_class) tear_down(cls->base_class, object);
}

static void destroy(lv_obj_t *o)
{
    /* lv_obj_destructor() brackets its lv_obj_remove_style_all() with
     * enable(false)/enable(true) and leaves it ON. Same reason as make(). */
    s_style_refresh = true;
    fire_delete(o);
    if (o->own_class) tear_down(o->own_class, o);
    for (uint32_t i = 0; i < o->n_kids; i++) destroy(o->kids[i]);
    free(o->kids);
    refund(s_per);
    if (s_active == o) s_active = NULL;
    if (s_top == o) s_top = NULL;
    for (int i = 0; i < s_n_roots; i++) {
        if (s_roots[i] == o) {
            memmove(&s_roots[i], &s_roots[i + 1], (size_t) (s_n_roots - i - 1) * sizeof(*s_roots));
            s_n_roots--;
            break;
        }
    }
    for (int i = 0; i < LVM_MAX_RECOLOR; i++)
        if (s_recolor[i].o == o) s_recolor[i].o = NULL;
    free(o);
}

static void unlink_from_parent(lv_obj_t *o)
{
    lv_obj_t *p = o->parent;
    if (!p) return;
    for (uint32_t i = 0; i < p->n_kids; i++) {
        if (p->kids[i] == o) {
            memmove(&p->kids[i], &p->kids[i + 1], (p->n_kids - i - 1) * sizeof(*p->kids));
            p->n_kids--;
            break;
        }
    }
    o->parent = NULL;
}

void lv_obj_delete(lv_obj_t *o)
{
    if (!o) return;
    trace("delete #%d", o->serial);
    unlink_from_parent(o);
    destroy(o);
}

void lv_obj_clean(lv_obj_t *o)
{
    if (!o) return;
    trace("clean #%d", o->serial);
    for (uint32_t i = 0; i < o->n_kids; i++) destroy(o->kids[i]);
    o->n_kids = 0;
}

void lv_obj_remove_style_all(lv_obj_t *o) { (void) o; }
#define LVMOCK_INV_MAX 64
static lv_area_t s_inv[LVMOCK_INV_MAX];
static int s_n_inv, s_n_inv_whole;
void lv_obj_invalidate(lv_obj_t *o) { if (o) s_n_inv_whole++; }
void lv_obj_invalidate_area(const lv_obj_t *o, const lv_area_t *a)
{
    if (o && a && s_n_inv < LVMOCK_INV_MAX) s_inv[s_n_inv++] = *a;
}
void lvmock_inv_reset(void) { s_n_inv = s_n_inv_whole = 0; }
int lvmock_inv_areas(void) { return s_n_inv; }
const lv_area_t *lvmock_inv_area(int i) { return i >= 0 && i < s_n_inv ? &s_inv[i] : NULL; }
int lvmock_inv_wholes(void) { return s_n_inv_whole; }
bool lv_obj_area_is_visible(const lv_obj_t *o, lv_area_t *a) { (void) a; return o != NULL; }

/* LVGL's objects start 0x0 and announce each new size once laid out; no
 * flex/grid runs here, so the new size is simply the one that was set. */
static void announce_sizes(lv_obj_t *o)
{
    if (o->w != o->laid_w || o->h != o->laid_h) {
        o->laid_w = o->w;
        o->laid_h = o->h;
        fire_event(o, LV_EVENT_SIZE_CHANGED, NULL);
    }
    for (uint32_t i = 0; i < o->n_kids; i++) announce_sizes(o->kids[i]);
}

void lv_obj_update_layout(lv_obj_t *o)
{
    trace("layout #%d", o ? o->serial : 0);
    if (o) announce_sizes(lv_obj_get_screen(o));
}

/* ------------------------------------------------------- screens, layers -- */

void lvmock_boot(int32_t w, int32_t h)
{
    lvmock_sweeps_clear();
    lvmock_drag_scroller(NULL);
    lvmock_point_off();
    /* Deleted, not dropped - lv_mock.h says why this has to fire the events.
     * Roots go from the back, because a delete removes its own entry. */
    s_free_is_forced = false;
    while (s_n_roots > 0) lv_obj_delete(s_roots[s_n_roots - 1]);
    s_active = s_top = NULL;
    s_serial = s_created = 0;
    s_style_refresh = true;
    s_style_refreshes = 0;
    s_n_indev = 0;
    s_n_trace = 0;
    s_mem_calls = 0;
    s_disp_w = w;
    s_disp_h = h;
    lvmock_pool(s_total, s_per);
    /* LVGL creates a default screen at boot and loads it. lumilang.c has not
     * built it, so the first render of a run cannot restore it - which is
     * the whole reason it exists here. */
    s_top = make(NULL, "obj");
    s_active = make(NULL, "obj");
    s_n_trace = 0;
    s_created = 0;
    s_style_refreshes = 0;
}

lv_obj_t *lv_screen_active(void) { return s_active; }

void lv_screen_load(lv_obj_t *scr)
{
    trace("load #%d", scr ? scr->serial : 0);
    s_active = scr;
}

lv_obj_t *lv_layer_top(void) { return s_top; }
lv_obj_t *lv_layer_sys(void) { return s_top; }
static int s_refr_nows;
void lv_refr_now(lv_display_t *d) { (void) d; s_refr_nows++; }
int lvmock_refr_nows(void) { return s_refr_nows; }
uint32_t lv_color_to_u32(lv_color_t c) { return 0xFF000000u | c.hex; }
lv_style_res_t lv_obj_get_local_style_prop(lv_obj_t *o, lv_style_prop_t p, lv_style_value_t *v,
                                           lv_style_selector_t s)
{
    int i = p == LV_STYLE_IMAGE_RECOLOR ? recolor_slot(o, (lv_state_t) (s & 0xFFFFu), false) : -1;
    if (i < 0) return LV_STYLE_RES_NOT_FOUND;
    v->color = lv_color_hex(s_recolor[i].hex);
    return LV_STYLE_RES_FOUND;
}
void lv_obj_set_local_style_prop(lv_obj_t *o, lv_style_prop_t p, lv_style_value_t v, lv_style_selector_t s)
{
    if (o && p == LV_STYLE_IMAGE_RECOLOR) lv_obj_set_style_image_recolor(o, v.color, s);
}

lv_obj_t *lv_obj_get_screen(lv_obj_t *o)
{
    while (o && o->parent) o = o->parent;
    return o;
}

int32_t lv_display_get_horizontal_resolution(lv_display_t *d) { (void) d; return s_disp_w; }
int32_t lv_display_get_vertical_resolution(lv_display_t *d)   { (void) d; return s_disp_h; }
lv_draw_buf_t *lv_display_get_buf_active(lv_display_t *d)      { (void) d; return NULL; }

/* --------------------------------------------------------------- access --- */

uint32_t lv_obj_get_child_count(const lv_obj_t *o) { return o ? o->n_kids : 0; }

lv_obj_t *lv_obj_get_child(const lv_obj_t *o, int32_t i)
{
    if (!o || i < 0 || (uint32_t) i >= o->n_kids) return NULL;
    return o->kids[i];
}

bool lv_obj_check_type(const lv_obj_t *o, const lv_obj_class_t *cls)
{
    if (!o || !cls || !cls->name) return false;
    for (const lv_obj_class_t *ancestor = o->own_class; ancestor; ancestor = ancestor->base_class)
        if (ancestor == cls) return true;
    return !strcmp(o->cls, cls->name);
}

/* @req UI-31 */
lv_obj_t *lv_obj_get_parent(const lv_obj_t *o) { return o ? o->parent : NULL; }

void  lv_obj_set_user_data(lv_obj_t *o, void *d) { if (o) o->user_data = d; }
void *lv_obj_get_user_data(const lv_obj_t *o)    { return o ? o->user_data : NULL; }

void lv_obj_add_flag(lv_obj_t *o, lv_obj_flag_t f)    { if (o) o->flags |= f; }
void lv_obj_remove_flag(lv_obj_t *o, lv_obj_flag_t f) { if (o) o->flags &= ~f; }
bool lv_obj_has_flag(const lv_obj_t *o, lv_obj_flag_t f) { return o && (o->flags & f) == f; }
bool lv_obj_has_flag_any(const lv_obj_t *o, lv_obj_flag_t f) { return o && (o->flags & f); }
void lv_obj_add_state(lv_obj_t *o, lv_state_t s)      { if (o) o->state |= s; }
void lv_obj_remove_state(lv_obj_t *o, lv_state_t s)   { if (o) o->state &= ~s; }
/* LVGL announces a state that moved; a `while` look listens (lumilang_look.inc). */
void lv_obj_set_state(lv_obj_t *o, lv_state_t s, bool v)
{
    lv_state_t was = o ? o->state : 0;
    if (v) lv_obj_add_state(o, s); else lv_obj_remove_state(o, s);
    if (o && o->state != was) fire_event(o, LV_EVENT_STATE_CHANGED, NULL);
}
bool lv_obj_has_state(const lv_obj_t *o, lv_state_t s) { return o && (o->state & s) == s; }
lv_state_t lv_obj_get_state(const lv_obj_t *o) { return o ? o->state : 0; }

void lv_obj_set_size(lv_obj_t *o, int32_t w, int32_t h) { if (o) { o->w = w; o->h = h; } }
void lv_obj_set_width(lv_obj_t *o, int32_t w) { if (o) o->w = w; }
void lv_obj_set_height(lv_obj_t *o, int32_t h) { if (o) o->h = h; }
void lv_obj_set_pos(lv_obj_t *o, int32_t x, int32_t y) { if (o) { o->x = x; o->y = y; } }
void lv_obj_align(lv_obj_t *o, lv_align_t a, int32_t x, int32_t y)
{ (void) a; if (o) { o->align_x = x; o->align_y = y; o->aligned = true; } }
void lv_obj_center(lv_obj_t *o) { (void) o; }

/* No layout runs here, so a size is what was set and a content box is that
 * size inside padding and border. Anything reading these for a real number
 * is in the wrong suite. */
int32_t lv_obj_get_width(const lv_obj_t *o)  { return o ? o->w : 0; }
int32_t lv_obj_get_height(const lv_obj_t *o) { return o ? o->h : 0; }
int32_t lv_obj_get_content_width(const lv_obj_t *o)
{ return o ? o->w - o->pad_left - o->pad_right - 2 * o->border_width : 0; }
int32_t lv_obj_get_content_height(const lv_obj_t *o)
{ return o ? o->h - o->pad_top - o->pad_bottom - 2 * o->border_width : 0; }

/* No flex/grid runs here either, so x/y is whatever lv_obj_set_pos() left -
 * 0 unless a test called it, which is also the honest answer for a line's
 * host-level draw test: it asserts local offsets, and local-plus-zero is
 * local. @req UI-29 */
void lv_obj_get_coords(const lv_obj_t *o, lv_area_t *coords)
{
    if (!coords) return;
    coords->x1 = o ? o->x : 0;
    coords->y1 = o ? o->y : 0;
    coords->x2 = coords->x1 + (o ? o->w : 0) - 1;
    coords->y2 = coords->y1 + (o ? o->h : 0) - 1;
}

void lv_obj_set_flex_flow(lv_obj_t *o, lv_flex_flow_t f) { (void) o; (void) f; }
void lv_obj_set_flex_align(lv_obj_t *o, lv_flex_align_t m, lv_flex_align_t c, lv_flex_align_t t)
{ (void) o; (void) m; (void) c; (void) t; }
void lv_obj_set_flex_grow(lv_obj_t *o, uint8_t g) { (void) o; (void) g; }
void lv_obj_set_grid_cell(lv_obj_t *o, lv_grid_align_t xa, int32_t col, int32_t colspan,
                          lv_grid_align_t ya, int32_t row, int32_t rowspan)
{ (void) xa; (void) colspan; (void) ya; (void) rowspan; trace("cell #%d %d,%d", o->serial, (int) col, (int) row); }
void lv_obj_set_grid_dsc_array(lv_obj_t *o, const int32_t *c, const int32_t *r)
{
    int rows = 0;
    while (r && r[rows] != LV_GRID_TEMPLATE_LAST) rows++;
    (void) c;
    trace("grid #%d rows %d", o->serial, rows);
}
void lv_obj_set_style_grid_column_dsc_array(lv_obj_t *o, const int32_t *c, lv_style_selector_t s)
{ (void) o; (void) c; (void) s; }

void lv_obj_set_scroll_dir(lv_obj_t *o, lv_dir_t d) { if (o) o->scroll_dir = d; }
void lv_obj_set_scrollbar_mode(lv_obj_t *o, lv_scrollbar_mode_t m) { (void) o; (void) m; }
void lv_obj_set_scroll_snap_x(lv_obj_t *o, lv_scroll_snap_t s) { (void) o; (void) s; }
void lv_obj_set_scroll_snap_y(lv_obj_t *o, lv_scroll_snap_t s) { (void) o; (void) s; }
void lv_obj_scroll_to_x(lv_obj_t *o, int32_t x, bool a) { (void) a; if (o) o->scroll_x = x; }
void lv_obj_scroll_to_y(lv_obj_t *o, int32_t y, bool a) { (void) a; if (o) o->scroll_y = y; }
int32_t lv_obj_get_scroll_x(const lv_obj_t *o) { return o ? o->scroll_x : 0; }
int32_t lv_obj_get_scroll_y(const lv_obj_t *o) { return o ? o->scroll_y : 0; }
void lv_obj_get_scroll_end(lv_obj_t *object, lv_point_t *end) { end->x = lv_obj_get_scroll_x(object); end->y = lv_obj_get_scroll_y(object); }
int32_t lv_obj_get_scroll_bottom(lv_obj_t *o) { (void) o; return 0; }
int32_t lv_obj_get_scroll_right(lv_obj_t *o) { (void) o; return 0; }
/* An identity per kind, never dereferenced: lumilang.c keys a node by it (HA-2). */
/* A class made by lv_obj_class_create_obj() is its own; one of the mock's kinds answers a class record of that name, one per
 * name and always the same, so lumilang.c can key by it and a LumiLang class check (`event_cb`) finds none set. */
const lv_obj_class_t *lv_obj_get_class(const lv_obj_t *o)   // namecheck: ok LVGL's own API, as the mock declares it
{
    static const lv_obj_class_t *const known[] = { &lv_obj_class, &lv_label_class, &lv_arc_class, &lv_slider_class,
                                                   &lv_switch_class, &lv_bar_class, &lv_image_class };
    static lv_obj_class_t other[16];
    if (!o) return NULL;
    if (o->own_class) return o->own_class;
    for (size_t i = 0; i < sizeof known / sizeof known[0]; i++)   // namecheck: ok LVGL's own API, as the mock declares it
        if (!strcmp(known[i]->name, o->cls)) return known[i];
    for (size_t i = 0; i < sizeof other / sizeof other[0]; i++) {   // namecheck: ok LVGL's own API, as the mock declares it
        if (!other[i].name) other[i].name = o->cls;
        if (!strcmp(other[i].name, o->cls)) return &other[i];
    }
    fprintf(stderr, "lvmock: too many object kinds\n");
    abort();
}
lv_dir_t lv_obj_get_scroll_dir(const lv_obj_t *o) { return o ? o->scroll_dir : 0; }

/* ---------------------------------------------------------------- style --- */
/* Written and dropped, except the six values lumilang.c reads back. Which those
 * are is not arbitrary: they are the ones the label overflow arithmetic at
 * lumilang.c's `lines`/`overflow` block needs, and that arithmetic is the only
 * place in the file that computes with a style it set earlier. */

void lv_obj_enable_style_refresh(bool en) { s_style_refresh = en; }

/* Real LVGL's first line is `if(!style_refr) return;`, and everything the
 * refresh does hangs off that. Here the work is the counting. */
void lv_obj_refresh_style(lv_obj_t *o, lv_style_selector_t part, lv_style_prop_t prop)
{
    (void) o; (void) part; (void) prop;
    if (!s_style_refresh) return;
    s_style_refreshes++;
}

void lv_obj_set_style_bg_color(lv_obj_t *o, lv_color_t c, lv_style_selector_t s) { (void) o; (void) c; (void) s; }
void lv_obj_set_style_bg_grad_color(lv_obj_t *o, lv_color_t c, lv_style_selector_t s) { (void) o; (void) c; (void) s; }
void lv_obj_set_style_bg_grad_dir(lv_obj_t *o, lv_grad_dir_t d, lv_style_selector_t s) { (void) o; (void) d; (void) s; }
void lv_obj_set_style_bg_opa(lv_obj_t *o, lv_opa_t v, lv_style_selector_t s) { (void) o; (void) v; (void) s; }
void lv_obj_set_style_text_color(lv_obj_t *o, lv_color_t c, lv_style_selector_t s) { (void) o; (void) c; (void) s; }
void lv_obj_set_style_text_align(lv_obj_t *o, lv_text_align_t a, lv_style_selector_t s) { (void) o; (void) a; (void) s; }
void lv_obj_set_style_border_color(lv_obj_t *o, lv_color_t c, lv_style_selector_t s) { (void) o; (void) c; (void) s; }
void lv_obj_set_style_border_opa(lv_obj_t *o, lv_opa_t v, lv_style_selector_t s) { (void) o; (void) v; (void) s; }
void lv_obj_set_style_arc_color(lv_obj_t *o, lv_color_t c, lv_style_selector_t s) { (void) o; (void) c; (void) s; }
void lv_obj_set_style_arc_rounded(lv_obj_t *o, bool r, lv_style_selector_t s) { (void) o; (void) r; (void) s; }
void lv_obj_set_style_arc_width(lv_obj_t *o, int32_t w, lv_style_selector_t s) { (void) o; (void) w; (void) s; }
void lv_obj_set_style_line_color(lv_obj_t *o, lv_color_t c, lv_style_selector_t s) { (void) o; (void) c; (void) s; }
void lv_obj_set_style_line_width(lv_obj_t *o, int32_t w, lv_style_selector_t s) { (void) o; (void) w; (void) s; }
void lv_obj_set_style_line_rounded(lv_obj_t *o, bool r, lv_style_selector_t s) { (void) o; (void) r; (void) s; }
void lv_obj_set_style_length(lv_obj_t *o, int32_t v, lv_style_selector_t s)
{ (void) s; if (o) o->style_length = v; }
int32_t lv_obj_get_style_length(const lv_obj_t *o, lv_style_selector_t s)
{ (void) s; return o ? o->style_length : 0; }
void lv_obj_set_style_opa(lv_obj_t *o, lv_opa_t v, lv_style_selector_t s) { (void) o; (void) v; (void) s; }
lv_opa_t lv_obj_get_style_opa(const lv_obj_t *o, lv_style_selector_t s) { (void) o; (void) s; return LV_OPA_COVER; }
void lv_obj_set_style_radius(lv_obj_t *o, int32_t r, lv_style_selector_t s)
{ if (o && s == LV_PART_MAIN) o->radius = r; }
int32_t lv_obj_get_style_radius(lv_obj_t *o, lv_style_selector_t s)
{ (void) s; return o ? o->radius : 0; }
lv_color_t lv_obj_get_style_bg_color(const lv_obj_t *object, lv_style_selector_t selector) { (void) object; (void) selector; return (lv_color_t) { .hex = 0 }; }
lv_opa_t lv_obj_get_style_bg_opa(const lv_obj_t *object, lv_style_selector_t selector) { (void) object; (void) selector; return LV_OPA_TRANSP; }
int32_t lv_obj_get_style_outline_width(const lv_obj_t *object, lv_style_selector_t selector) { (void) object; (void) selector; return 0; }
lv_opa_t lv_obj_get_style_outline_opa(const lv_obj_t *object, lv_style_selector_t selector) { (void) object; (void) selector; return LV_OPA_TRANSP; }
uint8_t lv_color_brightness(lv_color_t colour) { return (uint8_t) (((colour.hex >> 16 & 255) + (colour.hex >> 8 & 255) + (colour.hex & 255)) / 3); }
void lv_obj_set_style_shadow_width(lv_obj_t *o, int32_t w, lv_style_selector_t s) { (void) o; (void) w; (void) s; }
void lv_obj_set_style_pad_column(lv_obj_t *o, int32_t v, lv_style_selector_t s) { (void) o; (void) v; (void) s; }
void lv_obj_set_style_width(lv_obj_t *o, int32_t v, lv_style_selector_t s) { (void) s; if (o) o->w = v; }
void lv_obj_set_style_height(lv_obj_t *o, int32_t v, lv_style_selector_t s) { (void) s; if (o) o->h = v; }
void lv_obj_set_style_min_width(lv_obj_t *o, int32_t v, lv_style_selector_t s) { (void) o; (void) v; (void) s; }
void lv_obj_set_style_min_height(lv_obj_t *o, int32_t v, lv_style_selector_t s) { (void) o; (void) v; (void) s; }
void lv_obj_set_style_max_width(lv_obj_t *o, int32_t v, lv_style_selector_t s) { (void) o; (void) v; (void) s; }
void lv_obj_set_style_max_height(lv_obj_t *o, int32_t v, lv_style_selector_t s) { (void) o; (void) v; (void) s; }
/* @req UI-54 - counted per selector state, so a test can tell a press motion
 * that was wired from one that was not. */
void lv_obj_set_style_transition(lv_obj_t *o, const lv_style_transition_dsc_t *d, lv_style_selector_t s)
{
    (void) d;
    if (o) o->transitions |= (s & LV_STATE_PRESSED) ? 2u : 1u;
}

unsigned lvmock_transitions(const lv_obj_t *o) { return o ? o->transitions : 0; }

void lv_obj_set_style_border_width(lv_obj_t *o, int32_t w, lv_style_selector_t s)
{ if (o && s == LV_PART_MAIN) o->border_width = w; }
void lv_obj_set_style_pad_all(lv_obj_t *o, int32_t v, lv_style_selector_t s)
{ if (o && s == LV_PART_MAIN) { o->pad_top = o->pad_bottom = o->pad_left = o->pad_right = v; } }
void lv_obj_set_style_pad_bottom(lv_obj_t *o, int32_t v, lv_style_selector_t s)
{ if (o && s == LV_PART_MAIN) o->pad_bottom = v; }
void lv_obj_set_style_pad_right(lv_obj_t *o, int32_t v, lv_style_selector_t s)
{ if (o && s == LV_PART_MAIN) o->pad_right = v; }
void lv_obj_set_style_pad_row(lv_obj_t *o, int32_t v, lv_style_selector_t s)
{ if (o && s == LV_PART_MAIN) o->pad_row = v; }
/* Margins live beside the object: a refusal test counts an object's bytes against a real picture's. */
static struct { const lv_obj_t *object; int32_t side[4]; } s_margins[64];
static int32_t *margin_of(const lv_obj_t *object, bool create)
{
    for (unsigned slot = 0; slot < sizeof s_margins / sizeof s_margins[0]; slot++) {
        if (s_margins[slot].object == object || (create && !s_margins[slot].object)) {
            s_margins[slot].object = object;
            return s_margins[slot].side;
        }
    }
    return NULL;
}
static void margin_forget(const lv_obj_t *object)
{
    int32_t *sides = margin_of(object, false);
    if (sides) { memset(sides, 0, sizeof s_margins[0].side); s_margins[(size_t) ((char *) sides - (char *) s_margins) / sizeof s_margins[0]].object = NULL; }
}
static void set_margin(lv_obj_t *object, int side, int32_t value, lv_style_selector_t selector)
{
    int32_t *sides = object && selector == LV_PART_MAIN ? margin_of(object, true) : NULL;
    if (sides) sides[side] = value;
}
static int32_t get_margin(const lv_obj_t *object, int side)
{
    const int32_t *sides = margin_of(object, false);
    return sides ? sides[side] : 0;
}
void lv_obj_set_style_margin_top(lv_obj_t *object, int32_t value, lv_style_selector_t selector) { set_margin(object, 0, value, selector); }
void lv_obj_set_style_margin_right(lv_obj_t *object, int32_t value, lv_style_selector_t selector) { set_margin(object, 1, value, selector); }
void lv_obj_set_style_margin_bottom(lv_obj_t *object, int32_t value, lv_style_selector_t selector) { set_margin(object, 2, value, selector); }
void lv_obj_set_style_margin_left(lv_obj_t *object, int32_t value, lv_style_selector_t selector) { set_margin(object, 3, value, selector); }
int32_t lv_obj_get_style_margin_top(const lv_obj_t *object, lv_style_selector_t selector) { (void) selector; return get_margin(object, 0); }
int32_t lv_obj_get_style_margin_right(const lv_obj_t *object, lv_style_selector_t selector) { (void) selector; return get_margin(object, 1); }
int32_t lv_obj_get_style_margin_bottom(const lv_obj_t *object, lv_style_selector_t selector) { (void) selector; return get_margin(object, 2); }
int32_t lv_obj_get_style_margin_left(const lv_obj_t *object, lv_style_selector_t selector) { (void) selector; return get_margin(object, 3); }
/* The setter beside its getter, which had none.
 *
 * Nothing in the host build was broken by the gap - net_console.c is the only
 * caller of the setter and it is not compiled against this mock, so the link
 * was and is green. It is here because a recorded property with a getter and
 * no setter is a trap set for whoever adds the next caller: the getter would
 * keep answering 0 and the arithmetic in lumilang.c that reads line space would
 * be silently measuring a label LVGL would draw taller. */
void lv_obj_set_style_text_line_space(lv_obj_t *o, int32_t v, lv_style_selector_t s)
{ if (o && s == LV_PART_MAIN) o->line_space = v; }
void lv_obj_set_style_text_font(lv_obj_t *o, const lv_font_t *f, lv_style_selector_t s)
{ if (o && s == LV_PART_MAIN) o->font = f; }

int32_t lv_obj_get_style_border_width(const lv_obj_t *o, lv_style_selector_t s) { (void) s; return o ? o->border_width : 0; }
int32_t lv_obj_get_style_pad_top(const lv_obj_t *o, lv_style_selector_t s) { (void) s; return o ? o->pad_top : 0; }
int32_t lv_obj_get_style_pad_left(const lv_obj_t *o, lv_style_selector_t s) { (void) s; return o ? o->pad_left : 0; }
int32_t lv_obj_get_style_width(const lv_obj_t *o, lv_style_selector_t s) { (void) s; return o ? o->w : 0; }
int32_t lv_obj_get_style_height(const lv_obj_t *o, lv_style_selector_t s) { (void) s; return o ? o->h : 0; }
int32_t lv_obj_get_style_min_width(const lv_obj_t *o, lv_style_selector_t s) { (void) o; (void) s; return 0; }
int32_t lv_obj_get_style_min_height(const lv_obj_t *o, lv_style_selector_t s) { (void) o; (void) s; return 0; }
uint32_t lv_obj_get_style_layout(const lv_obj_t *o, lv_style_selector_t s) { (void) o; (void) s; return LV_LAYOUT_NONE; }
lv_grid_align_t lv_obj_get_style_grid_cell_x_align(const lv_obj_t *o, lv_style_selector_t s) { (void) o; (void) s; return LV_GRID_ALIGN_START; }
lv_grid_align_t lv_obj_get_style_grid_cell_y_align(const lv_obj_t *o, lv_style_selector_t s) { (void) o; (void) s; return LV_GRID_ALIGN_START; }
int32_t lv_obj_get_style_pad_bottom(const lv_obj_t *o, lv_style_selector_t s) { (void) s; return o ? o->pad_bottom : 0; }
int32_t lv_obj_get_style_pad_right(const lv_obj_t *o, lv_style_selector_t s) { (void) s; return o ? o->pad_right : 0; }
int32_t lv_obj_get_style_pad_row(const lv_obj_t *o, lv_style_selector_t s) { (void) s; return o ? o->pad_row : 0; }
int32_t lv_obj_get_style_text_line_space(const lv_obj_t *o, lv_style_selector_t s) { (void) s; return o ? o->line_space : 0; }
int32_t lv_obj_get_style_text_letter_space(const lv_obj_t *o, lv_style_selector_t s) { (void) o; (void) s; return 0; }

/* Eight pixels a byte: nothing here draws glyphs, but a longer text measures wider. */
void lv_text_get_size(lv_point_t *size_res, const char *text, const lv_font_t *font, int32_t letter_space,
                      int32_t line_space, int32_t max_width, lv_text_flag_t flag)
{
    (void) letter_space; (void) line_space; (void) max_width; (void) flag;
    size_res->x = text ? (int32_t) strlen(text) * 8 : 0;
    size_res->y = lv_font_get_line_height(font);
}

/* A label with no font of its own inherits one, the way LVGL's cascade does.
 * The floor is the body face rather than NULL, because the overflow
 * arithmetic in lumilang.c calls lv_font_get_line_height() on whatever comes
 * back and a NULL there would be the mock inventing a crash. Declared here
 * rather than by including theme/lumilang_fonts.h: the faces are the stub in
 * lumilang_fonts_stub.c and this file has no other business with the theme. */
extern lv_font_t lumilang_body_17;
const lv_font_t *lv_obj_get_style_text_font(const lv_obj_t *o, lv_style_selector_t s)
{
    (void) s;
    if (o && o->font) return o->font;
    for (const lv_obj_t *p = o ? o->parent : NULL; p; p = p->parent)
        if (p->font) return p->font;
    return &lumilang_body_17;
}

void lv_style_transition_dsc_init(lv_style_transition_dsc_t *d, const lv_style_prop_t *props,
                                  lv_anim_path_cb_t path, uint32_t time, uint32_t delay,
                                  void *user_data)
{
    if (!d) return;
    d->props = props;
    d->path_xcb = path;
    d->time = time;
    d->delay = delay;
    d->user_data = user_data;
}

int32_t lv_anim_path_linear(const lv_anim_t *a) { (void) a; return 0; }
int32_t lv_anim_path_ease_in(const lv_anim_t *a) { (void) a; return 0; }
int32_t lv_anim_path_ease_out(const lv_anim_t *a) { (void) a; return 0; }
int32_t lv_anim_path_ease_in_out(const lv_anim_t *a) { (void) a; return 0; }
int32_t lv_anim_path_overshoot(const lv_anim_t *a) { (void) a; return 0; }
int32_t lv_anim_path_bounce(const lv_anim_t *a) { (void) a; return 0; }
void lv_anim_set_path_cb(lv_anim_t *a, lv_anim_path_cb_t path_cb) { (void) a; (void) path_cb; }
/* Endless animations, run once a frame by lvmock_anim_frame(): a `tick` reader's frame callback. @req UI-59 */
enum { MOCK_ANIMS = 16 };
typedef struct { void *owner; lv_anim_exec_xcb_t callback; int32_t end, current; } mock_anim_t;
static mock_anim_t s_anims[MOCK_ANIMS];
static int s_n_anims;

/* Finite sweeps, in start order, stepped by lvmock_sweep_to(): the frames real LVGL's timer would deliver. */
static mock_anim_t s_sweeps[MOCK_ANIMS];
static int s_sweep_count;

bool lv_anim_delete(void *var, lv_anim_exec_xcb_t exec_cb)
{
    for (int sweep = 0; sweep < s_sweep_count;) {
        if (s_sweeps[sweep].owner != var || (exec_cb && s_sweeps[sweep].callback != exec_cb)) { sweep++; continue; }
        memmove(&s_sweeps[sweep], &s_sweeps[sweep + 1], (size_t) (--s_sweep_count - sweep) * sizeof s_sweeps[0]);
    }
    for (int k = 0; k < s_n_anims; k++) {
        if (s_anims[k].owner != var || (exec_cb && s_anims[k].callback != exec_cb)) continue;
        s_anims[k] = s_anims[--s_n_anims];
        return true;
    }
    return false;
}

void lvmock_anim_frame(void)
{
    for (int frame = 0; frame < s_n_anims; frame++) s_anims[frame].callback(s_anims[frame].owner, 0);
}
/* A sweep in flight answers, as LVGL's does, with the value of its last frame; none is NULL. */
lv_anim_t *lv_anim_get(void *owner, lv_anim_exec_xcb_t callback)
{
    static lv_anim_t answer;
    for (int sweep = 0; sweep < s_sweep_count; sweep++) {
        if (s_sweeps[sweep].owner != owner || s_sweeps[sweep].callback != callback) continue;
        answer.current_value = s_sweeps[sweep].current;
        return &answer;
    }
    return NULL;
}
uint16_t lv_anim_count_running(void) { return (uint16_t) s_n_anims; }
static uint32_t s_mock_tick;
uint32_t lv_tick_get(void) { return s_mock_tick; }
void lvmock_tick(uint32_t ms) { s_mock_tick = ms; }
void lv_anim_set_delay(lv_anim_t *a, uint32_t delay) { (void) a; (void) delay; }
void lv_anim_set_repeat_count(lv_anim_t *a, uint32_t n) { if (a) a->repeat_cnt = n; }
void lv_draw_rect_dsc_init(lv_draw_rect_dsc_t *d) { memset(d, 0, sizeof *d); }
static int s_n_rect_draws, s_n_tri_draws;
#define LVMOCK_RECTS_MAX 64
static lv_area_t s_rects[LVMOCK_RECTS_MAX];
static lv_color_t s_rect_bg[LVMOCK_RECTS_MAX];
void lv_draw_rect(lv_layer_t *layer, const lv_draw_rect_dsc_t *d, const lv_area_t *a)
{
    (void) layer;
    if (a && s_n_rect_draws < LVMOCK_RECTS_MAX) {
        s_rects[s_n_rect_draws] = *a;
        s_rect_bg[s_n_rect_draws] = d->bg_color;
    }
    s_n_rect_draws++;
}
uint32_t lvmock_rect_bg(int i)
{
    if (i < 0 || i >= s_n_rect_draws || i >= LVMOCK_RECTS_MAX) return 0;
    return s_rect_bg[i].hex;
}
const lv_area_t *lvmock_rect_draw(int i)
{
    return i >= 0 && i < s_n_rect_draws && i < LVMOCK_RECTS_MAX ? &s_rects[i] : NULL;
}

void lv_draw_triangle_dsc_init(lv_draw_triangle_dsc_t *d) { memset(d, 0, sizeof *d); }
void lv_draw_triangle(lv_layer_t *layer, const lv_draw_triangle_dsc_t *d)
{
    if (layer && d) s_n_tri_draws++;
}

int lvmock_rect_draws(void) { return s_n_rect_draws; }
int lvmock_triangle_draws(void) { return s_n_tri_draws; }

void lv_draw_sw_mask_radius_init(lv_draw_sw_mask_radius_param_t *param, const lv_area_t *rect,
                                 int32_t radius, bool inv)
{
    if (!param || !rect) return;
    param->rect = *rect;
    param->radius = radius;
    param->inv = inv;
}

/* Split out of lv_draw_sw_mask_apply() below (tools/complexcheck.py's own
 * CCN gate): one point's own geometrically-real (each corner's own
 * quarter-circle, at the given radius), non-antialiased binary inside/
 * outside test - lvgl.h's own comment on the caller says why that is
 * enough here. `p->inv` is the caller's job, not this one's. */
static bool mask_radius_inside(const lv_draw_sw_mask_radius_param_t *p, int32_t x, int32_t y)
{
    int32_t dx = 0, dy = 0;
    if (x < p->rect.x1 + p->radius) dx = (p->rect.x1 + p->radius) - x;
    else if (x > p->rect.x2 - p->radius) dx = x - (p->rect.x2 - p->radius);
    if (y < p->rect.y1 + p->radius) dy = (p->rect.y1 + p->radius) - y;
    else if (y > p->rect.y2 - p->radius) dy = y - (p->rect.y2 - p->radius);
    if (dx > 0 && dy > 0) return dx * dx + dy * dy <= p->radius * p->radius;
    return x >= p->rect.x1 && x <= p->rect.x2 && y >= p->rect.y1 && y <= p->rect.y2;
}

lv_draw_sw_mask_res_t lv_draw_sw_mask_apply(void *masks[], lv_opa_t *mask_buf, int32_t abs_x,
                                            int32_t abs_y, int32_t len)
{
    if (!masks || !masks[0] || !mask_buf || len <= 0) return LV_DRAW_SW_MASK_RES_FULL_COVER;
    lv_draw_sw_mask_radius_param_t *p = masks[0];
    bool any_out = false, any_in = false;
    for (int32_t i = 0; i < len; i++) {
        bool inside = mask_radius_inside(p, abs_x + i, abs_y);
        if (p->inv) inside = !inside;
        if (inside) any_in = true;
        else { any_out = true; mask_buf[i] = 0; }
    }
    if (!any_out) return LV_DRAW_SW_MASK_RES_FULL_COVER;
    if (!any_in) return LV_DRAW_SW_MASK_RES_TRANSP;
    return LV_DRAW_SW_MASK_RES_CHANGED;
}

void lv_draw_sw_mask_free_param(void *param) { (void) param; }
static int s_mask_cleanups;
void lv_draw_sw_mask_cleanup(void) { s_mask_cleanups++; }
int lvmock_mask_cleanups(void) { return s_mask_cleanups; }

void *lv_malloc(size_t n) { return malloc(n); }
void lv_free(void *p) { free(p); }
int32_t lv_obj_get_index(const lv_obj_t *o)
{
    const lv_obj_t *p = o ? o->parent : NULL;
    for (uint32_t i = 0; p && i < p->n_kids; i++)
        if (p->kids[i] == o) return (int32_t) i;
    return -1;
}

lv_obj_t *lv_indev_get_active_obj(void) { return NULL; }

void lv_obj_move_to_index(lv_obj_t *o, int32_t index)
{
    int32_t at = lv_obj_get_index(o);
    lv_obj_t *p = o ? o->parent : NULL;
    if (at < 0 || index < 0 || (uint32_t) index >= p->n_kids) return;
    if (index < at) memmove(&p->kids[index + 1], &p->kids[index], (size_t) (at - index) * sizeof(*p->kids));
    else memmove(&p->kids[at], &p->kids[at + 1], (size_t) (index - at) * sizeof(*p->kids));
    p->kids[index] = o;
}
int32_t lv_anim_path_step(const lv_anim_t *a) { (void) a; return 0; }

/* @req UI-28 - real enough for arc_animate_to() (lumilang.c) to compile and run
 * against, not a timer-driven reimplementation - see lvgl.h's own comment on
 * lv_anim_t and lv_anim_start() for the boundary. */
void lv_anim_init(lv_anim_t *a) { if (a) { memset(a, 0, sizeof(*a)); a->early_apply = true; } }
void lv_anim_set_var(lv_anim_t *a, void *var) { if (a) a->var = var; }
void lv_anim_set_exec_cb(lv_anim_t *a, lv_anim_exec_xcb_t cb) { if (a) a->exec_cb = cb; }
void lv_anim_set_values(lv_anim_t *a, int32_t start, int32_t end)
{ if (a) { a->start_value = start; a->end_value = end; } }
void lv_anim_set_duration(lv_anim_t *a, uint32_t duration) { if (a) a->duration = duration; }
/* @req UI-43 */
void lv_anim_set_early_apply(lv_anim_t *a, bool en) { if (a) a->early_apply = en; }
/* early_apply, and an endless one kept for lvmock_anim_frame(): real LVGL calls exec_cb(var, start_value) the instant
 * an animation starts, before its first tick; nothing else here advances one. */
void lv_anim_start(lv_anim_t *a)
{
    if (!a || !a->exec_cb) return;
    if (a->repeat_cnt == LV_ANIM_REPEAT_INFINITE) {
        if (s_n_anims == MOCK_ANIMS) { fprintf(stderr, "lvmock: more than %d endless animations\n", MOCK_ANIMS); abort(); }
        s_anims[s_n_anims++] = (mock_anim_t) { a->var, a->exec_cb, 0, 0 };
    } else {
        lv_anim_delete(a->var, a->exec_cb);
        if (s_sweep_count == MOCK_ANIMS) { fprintf(stderr, "lvmock: more than %d sweeps\n", MOCK_ANIMS); abort(); }
        s_sweeps[s_sweep_count++] = (mock_anim_t) { a->var, a->exec_cb, a->end_value, a->start_value };
    }
    if (a->early_apply) a->exec_cb(a->var, a->start_value);
}

int lvmock_sweeps(void) { return s_sweep_count; }
int32_t lvmock_sweep_end(int index) { return index >= 0 && index < s_sweep_count ? s_sweeps[index].end : 0; }
void lvmock_sweeps_clear(void) { s_sweep_count = 0; }
void lvmock_sweep_to(int index, int32_t value)
{
    if (index < 0 || index >= s_sweep_count) return;
    s_sweeps[index].current = value;
    s_sweeps[index].callback(s_sweeps[index].owner, value);
}

/* --------------------------------------------------------------- events --- */

bool lv_obj_remove_event_cb_with_user_data(lv_obj_t *o, lv_event_cb_t cb, void *user_data)
{
    bool gone = false;
    for (uint32_t i = 0; o && i < o->n_ev;) {
        if (o->ev[i].cb != cb || o->ev[i].user_data != user_data) {
            i++;
            continue;
        }
        memmove(&o->ev[i], &o->ev[i + 1], (o->n_ev - i - 1) * sizeof o->ev[0]);
        o->n_ev--;
        gone = true;
    }
    return gone;
}

lv_event_dsc_t *lv_obj_add_event_cb(lv_obj_t *o, lv_event_cb_t cb, lv_event_code_t code, void *user_data)   // namecheck: ok LVGL's own API, as the mock declares it
{
    if (!o) return NULL;
    if (o->n_ev >= LVM_MAX_EV) {
        fprintf(stderr, "lvmock: more than %d event callbacks on one object\n", LVM_MAX_EV);
        abort();
    }
    o->ev[o->n_ev].cb = cb;
    o->ev[o->n_ev].code = code;
    o->ev[o->n_ev].user_data = user_data;
    return (lv_event_dsc_t *) &o->ev[o->n_ev++];
}

/* The first registration of `cb`, as LVGL's own does. */
bool lv_obj_remove_event_cb(lv_obj_t *o, lv_event_cb_t cb)
{
    for (uint32_t i = 0; o && i < o->n_ev; i++) {
        if (o->ev[i].cb != cb) continue;
        memmove(&o->ev[i], &o->ev[i + 1], (o->n_ev - i - 1) * sizeof o->ev[0]);
        o->n_ev--;
        return true;
    }
    return false;
}

uint32_t lv_obj_get_event_count(lv_obj_t *o) { return o ? o->n_ev : 0; }

void lv_obj_get_content_coords(const lv_obj_t *o, lv_area_t *a) { lv_obj_get_coords(o, a); }
/* No finger unless a test puts one on a scroller: lvmock_drag_scroller(o) makes lv_indev_active() answer a pointer that is
 * scrolling `o`, and NULL clears it. lvmock_boot() clears it too. */
static lv_obj_t *s_drag_scroller;
static int s_drag_indev;
void lvmock_drag_scroller(lv_obj_t *object) { s_drag_scroller = object; }
lv_indev_t *lvmock_indev(void) { return (lv_indev_t *) &s_drag_indev; }
/* A pointer at lvmock_point(x, y) until lvmock_point_off(): lv_indev_active() answers it and lv_indev_get_point() reads it. */
static lv_point_t s_point;
static bool s_pointer_on;
void lvmock_point(int32_t x, int32_t y) { s_point = (lv_point_t) { x, y }; s_pointer_on = true; }
void lvmock_point_off(void) { s_pointer_on = false; }
lv_indev_t *lv_indev_active(void) { return s_drag_scroller || s_pointer_on ? lvmock_indev() : NULL; }
void lv_indev_wait_release(lv_indev_t *indev) { (void) indev; }
lv_obj_t *lv_indev_get_scroll_obj(const lv_indev_t *device) { (void) device; return s_drag_scroller; }
void lv_indev_get_point(const lv_indev_t *device, lv_point_t *point) { (void) device; *point = s_pointer_on ? s_point : (lv_point_t) { 0, 0 }; }
/* Run at once: nothing in the mock is mid-event when this is called. */
/* Immediate, unless a test defers it as LVGL's timer would: a tap that rebuilds must not free the object mid-dispatch. */
static bool s_defer_async;
static struct { lv_async_cb_t cb; void *user_data; } s_async[16];
static int s_n_async;
int lv_async_call(lv_async_cb_t cb, void *user_data)
{
    if (!s_defer_async || s_n_async >= 16) { cb(user_data); return 0; }
    s_async[s_n_async].cb = cb;
    s_async[s_n_async++].user_data = user_data;
    return 0;
}
void lvmock_defer_async(bool on) { s_defer_async = on; }
void lvmock_run_async(void)
{
    int n = s_n_async;
    s_n_async = 0;
    for (int i = 0; i < n; i++) s_async[i].cb(s_async[i].user_data);
}

lv_event_dsc_t *lv_obj_get_event_dsc(lv_obj_t *o, uint32_t i)
{
    if (!o || i >= o->n_ev) return NULL;
    return (lv_event_dsc_t *) &o->ev[i];
}

lv_event_cb_t lv_event_dsc_get_cb(lv_event_dsc_t *descriptor) { return descriptor ? ((ev_t *) descriptor)->cb : NULL; }
void *lv_event_dsc_get_user_data(lv_event_dsc_t *descriptor) { return descriptor ? ((ev_t *) descriptor)->user_data : NULL; }

struct lv_event_t { lv_obj_t *target; void *user_data; lv_layer_t *layer; lv_event_code_t code; void *param; };
void     *lv_event_get_target(lv_event_t *e) { return e ? ((struct lv_event_t *) e)->target : NULL; }
lv_event_t *lv_mock_event(lv_obj_t *target, void *user_data, lv_event_code_t code)
{
    static struct lv_event_t ev;
    ev = (struct lv_event_t) { target, user_data, NULL, code, NULL };
    return &ev;
}
void lv_obj_set_ext_click_area(lv_obj_t *o, int32_t size) { (void) o; (void) size; }
void *lv_event_get_param(lv_event_t *e) { return e ? ((struct lv_event_t *) e)->param : NULL; }
bool lv_mock_hit_test(lv_obj_t *o, int32_t x, int32_t y)
{
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    lv_point_t p = { x, y };
    lv_hit_test_info_t info = { &p, x >= a.x1 && x <= a.x2 && y >= a.y1 && y <= a.y2 };
    if (info.res && lv_obj_has_flag(o, LV_OBJ_FLAG_ADV_HITTEST)) fire_event_param(o, LV_EVENT_HIT_TEST, NULL, &info);
    return info.res;
}
lv_obj_t *lv_event_get_target_obj(lv_event_t *e) { return e ? ((struct lv_event_t *) e)->target : NULL; }
lv_obj_t *lv_event_get_current_target_obj(lv_event_t *e) { return lv_event_get_target_obj(e); }
void *lv_event_get_current_target(lv_event_t *e) { return lv_event_get_target_obj(e); }   // namecheck: ok LVGL's own API, as the mock declares it
void     *lv_event_get_user_data(lv_event_t *e) { return e ? ((struct lv_event_t *) e)->user_data : NULL; }
lv_layer_t *lv_event_get_layer(lv_event_t *e) { return e ? ((struct lv_event_t *) e)->layer : NULL; }
lv_event_code_t lv_event_get_code(lv_event_t *e) { return e ? ((struct lv_event_t *) e)->code : LV_EVENT_ALL; }
/* Nothing here clips a draw, so there is nothing to widen - accepting the
 * call is enough to let real-LVGL and mock code paths compile identically.
 * @req UI-29 */
void lv_event_set_ext_draw_size(lv_event_t *e, int32_t size) { (void) e; (void) size; }

/* @req UI-29 - a `line` node's LV_EVENT_DRAW_MAIN handler is never fired by
 * anything else here (nothing in this mock draws a frame), so a test that
 * wants to see what a line drew asks for it directly - the same shape
 * fire_delete() already is for LV_EVENT_DELETE, public rather than internal
 * because a redraw is not implied by any other lvmock call the way a delete
 * is implied by lv_obj_delete(). `layer` clips nothing, so every segment
 * reaches the record below. */
#define LVM_MAX_LINE_DRAWS 64
static lv_draw_line_dsc_t s_line_draws[LVM_MAX_LINE_DRAWS];
static int s_n_line_draws;

void lvmock_fire_draw(lv_obj_t *o)
{
    if (!o) return;
    s_n_line_draws = s_n_rect_draws = s_n_tri_draws = 0;
    static lv_layer_t whole = { ._clip_area = { INT16_MIN, INT16_MIN, INT16_MAX, INT16_MAX }, .opa = LV_OPA_COVER };
    fire_event(o, LV_EVENT_DRAW_MAIN, &whole);
}

void lvmock_fire_draw_clipped(lv_obj_t *o, const lv_area_t *clip)
{
    if (!o || !clip) return;
    s_n_line_draws = s_n_rect_draws = s_n_tri_draws = 0;
    lv_layer_t pass = { ._clip_area = *clip, .opa = LV_OPA_COVER };
    fire_event(o, LV_EVENT_DRAW_MAIN, &pass);
}

int lvmock_line_draws(void) { return s_n_line_draws; }

/* lv_mock.h says what this stands in for. */
void lvmock_fire(lv_obj_t *o, lv_event_code_t code)
{
    if (o) fire_event(o, code, NULL);
}

void lvmock_fire_size_changed(lv_obj_t *o)
{
    if (!o) return;
    fire_event(o, LV_EVENT_SIZE_CHANGED, NULL);
}

const lv_draw_line_dsc_t *lvmock_line_draw(int i)
{
    return (i >= 0 && i < s_n_line_draws) ? &s_line_draws[i] : NULL;
}

void lv_draw_line_dsc_init(lv_draw_line_dsc_t *dsc)
{
    if (!dsc) return;
    memset(dsc, 0, sizeof(*dsc));
    dsc->color = lv_color_hex(0);
}

void lv_draw_line(lv_layer_t *layer, const lv_draw_line_dsc_t *dsc)
{
    (void) layer;
    if (!dsc || s_n_line_draws >= LVM_MAX_LINE_DRAWS) return;
    s_line_draws[s_n_line_draws++] = *dsc;
}

/* --------------------------------------------------------------- labels --- */

void lv_label_set_text(lv_obj_t *o, const char *t)
{
    if (o) snprintf(o->text, sizeof(o->text), "%s", t ? t : "");
}

void lv_label_set_text_fmt(lv_obj_t *o, const char *fmt, ...)
{
    if (!o) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(o->text, sizeof(o->text), fmt, ap);
    va_end(ap);
}

void lv_label_set_long_mode(lv_obj_t *o, lv_label_long_mode_t m) { (void) o; (void) m; }

/* A text lumilang_text.inc made keeps its string in its own record, right after the lv_obj_t (asserted there). */
typedef struct { lv_obj_t base; char *text; } lvm_text_view_t;
char *lv_label_get_text(const lv_obj_t *o)
{
    if (o && o->own_class && !strcmp(o->own_class->name, "lumilang_text")) {
        char *text = ((const lvm_text_view_t *) o)->text;
        return text ? text : (char *) "";
    }
    return (char *) (o ? o->text : "");
}

/* Bar and slider's range is recorded and not applied: a range is a claim
 * about real LVGL's clamping, which lv_mock.h's header says this file does
 * not model, and nothing here ever reads either back. An arc's range is
 * different since @req UI-28: arc_range() (lumilang.c) reads it back at both
 * ends of a sweep, so lv_arc_set_range() below keeps it instead. */
void lv_bar_set_range(lv_obj_t *o, int32_t lo, int32_t hi) { (void) o; (void) lo; (void) hi; }
void lv_bar_set_value(lv_obj_t *o, int32_t v, bool a) { (void) a; if (o) o->value = v; }
void lv_arc_set_range(lv_obj_t *o, int32_t lo, int32_t hi)
{ if (o) { o->arc_min = lo; o->arc_max = hi; } }
/* The two background angles ARE state a test asks about: `arc_from`/`arc_to`
 * are read back off the widget when a class states only one of them. */
void lv_arc_set_bg_angles(lv_obj_t *o, int32_t start, int32_t end)
{ if (o) { o->arc_from = start; o->arc_to = end; } }
void lv_arc_set_rotation(lv_obj_t *o, int32_t r) { if (o) o->arc_rot = r; }
void lv_arc_set_mode(lv_obj_t *o, lv_arc_mode_t m) { if (o) o->arc_mode = (int) m; }
int32_t lv_arc_get_bg_angle_start(lv_obj_t *o) { return o ? o->arc_from : 135; }
int32_t lv_arc_get_bg_angle_end(lv_obj_t *o)   { return o ? o->arc_to : 45; }
int32_t lv_arc_get_min_value(lv_obj_t *o) { return o ? o->arc_min : 0; }
int32_t lv_arc_get_max_value(lv_obj_t *o) { return o ? o->arc_max : 100; }
void lv_arc_set_value(lv_obj_t *o, int32_t v) { if (o) o->value = v; }
void lv_slider_set_range(lv_obj_t *object, int32_t low, int32_t high) { if (object) { object->arc_min = low; object->arc_max = high; } }
void lv_slider_set_value(lv_obj_t *o, int32_t v, bool a) { (void) a; if (o) o->value = v; }
/* A bar lumilang_bar.inc made reads from its own record (the value follows the lv_obj_t, asserted there); the mock's, from the mock. */
typedef struct { lv_obj_t base; int32_t value; } lvm_bar_view_t;
int32_t lv_bar_get_value(const lv_obj_t *o)   // namecheck: ok LVGL's own API, as the mock declares it
{
    if (o && o->own_class && !strcmp(o->own_class->name, "bar")) return ((const lvm_bar_view_t *) o)->value;
    return o ? o->value : 0;
}
int32_t lv_arc_get_value(const lv_obj_t *o)    { return o ? o->value : 0; }
int32_t lv_slider_get_value(const lv_obj_t *o) { return o ? o->value : 0; }
int32_t lv_slider_get_min_value(const lv_obj_t *object) { return object->arc_min; }
int32_t lv_slider_get_max_value(const lv_obj_t *object) { return object->arc_max; }

/* ---------------------------------------------------------------- indev --- */

void lvmock_add_pointer(bool pressed)
{
    if (s_n_indev >= LVM_MAX_INDEV) return;
    s_indev[s_n_indev].type = LV_INDEV_TYPE_POINTER;
    s_indev[s_n_indev].state = pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    s_indev[s_n_indev].scroll_limit = 0;
    s_n_indev++;
}

lv_indev_t *lv_indev_get_next(lv_indev_t *d)
{
    if (s_n_indev == 0) return NULL;
    if (!d) return &s_indev[0];
    int i = (int) (d - s_indev);
    return (i + 1 < s_n_indev) ? &s_indev[i + 1] : NULL;
}

lv_indev_type_t  lv_indev_get_type(lv_indev_t *d)  { return d ? d->type : LV_INDEV_TYPE_NONE; }
lv_indev_state_t lv_indev_get_state(lv_indev_t *d) { return d ? d->state : LV_INDEV_STATE_RELEASED; }
void lv_indev_set_scroll_limit(lv_indev_t *d, uint8_t px) { if (d) d->scroll_limit = px; }
lv_indev_read_cb_t lv_indev_get_read_cb(lv_indev_t *d) { return d ? d->read_cb : NULL; }
void lv_indev_set_read_cb(lv_indev_t *d, lv_indev_read_cb_t cb) { if (d) d->read_cb = cb; }
lv_obj_t *lv_indev_search_obj(lv_obj_t *o, lv_point_t *p) { (void) o; (void) p; return NULL; }
bool lv_obj_is_visible(const lv_obj_t *o) { return o && !(o->flags & LV_OBJ_FLAG_HIDDEN); }

int lvmock_scroll_limit(int i)
{
    return (i >= 0 && i < s_n_indev) ? s_indev[i].scroll_limit : -1;
}

/* ---------------------------------------------------------------- misc ---- */

lv_color_t lv_color_hex(uint32_t c) { lv_color_t r = { .hex = c }; return r; }   // namecheck: ok LVGL's own API, as the mock declares it

lv_color_t lv_color_mix(lv_color_t c1, lv_color_t c2, uint8_t mix)
{
    uint32_t out = 0;
    for (int s = 0; s <= 16; s += 8) {
        uint32_t a = (c1.hex >> s) & 0xFF, b = (c2.hex >> s) & 0xFF;
        out |= ((a * mix + b * (255u - mix) + 127u) / 255u) << s;
    }
    return lv_color_hex(out);
}

int32_t    lv_pct(int32_t x) { return LV_PCT(x); }
int32_t    lv_font_get_line_height(const lv_font_t *f) { return f ? f->line_height : 17; }

/* ------------------------------------------------------------ questions --- */

static int count(lv_obj_t *o)
{
    if (!o) return 0;
    int n = 1;
    for (uint32_t i = 0; i < o->n_kids; i++) n += count(o->kids[i]);
    return n;
}

int lvmock_subtree(lv_obj_t *root) { return count(root); }
int lvmock_created(void) { return s_created; }
bool lvmock_style_refresh_enabled(void) { return s_style_refresh; }
int lvmock_style_refreshes(void) { return s_style_refreshes; }
void lvmock_style_refreshes_reset(void) { s_style_refreshes = 0; }
int lvmock_serial(const lv_obj_t *o) { return o ? o->serial : 0; }
bool lvmock_align_of(const lv_obj_t *o, int32_t *x, int32_t *y)
{
    if (!o || !o->aligned) return false;
    *x = o->align_x;
    *y = o->align_y;
    return true;
}
int32_t lvmock_arc_from(const lv_obj_t *o) { return o ? o->arc_from : 0; }
int32_t lvmock_arc_to(const lv_obj_t *o)   { return o ? o->arc_to : 0; }
int32_t lvmock_arc_rot(const lv_obj_t *o)  { return o ? o->arc_rot : 0; }
int32_t lvmock_arc_mode(const lv_obj_t *o) { return o ? o->arc_mode : 0; }

const char *lvmock_class(const lv_obj_t *o) { return o ? o->cls : NULL; }

static char s_alltext[2048];

static void gather(lv_obj_t *o)
{
    if (!o) return;
    const char *text = lv_label_get_text(o);   /* the mock's label, or the text LumiLang made */
    if (text[0]) {
        size_t at = strlen(s_alltext);
        snprintf(s_alltext + at, sizeof(s_alltext) - at, "%s%s", at ? "\n" : "", text);
    }
    for (uint32_t i = 0; i < o->n_kids; i++) gather(o->kids[i]);
}

const char *lvmock_all_text(lv_obj_t *root)
{
    s_alltext[0] = '\0';
    gather(root);
    return s_alltext;
}

/* --- display refresh hook (UI-37) ---------------------------------------- */
static lv_event_cb_t s_refr_cb;
static void *s_refr_ud;
static struct lv_display_t { int unused; } s_display;

lv_display_t *lv_display_get_default(void) { return &s_display; }

void lv_display_add_event_cb(lv_display_t *d, lv_event_cb_t cb, lv_event_code_t filter, void *user_data)
{
    (void) d;
    if (filter != LV_EVENT_REFR_START) return;
    s_refr_cb = cb;
    s_refr_ud = user_data;
}

/* One hook, so removing the one that is there is all this has to do - the
 * renderer removes before it adds so that a hook cannot be registered twice
 * on one display. */
uint32_t lv_display_remove_event_cb_with_user_data(lv_display_t *d, lv_event_cb_t cb, void *user_data)
{
    (void) d; (void) user_data;
    if (s_refr_cb != cb) return 0;
    s_refr_cb = NULL;
    s_refr_ud = NULL;
    return 1;
}

void lv_mock_refr(void)
{
    (void) s_refr_ud;
    if (s_refr_cb) s_refr_cb(NULL);   /* the hook reads nothing from its event */
}

/* @req UI-59 */
lv_display_t *lv_obj_get_display(const lv_obj_t *o) { return o ? lv_display_get_default() : NULL; }
void lv_display_send_event(lv_display_t *d, lv_event_code_t code, void *param) { (void) d; (void) code; (void) param; }
int32_t lv_cubic_bezier(int32_t x, int32_t x1, int32_t y1, int32_t x2, int32_t y2) { (void) x1; (void) y1; (void) x2; (void) y2; return x; }

/* @req UI-66 - lumilang_look.inc's reads and its one timer. The mock keeps no style values
 * but a tint, and runs no timers: a look's frames are the real harness's. */
lv_style_value_t lv_obj_get_style_prop(const lv_obj_t *o, lv_part_t part, lv_style_prop_t p)
{
    (void) part;
    lv_style_value_t v = { .num = 0 };
    if (p == LV_STYLE_IMAGE_RECOLOR && o) v.color = lv_color_hex(lvmock_image_recolor(o));
    return v;
}

bool lv_obj_remove_local_style_prop(lv_obj_t *o, lv_style_prop_t p, lv_style_selector_t s)
{
    (void) o; (void) p; (void) s;
    return false;
}

static int s_mock_timer;
lv_timer_t *lv_timer_create(lv_timer_cb_t cb, uint32_t period, void *user_data)
{
    (void) cb; (void) period; (void) user_data;
    return (lv_timer_t *) &s_mock_timer;
}
void lv_timer_pause(lv_timer_t *t) { (void) t; }
void lv_timer_reset(lv_timer_t *t) { (void) t; }
lv_timer_t *lv_display_get_refr_timer(lv_display_t *d) { (void) d; return (lv_timer_t *) &s_mock_timer; }
void lv_obj_report_style_change(lv_style_t *style) { (void) style; }
void lv_style_reset(lv_style_t *s) { (void) s; }   // namecheck: ok LVGL's own API, as the mock declares it
void lv_obj_set_scrollable(lv_obj_t *o, bool scrollable) { (void) o; (void) scrollable; }   // namecheck: ok LVGL's own API, as the mock declares it
void lv_obj_set_scroll_on_focus(lv_obj_t *o, bool on) { (void) o; (void) on; }   // namecheck: ok LVGL's own API, as the mock declares it
void lv_timer_resume(lv_timer_t *t) { (void) t; }
bool lv_timer_get_paused(lv_timer_t *t) { (void) t; return true; }
void lv_timer_delete(lv_timer_t *t) { (void) t; }
void lv_obj_set_style_transform_pivot_x(lv_obj_t *o, int32_t v, lv_style_selector_t s) { (void) o; (void) v; (void) s; }
void lv_obj_set_style_transform_pivot_y(lv_obj_t *o, int32_t v, lv_style_selector_t s) { (void) o; (void) v; (void) s; }
void lv_image_set_rotation(lv_obj_t *o, int32_t angle) { (void) o; (void) angle; }
int32_t lv_image_get_rotation(lv_obj_t *o) { (void) o; return 0; }

/* @req UI-106: a text field and the keyboard draw their own text; nothing here reads it. */
void lv_draw_label_dsc_init(lv_draw_label_dsc_t *descriptor) { memset(descriptor, 0, sizeof *descriptor); }
void lv_draw_label(lv_layer_t *layer, const lv_draw_label_dsc_t *descriptor, const lv_area_t *area)
{
    (void) layer;
    (void) descriptor;
    (void) area;
}
void lv_obj_delete_async(lv_obj_t *object) { lv_obj_delete(object); }
void lv_obj_set_style_border_side(lv_obj_t *object, lv_border_side_t side, lv_style_selector_t selector) { (void) object; (void) side; (void) selector; }
lv_color_t lv_obj_get_style_text_color(const lv_obj_t *object, lv_style_selector_t selector) { (void) object; (void) selector; return (lv_color_t) { .hex = 0 }; }
void lv_obj_send_event(lv_obj_t *object, int code, void *parameter)
{
    (void) parameter;
    lvmock_fire(object, (lv_event_code_t) code);   /* delivered as LVGL delivers it: the field's enter, a scrim's tap */
}

lv_state_t lv_event_get_prev_state(lv_event_t *e) { (void) e; return 0; }   // namecheck: ok LVGL's own API, as the mock declares it

bool lv_obj_has_class(const lv_obj_t *o, const lv_obj_class_t *cls) { return lv_obj_check_type(o, cls); }   // namecheck: ok LVGL's own API, as the mock declares it

/* The class that states it decides; an object of a class that says nothing takes its base class's answer. */
bool lv_obj_is_editable(const lv_obj_t *o)   // namecheck: ok LVGL's own API, as the mock declares it
{
    for (const lv_obj_class_t *k = o ? o->own_class : NULL; k; k = k->base_class)   // namecheck: ok LVGL's own API, as the mock declares it
        if (k->editable != 0) return k->editable == 1;
    return false;
}

/* The mock keeps a picture's header in the descriptor, as LVGL's decoder reads it; any descriptor is one it can read. */
lv_result_t lv_image_decoder_get_info(const void *src, lv_image_header_t *header)
{
    if (!src || !header) return LV_RESULT_INVALID;
    *header = ((const lv_image_dsc_t *) src)->header;
    return LV_RESULT_OK;
}

void lv_text_get_size_attributes(lv_point_t *size_res, const char *text, const lv_font_t *font, const lv_text_attributes_t *a)   // namecheck: ok LVGL's own API, as the mock declares it
{
    lv_text_get_size(size_res, text, font, a->letter_space, a->line_space, a->max_width, a->text_flags);
}
uint32_t lv_text_get_encoded_length(const char *text)
{
    uint32_t n = 0;   // namecheck: ok LVGL's own API, as the mock declares it
    for (; text && *text; text++) n += ((unsigned char) *text & 0xC0) != 0x80;
    return n;
}
void *lv_malloc_zeroed(size_t n) { return calloc(1, n); }   // namecheck: ok LVGL's own API, as the mock declares it
void *lv_realloc(void *p, size_t n) { return realloc(p, n); }   // namecheck: ok LVGL's own API, as the mock declares it
char *lv_strdup(const char *s)   // namecheck: ok LVGL's own API, as the mock declares it
{
    size_t n = strlen(s) + 1;   // namecheck: ok LVGL's own API, as the mock declares it
    char *copy = malloc(n);
    if (copy) memcpy(copy, s, n);
    return copy;
}

int32_t lv_font_get_glyph_width(const lv_font_t *font, uint32_t letter, uint32_t next) { (void) font; (void) letter; (void) next; return 8; }
int32_t lv_text_get_line_width(const char *text, uint32_t length, const lv_font_t *font, const lv_text_attributes_t *attributes)
{
    (void) text; (void) font; (void) attributes;
    return (int32_t) length * 8;
}
uint32_t lv_text_get_next_line(const char *text, uint32_t length, const lv_font_t *font, int32_t *used_width,
                               const lv_text_attributes_t *attributes)
{
    (void) font; (void) attributes;
    uint32_t n = 0;   // namecheck: ok LVGL's own API, as the mock declares it
    while (n < length && text[n] && text[n] != '\n') n++;
    if (n < length && text[n] == '\n') n++;
    if (used_width) *used_width = (int32_t) n * 8;
    return n;
}
void lv_text_encoded_letter_next_2(const char *text, uint32_t *letter, uint32_t *letter_next, uint32_t *index)
{
    *letter = (unsigned char) text[*index];
    *letter_next = *letter ? (unsigned char) text[*index + 1] : 0;
    if (*letter) (*index)++;
}
uint32_t lv_text_encoded_prev(const char *text, uint32_t *index)
{
    if (*index > 0) (*index)--;
    return (unsigned char) text[*index];
}
uint32_t lv_text_encoded_get_char_id(const char *text, uint32_t byte_id) { (void) text; return byte_id; }
uint32_t lv_text_encoded_get_byte_id(const char *text, uint32_t char_id) { (void) text; return char_id; }

/* LVGL's table is degrees in, 15-bit fixed point out; the mock takes the libm sine to the same scale. */
int16_t lv_trigo_sin(int16_t angle) { return (int16_t) lround(sin((double) angle * 3.14159265358979323846 / 180.0) * 32767.0); }
