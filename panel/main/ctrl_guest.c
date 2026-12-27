/* @req SEC-29 */
#include "ctrl_guest.h"

#if PANEL_HAND_PRESS
#include <stdatomic.h>
#include <string.h>

#include "ctrl_stroke.h"
#include "esp_log.h"
#include "lumilang.h"
#include "panel.h"

/* --- what lies over an app
 *
 * The plugin that lets an agent in has the linker (its CMakeLists.txt) lead every call of the engine's layer functions through here, so no layer is
 * opened past this file, whoever opens it. */

/* Layers that show something and ask nothing. Any other, a new one included, closes the guest out while it is up. */
static const char *const SHOWS_ONLY[] = { "sys_nav", "sys_gesture", "sys_console", "sys_fps" };
#define COVERS 8
static const char *s_cover[COVERS];   /* the others that are up */
static bool s_cover_lost;             /* more than that: covered until the restart */

static void layer_note(const char *name, bool up)
{
    int free_slot = -1;
    for (size_t index = 0; index < sizeof SHOWS_ONLY / sizeof SHOWS_ONLY[0]; index++) {
        if (name && !strcmp(name, SHOWS_ONLY[index])) return;
    }
    for (int slot = 0; slot < COVERS; slot++) {
        if (!s_cover[slot]) {
            free_slot = slot;
        } else if (name && !strcmp(name, s_cover[slot])) {
            s_cover[slot] = up ? name : NULL;
            return;
        }
    }
    if (up && free_slot >= 0) s_cover[free_slot] = name ? name : "";
    else if (up) s_cover_lost = true;
}

static bool covered(void)
{
    for (int slot = 0; slot < COVERS; slot++) {
        if (s_cover[slot]) return true;
    }
    return s_cover_lost;
}

lumilang_err_t __real_lumilang_layer_load(const char *name, const char *document, const char *state, lumilang_report_t *report);
lumilang_err_t __real_lumilang_overlay_load(const char *label, const char *document, const char *state, lumilang_report_t *report);
void __real_lumilang_layer_close(const char *name);
void __real_lumilang_overlay_close(void);

/* A refused document leaves its layer empty; a call the engine did not take leaves it as it was. */
static lumilang_err_t layer_loaded(const char *name, lumilang_err_t result)
{
    if (result != LUMILANG_ERR_INVALID_ARG) layer_note(name, result == LUMILANG_OK);
    return result;
}

lumilang_err_t __wrap_lumilang_layer_load(const char *name, const char *document, const char *state, lumilang_report_t *report)
{
    return layer_loaded(name, __real_lumilang_layer_load(name, document, state, report));
}

lumilang_err_t __wrap_lumilang_overlay_load(const char *label, const char *document, const char *state, lumilang_report_t *report)
{
    return layer_loaded("sys_overlay", __real_lumilang_overlay_load(label, document, state, report));
}

void __wrap_lumilang_layer_close(const char *name)
{
    __real_lumilang_layer_close(name);
    layer_note(name, false);
}

void __wrap_lumilang_overlay_close(void)
{
    __real_lumilang_overlay_close();
    layer_note("sys_overlay", false);
}

/* --- the rule */

static const plug_entry_t *s_app;     /* whose agent screen it is */
static atomic_bool s_screen, s_open;

void ctrl_guest_screen(bool up)
{
    if (up) s_app = plug_active();
    else atomic_store(&s_open, false);
    atomic_store(&s_screen, up);
}

bool ctrl_guest_may(void)
{
    return atomic_load(&s_screen) && s_app && plug_active() == s_app && plug_view_on_glass() && !lumilang_unloaded() &&
           !ui_settings_handed_off() && !covered();
}

bool ctrl_guest_open(void)
{
    return atomic_load(&s_open);
}

/* `word` as one of the space-parted `words`. */
static bool word_listed(const char *words, const char *word, size_t length)
{
    for (const char *at = words; length && (at = strstr(at, word)) != NULL; at++) {
        if ((at == words || at[-1] == ' ') && (at[length] == ' ' || !at[length])) return true;
    }
    return false;
}

ctrl_guest_word_t ctrl_guest_word(const char *line)
{
    char word[16];
    size_t length = strcspn(line, " ");
    if (length >= sizeof word) return CTRL_GUEST_UNKNOWN;
    memcpy(word, line, length);
    word[length] = '\0';
    if (word_listed("ALIVE DEBUG PLUGSTART PLUGSTOP", word, length)) return CTRL_GUEST_FREE;
    return word_listed("TREE TAP DOWN MOVE UP SWIPE SCROLL SCROLLTO INFO HEALTH MEM WAKE", word, length) ? CTRL_GUEST_SCREEN : CTRL_GUEST_UNKNOWN;
}

/* --- what a guest started */

static struct {
    bool kept;
    esp_log_level_t before;
} s_log;                              /* the feeding task's, as DEBUG is */
static uint64_t s_started;            /* bit n: g_plug_set[n]. UI task */
static atomic_uint s_ending;

void ctrl_guest_log(bool guest)
{
    if (guest && !s_log.kept) s_log.before = esp_log_get_default_level();
    s_log.kept = guest;
}

static void log_restore(void)
{
    if (s_log.kept) esp_log_level_set("*", s_log.before);
    s_log.kept = false;
}

static uint64_t plugin_bit(const plug_entry_t *plugin)
{
    size_t index = (size_t) (plugin - g_plug_set);
    return index < 64 && index < g_plug_count ? 1ULL << index : 0;
}

bool ctrl_guest_plugin(const plug_entry_t *plugin, bool start)
{
    return start ? plugin_bit(plugin) && !word_listed(g_plug_own, plugin->id, strlen(plugin->id)) : (s_started & plugin_bit(plugin)) != 0;
}

void ctrl_guest_ran(const plug_entry_t *plugin, bool start)
{
    s_started = start ? s_started | plugin_bit(plugin) : s_started & ~plugin_bit(plugin);
}

void ctrl_guest_end(unsigned started)
{
    if (started & GUEST_ENDS_LOG) log_restore();
    atomic_fetch_or(&s_ending, started);
}

void ctrl_guest_service(void)
{
    unsigned ending = atomic_exchange(&s_ending, 0);
    for (size_t index = 0; ending & GUEST_ENDS_PLUGINS && s_started && index < g_plug_count; index++) {
        if (s_started & plugin_bit(&g_plug_set[index])) plug_stop(&g_plug_set[index]);
    }
    if (ending & GUEST_ENDS_PLUGINS) s_started = 0;
    if (ending & GUEST_ENDS_INPUT && stroke_drop_guest()) lumilang_input_cancel();
    atomic_store(&s_open, ctrl_guest_may());
}
#endif
