/* @req DEV-28 - see device_info.h.
 * @req OTA-15
 */
#include "device_info.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

/* Controller names as the board files and the probe write them. */
static const struct {
    const char *prefix, *kind;
    int points;
} TOUCH[] = {
    {"GT911", "capacitive", 5}, {"GT1151", "capacitive", 5}, {"FT62", "capacitive", 2},
    {"FT63", "capacitive", 2},  {"FT3267", "capacitive", 2}, {"FT5", "capacitive", 5},
    {"CST8", "capacitive", 1},  {"CST3", "capacitive", 1},   {"XPT2046", "resistive", 1},
    {"NS2009", "resistive", 1}, {"TSC2007", "resistive", 1},
};

bool device_info_touch_kind(const char *ctrl, const char **kind, int *points)
{
    for (size_t i = 0; ctrl && i < sizeof(TOUCH) / sizeof(TOUCH[0]); i++) {
        if (!strncasecmp(ctrl, TOUCH[i].prefix, strlen(TOUCH[i].prefix))) {
            *kind = TOUCH[i].kind;
            *points = TOUCH[i].points;
            return true;
        }
    }
    return false;
}

typedef struct {
    char *out;
    size_t n, at;
    bool ok;
} w_t;

static void put(w_t *w, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void put(w_t *w, const char *fmt, ...)
{
    if (!w->ok) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    int k = vsnprintf(w->out + w->at, w->n - w->at, fmt, ap);
    va_end(ap);
    w->ok = k >= 0 && (size_t) k < w->n - w->at;
    w->at += w->ok ? (size_t) k : 0;
}

/* @req HW-198 */
static const char *backlight_word(const device_info_t *info)
{
    if (!info->bl_pin) {
        return "none";
    }
    return info->backlight_command ? "command" : info->bl_dim ? "pwm" : "switch";
}

/* A stored string as a JSON value: NVS holds whatever the probe or an older
 * image wrote, so a quote, a backslash or a control byte becomes '.', at most
 * 31 bytes (every such field's own limit). */
static void str(w_t *w, const char *key, const char *v)
{
    char safe[32];
    size_t i = 0;
    for (; v && v[i] && i + 1 < sizeof(safe); i++) {
        unsigned char c = (unsigned char) v[i];
        safe[i] = c < 0x20 || c > 0x7e || c == '"' || c == '\\' ? '.' : (char) c;
    }
    safe[i] = '\0';
    put(w, "%s\"%s\":\"%s\"", w->at && w->out[w->at - 1] != '{' ? "," : "", key, safe);
}

static void num(w_t *w, const char *key, long long v)
{
    put(w, "%s\"%s\":%lld", w->out[w->at - 1] != '{' ? "," : "", key, v);
}

static void flag(w_t *w, const char *key, bool v)
{
    put(w, "%s\"%s\":%s", w->out[w->at - 1] != '{' ? "," : "", key, v ? "true" : "false");
}

static bool set(const char *s) { return s && s[0]; }

static void chip(w_t *w, const device_info_t *d)
{
    put(w, ",\"chip\":{");
    str(w, "target", d->target);
    num(w, "rev", d->rev);
    num(w, "cores", d->cores);
    num(w, "mhz", d->mhz);
    str(w, "idf", d->idf);
    put(w, "},\"mem\":{");
    num(w, "flash_kb", d->flash_kb);
    num(w, "psram_kb", d->psram_kb);
    str(w, "psram", d->psram ? d->psram : "none");
    if (d->flash_emb || d->psram_emb) {
        str(w, "emb", d->flash_emb && d->psram_emb ? "flash,psram" : d->flash_emb ? "flash" : "psram");
    }
    num(w, "pool_kb", d->pool_kb);
    put(w, "}");
}

/* @req HW-70. Said only where a rotation is up: the degrees, the path in use, the choice stored and the choices offered. */
static void rotation_fields(w_t *writer, const device_info_t *info)
{
    if (!set(info->rotate_by)) {
        return;
    }
    num(writer, "rotation", info->rotation);
    str(writer, "rotate_by", info->rotate_by);
    if (set(info->rotate_set)) {
        str(writer, "rotate_set", info->rotate_set);
    }
    if (set(info->rotate_why)) {
        str(writer, "rotate_why", info->rotate_why);
    }
    if (info->rotate_modes[0]) {
        str(writer, "rotate_modes", info->rotate_modes);
    }
}

/* @req HW-95. How a tall pixel is corrected as the flush runs it, and why not as the line asked. */
static void pixel_fields(w_t *writer, const device_info_t *info)
{
    if (set(info->dsi_copy)) {
        str(writer, "dsicopy", info->dsi_copy);
    }
    if (set(info->pixel_by)) {
        str(writer, "pxby", info->pixel_by);
        if (set(info->pixel_why)) {
            str(writer, "pxby_why", info->pixel_why);
        }
    }
}

/* An e-paper's partial count and its bring-up check, when it has one. @req HW-133 */
static void epd_fields(w_t *writer, const device_info_t *info)
{
    if (!info->epd) {
        return;
    }
    num(writer, "partials", info->epd_partials);
    if (info->epd_check && info->epd_check[0]) {
        put(writer, ",\"check\":%s", info->epd_check);
    }
}

/* Only what this board states: a zero size or an absent guard is left out. */

static void glass(w_t *w, const device_info_t *d)
{
    put(w, ",\"display\":{");
    str(w, "ctrl", d->ctrl);
    str(w, "bus", d->bus);
    num(w, "w", d->w);
    num(w, "h", d->h);
    str(w, "render", d->render);
    str(w, "wire", d->wire);
    num(w, "bits", d->bits);
    /* Only what is set: a panel that swaps nothing says nothing about it. */
    static const char *const FLAG[] = {"bgr", "swap", "invert", "swap_xy", "mirror_x", "mirror_y"};
    const bool on[] = {d->bgr, d->swap_bytes, d->invert, d->swap_xy, d->mirror_x, d->mirror_y};
    for (size_t i = 0; i < sizeof(FLAG) / sizeof(FLAG[0]); i++) {
        if (on[i]) {
            flag(w, FLAG[i], true);
        }
    }
    rotation_fields(w, d);
    if (d->w_mm > 0 && d->h_mm > 0) {
        num(w, "w_mm", d->w_mm);
        num(w, "h_mm", d->h_mm);
    }
    if (d->diag_mm > 0) {
        num(w, "diag_mm", d->diag_mm);
    }
    num(w, "dpi", d->dpi);
    num(w, "pxa", d->pixel_aspect ? d->pixel_aspect : 1000);
    pixel_fields(w, d);
    str(w, "shape", d->shape);
    if (d->inset > 0) {
        num(w, "inset", d->inset);
    }
    str(w, "refresh", d->epd ? "epd" : "instant");
    epd_fields(w, d);
    str(w, "buf", d->buf);
    num(w, "bufs", d->bufs);
    if (d->buf_lines > 0) {
        num(w, "lines", d->buf_lines);
    }
    str(w, "buf_mem", d->buf_mem);
    if (d->pclk_hz > 0) {
        num(w, "pclk", d->pclk_hz);
    }
    if (d->bus && !strcmp(d->bus, "rgb")) {
        num(w, "bb", d->rgb_bb);
        if (d->rgb_rst) {
            flag(w, "rgbrst", true);
        }
    }
    put(w, "}");
}

bool device_info_json(const device_info_t *d, char *out, size_t n)
{
    if (out && n) {
        out[0] = '\0';
    }
    if (!d || !out || n < 2) {
        return false;
    }
    w_t w = {out, n, 0, true};
    put(&w, "{\"v\":1");
    if (set(d->board)) {
        str(&w, "board", d->board);
    }
    str(&w, "cfg", d->cfg);
    chip(&w, d);
    glass(&w, d);
    const char *kind = NULL;
    int points = 0;
    if (set(d->tctrl) || d->touch) {
        put(&w, ",\"touch\":{");
        str(&w, "ctrl", set(d->tctrl) ? d->tctrl : "unknown");
        if (device_info_touch_kind(d->tctrl, &kind, &points)) {
            str(&w, "kind", kind);
            num(&w, "points", points);
        }
        put(&w, "}");
    }
    str(&w, "backlight", backlight_word(d));
    if (set(d->loader)) {
        str(&w, "loader", d->loader);
        str(&w, "loader_version", d->loader_version);
    }
    put(&w, "}");
    if (!w.ok) {
        out[0] = '\0';
    }
    return w.ok;
}
