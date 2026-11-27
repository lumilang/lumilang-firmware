/*
 * plug_view - a view as view() returned it, onto the glass: text, the
 * document already up, or a tree read as it arrived; and the theme, the server's and the person's.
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
#include "esp_log.h"
#include "theme_choice.h"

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
    plug_doc_t *taken = plug_view_take();   /* NULL: none handed over */
    luminode_doc_t *tree = taken ? plug_doc_unwrap(taken, &fp, &len) : NULL;   /* first: the call reads fp and len as arguments */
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

static const char *TAG = "theme";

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

typedef struct {
    bool has_seed;
    uint32_t seed;
    theme_server_t view;
    lumilang_theme_given_t given[LUMILANG_THEME_MAX];
    int given_count;
} theme_message_t;

static bool key_is(const char *key, unsigned length, const char *word)
{
    return key && length == strlen(word) && !memcmp(key, word, length);
}

/* `"sun":{"rise":"HH:MM","set":"HH:MM"}`, both or neither. @req UI-194 */
static bool read_sun(const luminode_doc_t *document, uint16_t sun, theme_server_t *view)
{
    uint16_t rise = THEME_NO_MINUTE, set = THEME_NO_MINUTE;
    for (uint16_t member = luminode_type(document, sun) == LUMIN_OBJECT ? luminode_first(document, sun) : 0; member;
         member = luminode_next(document, member)) {
        unsigned length;
        const char *key = luminode_key_span(document, member, &length);
        char clock_text[8];
        uint16_t *slot = key_is(key, length, "rise") ? &rise : key_is(key, length, "set") ? &set : NULL;
        if (!slot || luminode_str_copy(document, member, clock_text, sizeof clock_text) < 0 || !theme_minutes_read(clock_text, slot))
            return false;
    }
    if (rise == THEME_NO_MINUTE || set == THEME_NO_MINUTE) return false;
    view->sunrise = rise;
    view->sunset = set;
    return true;
}

/* One member of the message into `message`, or its refusal. */
static void read_member(const luminode_doc_t *document, uint16_t member, theme_message_t *message, refusals_t *refusals)
{
    unsigned length;
    const char *key = luminode_key_span(document, member, &length);
    char word[8];
    if (!key) return;
    if (key_is(key, length, "seed")) {
        message->has_seed = hex_at(document, member, &message->seed);
        if (!message->has_seed) refuse_key(refusals, key, length, "not #rrggbb");
    } else if (key_is(key, length, "mode")) {
        message->view.has_mode = luminode_str_copy(document, member, word, sizeof word) >= 0
                              && lumilang_theme_mode_from(word, &message->view.mode);
        if (!message->view.has_mode) refuse_key(refusals, key, length, "not dark, light or night");
    } else if (key_is(key, length, "colors") && luminode_type(document, member) == LUMIN_OBJECT) {
        message->given_count = take_colors(document, member, message->given, refusals);
    } else if (key_is(key, length, "sun")) {
        if (!read_sun(document, member, &message->view)) refuse_key(refusals, key, length, "not {rise, set} as HH:MM");
    } else {
        refuse_key(refusals, key, length, "not seed, mode or colors");   /* the words lumilang-theme's checker says too */
    }
}

/* The message's members into `message`; a key it lacks is left as the caller set it. */
static void read_theme(const luminode_doc_t *document, theme_message_t *message, refusals_t *refusals)
{
    uint16_t root = luminode_root(document);
    for (uint16_t member = root ? luminode_first(document, root) : 0; member; member = luminode_next(document, member))
        read_member(document, member, message, refusals);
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

/* The panel's own theme, as lumilang_theme_init() and the glass left it before anything else moved it.
 * @req UI-61 @lumilang-cap theme */
static struct { bool have; char direction[THEME_LOOK_MAX]; uint32_t seed; lumilang_mode_t mode; } s_own;

/* The last server message, kept so a later switch of mode wears its seed and, where they fit, its colours (heap). */
static struct { bool has_seed; uint32_t seed; theme_server_t view; lumilang_theme_given_t *given; int given_count; } s_server = {
    .view = {.sunrise = THEME_NO_MINUTE, .sunset = THEME_NO_MINUTE}};

/* The person's choice and the local minute, as panel_theme.c last gave them. @req UI-194 */
static theme_choice_t s_choice = {.look = "", .mode = THEME_BY_SERVER, .dark_from = 22 * 60, .light_from = 7 * 60};
static uint16_t s_minute = THEME_NO_MINUTE;

/* E-paper is white paper and black ink: no dark, stored or served. @req UI-97 */
static bool s_paper;

static void own_capture(void)
{
    if (s_own.have) return;
    const lumilang_theme_cfg_t *config = lumilang_theme_cfg();
    s_own.have = true;
    snprintf(s_own.direction, sizeof s_own.direction, "%s", config->direction);
    s_own.seed = config->seed;
    s_own.mode = config->mode;
}

void lumilang_theme_for_paper(const char *palette)
{
    const lumilang_theme_cfg_t *tc = lumilang_theme_cfg();
    s_paper = true;
    lumilang_theme_set(tc->direction, tc->seed, LUMILANG_MODE_LIGHT, palette ? LUMILANG_DISPLAY_PALETTE : LUMILANG_DISPLAY_MONO,
                    palette ? palette : tc->palette);
}

static lumilang_mode_t mode_now(void)
{
    own_capture();
    if (s_paper) return LUMILANG_MODE_LIGHT;
    return theme_choice_mode(&s_choice, &s_server.view, s_minute, s_own.mode, lumilang_theme_cfg()->mode);
}

typedef struct { lumilang_theme_walk_t walked[LUMILANG_THEME_MAX]; int walked_count; bool rebuilt; const char *ignored; } theme_outcome_t;

/* The chosen look in the mode the choice shows now, over the server's seed and its colours where they fit; false when
 * the derivation refused and the glass keeps what was last derived. @req UI-194 @req UI-61 */
static bool theme_wear(theme_outcome_t *outcome)
{
    lumilang_mode_t mode = mode_now();
    const lumilang_theme_cfg_t *config = lumilang_theme_cfg();
    lumilang_display_t display = config->display;
    char palette[sizeof config->palette];
    snprintf(palette, sizeof palette, "%s", config->palette);
    bool fit = theme_server_colours_fit(&s_server.view, mode);
    uint32_t seed = s_server.has_seed ? s_server.seed : s_choice.look[0] ? LUMILANG_SEED_DEFAULT : s_own.seed;
    const char *look = s_choice.look[0] ? s_choice.look : s_own.direction;

    uint32_t old[LUMILANG_THEME_MAX], now[LUMILANG_THEME_MAX];
    int count = lumilang_theme_count();
    for (int i = 0; i < count; i++) old[i] = lumilang_theme_rgb_at(i);
    if (strcmp(config->direction, look) && !lumilang_theme_set(look, seed, mode, display, palette)) {
        ESP_LOGW(TAG, "the look %s is not one this image derives (%s), the panel's own instead", look, lumilang_theme_error());
        if (!s_server.has_seed) seed = s_own.seed;
        lumilang_theme_set(s_own.direction, seed, mode, display, palette);
    }
    outcome->walked_count = lumilang_theme_give(seed, mode, fit ? s_server.given : NULL, fit ? s_server.given_count : 0, outcome->walked);
    for (int i = 0; i < count; i++) now[i] = lumilang_theme_rgb_at(i);
    outcome->rebuilt = lumilang_retheme(old, now, count);
    outcome->ignored = !fit ? lumilang_theme_mode_name(s_server.view.mode)
                  : !s_server.given_count ? NULL
                  : mode == LUMILANG_MODE_NIGHT ? "night"
                  : display != LUMILANG_DISPLAY_COLOUR ? lumilang_theme_display_name(display) : NULL;
    return outcome->walked_count >= 0;
}

bool lumilang_theme_view(plug_doc_t *msg, char *report, size_t cap)
{
    own_capture();
    theme_message_t message = {.view = {.sunrise = THEME_NO_MINUTE, .sunset = THEME_NO_MINUTE}};
    refusals_t refusals = {.n = 0};
    uint64_t fp;
    size_t len;
    luminode_doc_t *d = msg ? plug_doc_unwrap(msg, &fp, &len) : NULL;
    if (d) read_theme(d, &message, &refusals);
    luminode_free(d);

    size_t given_bytes = sizeof message.given[0] * (size_t) message.given_count;
    free(s_server.given);
    s_server.has_seed = message.has_seed;
    s_server.seed = message.seed;
    s_server.view = message.view;
    s_server.given_count = 0;
    s_server.given = given_bytes ? malloc(given_bytes) : NULL;
    if (s_server.given) {
        memcpy(s_server.given, message.given, given_bytes);
        s_server.given_count = message.given_count;
    } else if (given_bytes) {
        refuse_key(&refusals, "colors", 6, "no memory");
    }

    out_t o = {report, cap};
    theme_outcome_t outcome;
    if (!theme_wear(&outcome)) {
        emit(&o, "{\"theme\":\"%s\",\"error\":\"%s\"}", lumilang_theme_id(), lumilang_theme_error());
        return true;
    }
    write_report(&o, outcome.walked, outcome.walked_count, &refusals, outcome.ignored, outcome.rebuilt);
    return true;
}

const theme_server_t *plug_view_theme_server(void)
{
    return &s_server.view;
}

const theme_choice_t *plug_view_theme_choice(void)
{
    return &s_choice;
}

void plug_view_theme_choose(const theme_choice_t *choice)
{
    s_choice = *choice;
    theme_outcome_t outcome;
    if (!theme_wear(&outcome)) ESP_LOGW(TAG, "the chosen theme did not derive (%s)", lumilang_theme_error());
}

void plug_view_theme_minute(uint16_t minute)
{
    s_minute = minute;
    if (mode_now() == lumilang_theme_cfg()->mode) return;
    theme_outcome_t outcome;
    if (!theme_wear(&outcome)) ESP_LOGW(TAG, "the mode switch did not derive (%s)", lumilang_theme_error());
}
