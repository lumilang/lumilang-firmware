/*
 * plug_view - a view as view() returned it, onto the glass: text, the
 * document already up, or a tree read as it arrived; and a server's theme.
 *
 * @req CAP-6
 */
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_err.h"
#include "lumilang.h"
#include "lumilang_colors.h"
#include "lumilang_doc.h"
#include "plug.h"
#include "plug_doc.h"
#include "plug_view.h"
#include "lumilang_theme.h"

luminode_doc_t *plug_view_tree(uint64_t *fp, size_t *len)
{
    plug_doc_t *doc = plug_view_take();
    return doc ? plug_doc_unwrap(doc, fp, len) : NULL;
}

/* A state as the render hook got it, as the renderer takes it. */
static const char *state_in(const char *state_json)
{
    if (state_json != plug_state_doc) return state_json;
    plug_doc_t *doc = plug_state_take();   /* NULL: already given, by a patch that fell back */
    uint64_t fp;
    size_t len;
    if (doc) lumilang_state_give(plug_doc_unwrap(doc, &fp, &len));
    return lumilang_state_tree;
}

static esp_err_t view_in(const char *doc, const char *state_json, lumilang_report_t *rep)
{
    if (doc != plug_view_doc) return lumilang_load(doc == plug_view_keep ? NULL : doc, state_json, rep);
    uint64_t fp = 0;
    size_t len = 0;
    luminode_doc_t *tree = plug_view_tree(&fp, &len);
    return lumilang_load_parsed(tree, fp, len, state_json, rep);
}

esp_err_t lumilang_render_view(const char *doc, const char *state_json, lumilang_report_t *rep)
{
    esp_err_t err = view_in(doc, state_in(state_json), rep);
    lumilang_state_give(NULL);   /* a refusal before the state was read */
    return err;
}

esp_err_t lumilang_patch_view(const char *state_json, lumilang_report_t *rep)
{
    esp_err_t err = lumilang_patch(state_in(state_json), rep);
    if (err != ESP_ERR_INVALID_STATE) lumilang_state_give(NULL);   /* kept for the render that follows */
    return err;
}

/* ---------------------------------------------------------------- theme --- */

typedef struct { char *at; size_t left; } out_t;

static void emit(out_t *o, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(o->at, o->left, fmt, ap);
    va_end(ap);
    size_t k = n < 0 ? 0 : (size_t) n < o->left ? (size_t) n : o->left ? o->left - 1 : 0;
    o->at += k;
    o->left -= k;
}

#define THEME_REFUSED_MAX 8
typedef struct { char key[24]; const char *why; } refusal_t;
typedef struct { refusal_t r[THEME_REFUSED_MAX]; int n; } refusals_t;

/* The key as the report can quote it: anything but a name character is `?`. */
static void refuse_key(refusals_t *rs, const char *key, unsigned len, const char *why)
{
    if (rs->n == THEME_REFUSED_MAX) return;
    char *out = rs->r[rs->n].key;
    unsigned i = 0;
    for (; key && i < len && i + 1 < sizeof rs->r[rs->n].key; i++)
        out[i] = isalnum((unsigned char) key[i]) || key[i] == '_' || key[i] == '-' ? key[i] : '?';
    out[i] = '\0';
    rs->r[rs->n++].why = why;
}

/* "#rrggbb" and nothing else: luminode classifies a colour only under a style key. */
static bool hex_at(const luminode_doc_t *d, uint16_t h, uint32_t *rgb)
{
    char s[8];
    if (luminode_str_copy(d, h, s, sizeof s) != 7 || s[0] != '#') return false;
    for (int i = 1; i < 7; i++)
        if (!isxdigit((unsigned char) s[i])) return false;
    *rgb = (uint32_t) strtoul(s + 1, NULL, 16);
    return true;
}

static int token_named(const char *name, unsigned len)
{
    for (int i = 0; i < lumilang_theme_count(); i++)
        if (strlen(lumilang_theme_name_at(i)) == len && !memcmp(lumilang_theme_name_at(i), name, len)) return i;
    return -1;
}

static int take_colors(const luminode_doc_t *d, uint16_t obj, lumilang_theme_given_t *given, refusals_t *rs)
{
    int n = 0;
    for (uint16_t m = luminode_first(d, obj); m; m = luminode_next(d, m)) {
        unsigned len;
        const char *key = luminode_key_span(d, m, &len);
        int t = key ? token_named(key, len) : -1;
        uint32_t rgb;
        if (t < 0) refuse_key(rs, key, len, "not a token");
        else if (!hex_at(d, m, &rgb)) refuse_key(rs, key, len, "not #rrggbb");
        else if (n == LUMILANG_THEME_MAX) refuse_key(rs, key, len, "given twice");
        else given[n++] = (lumilang_theme_given_t) {(uint8_t) t, rgb};
    }
    return n;
}

typedef struct { uint32_t seed; lumilang_mode_t mode; lumilang_theme_given_t given[LUMILANG_THEME_MAX]; int n; } theme_msg_t;

/* The message's members into `m`, over the panel's own seed and mode. */
static void read_theme(const luminode_doc_t *d, theme_msg_t *m, refusals_t *rs)
{
    uint16_t root = luminode_root(d);
    for (uint16_t k = root ? luminode_first(d, root) : 0; k; k = luminode_next(d, k)) {
        unsigned len;
        const char *key = luminode_key_span(d, k, &len);
        char word[8];
        if (!key) continue;
        if (len == 4 && !memcmp(key, "seed", 4)) {
            if (!hex_at(d, k, &m->seed)) refuse_key(rs, key, len, "not #rrggbb");
        } else if (len == 4 && !memcmp(key, "mode", 4)) {
            if (luminode_str_copy(d, k, word, sizeof word) < 0 || !lumilang_theme_mode_from(word, &m->mode))
                refuse_key(rs, key, len, "not dark, light or night");
        } else if (len == 6 && !memcmp(key, "colors", 6) && luminode_type(d, k) == LUMIN_OBJECT) {
            m->n = take_colors(d, k, m->given, rs);
        } else {
            refuse_key(rs, key, len, "not seed, mode or colors");
        }
    }
}

static void write_report(out_t *o, const lumilang_theme_walk_t *w, int nw, const refusals_t *rs,
                         const char *ignored, bool rebuilt)
{
    emit(o, "{\"theme\":\"%s\",\"contract\":{\"name\":\"" LUMILANG_THEME_CONTRACT "\",\"version\":%d},\"walked\":{",
         lumilang_theme_id(), LUMILANG_THEME_CONTRACT_VERSION);
    for (int i = 0; i < nw; i++)
        emit(o, "%s\"%s\":[\"#%06x\",\"#%06x\"]", i ? "," : "", lumilang_theme_name_at(w[i].tok),
             (unsigned) w[i].given, (unsigned) w[i].shown);
    emit(o, "},\"refused\":{");
    for (int i = 0; i < rs->n; i++) emit(o, "%s\"%s\":\"%s\"", i ? "," : "", rs->r[i].key, rs->r[i].why);
    emit(o, "}");
    if (ignored) emit(o, ",\"ignored\":\"%s\"", ignored);
    emit(o, ",\"rebuilt\":%s}", rebuilt ? "true" : "false");
}

/* The panel's own theme, as it was before a server's; a cleared message puts it back.
 * @req UI-61 @lumilang-cap theme */
static struct { bool have; uint32_t seed; lumilang_mode_t mode; } s_own;

/* E-paper is white paper and black ink: no dark, stored or served. @req UI-97 */
static bool s_paper;

void lumilang_theme_for_paper(const char *palette)
{
    const lumilang_theme_cfg_t *tc = lumilang_theme_cfg();
    s_paper = true;
    lumilang_theme_set(tc->direction, tc->seed, LUMILANG_MODE_LIGHT, palette ? LUMILANG_DISPLAY_PALETTE : LUMILANG_DISPLAY_MONO,
                    palette ? palette : tc->palette);
}

bool lumilang_theme_view(plug_doc_t *msg, char *report, size_t cap)
{
    const lumilang_theme_cfg_t *cfg = lumilang_theme_cfg();
    if (!s_own.have) {
        s_own.have = true;
        s_own.seed = cfg->seed;
        s_own.mode = cfg->mode;
    }
    theme_msg_t m = {.seed = s_own.seed, .mode = s_own.mode};
    refusals_t rs = {.n = 0};
    uint64_t fp;
    size_t len;
    luminode_doc_t *d = msg ? plug_doc_unwrap(msg, &fp, &len) : NULL;
    if (d) read_theme(d, &m, &rs);
    luminode_free(d);
    const char *ignored = s_paper && m.mode != LUMILANG_MODE_LIGHT ? lumilang_theme_mode_name(m.mode) : NULL;
    if (ignored) m.mode = LUMILANG_MODE_LIGHT;

    uint32_t old[LUMILANG_THEME_MAX], now[LUMILANG_THEME_MAX];
    lumilang_theme_walk_t walked[LUMILANG_THEME_MAX];
    int count = lumilang_theme_count();
    for (int i = 0; i < count; i++) old[i] = lumilang_theme_rgb_at(i);
    out_t o = {report, cap};
    int nw = lumilang_theme_give(m.seed, m.mode, m.given, m.n, walked);
    if (nw < 0) {
        emit(&o, "{\"theme\":\"%s\",\"error\":\"%s\"}", lumilang_theme_id(), lumilang_theme_error());
        return true;
    }
    for (int i = 0; i < count; i++) now[i] = lumilang_theme_rgb_at(i);
    if (!ignored && m.n)
        ignored = m.mode == LUMILANG_MODE_NIGHT ? "night"
                : cfg->display != LUMILANG_DISPLAY_COLOUR ? lumilang_theme_display_name(cfg->display) : NULL;
    write_report(&o, walked, nw, &rs, ignored, lumilang_retheme(old, now, count));
    return true;
}
