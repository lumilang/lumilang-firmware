/* @req PLG-20
 * @req PLG-21
 *
 * The calculator, on this machine, in milliseconds.
 *
 *     python3 plugin/host/harness.py test calculator
 *
 * Every check below runs the real plugin through the real plugin runtime:
 * plug_open() opens it, plug_dispatch() delivers the verbs its own document
 * emits, and what is asserted is the state document it hands back to the
 * renderer - the same string a panel binds `{"$": "readout"}` to. Nothing is
 * called directly; there is nothing to call, because a plugin's whole surface
 * is five function pointers and this drives all of them.
 *
 * What this cannot see is the screen. Whether "42" is legible, whether the
 * keypad's targets are 7 mm, whether the readout fits its box - that is
 * tier 2, and `harness.py render calculator` answers it.
 */
#include <string.h>

#include "fakes.h"
#include "hostplug.h"

/* Which calculator is under test. The checks below never name an entry
 * point, so they are equally a description of the native plugin and of the
 * WebAssembly module that replaces it - and running the same file against
 * both is what "indistinguishable" is allowed to mean. plugin/plugins/
 * calculator-wasm includes this source with CALC_ID set to its own id. */
#ifndef CALC_ID
#define CALC_ID "calculator"
#endif

static void readout(const char *want, const char *what)
{
    hp_eq_str(hp_state_str("readout"), want, what);
}

static void keys(const char *const *verbs, int n)
{
    for (int i = 0; i < n; i++) {
        hp_emit(verbs[i]);
    }
}

static void opening(void)
{
    const plug_entry_t *app = hp_home();
    hp_check(app != NULL, "the set has an app to open");
    hp_eq_str(hp_active_id(), CALC_ID, "and it is the calculator");
    hp_check(hp_doc() != NULL && strstr(hp_doc(), "\"lumilang\"") != NULL,
             "its view is a LumiLang document, embedded in the image rather than "
             "built at runtime");
    hp_check(strstr(hp_doc(), "calc_readout") != NULL
             && strstr(hp_doc(), "\"{readout}\"") != NULL,
             "and the display is a binding rather than a literal, so the "
             "keypad is drawn once and only the number changes");

    /* The first render carries no state: plug.c enters an app and renders it
     * before the app has said anything. A binding with nothing behind it is
     * an empty readout, which reads as a broken panel - and is the whole
     * reason this plugin has a tick(). */
    hp_check(hp_state() == NULL,
             "opening an app renders it with no state at all");
    hp_tick();
    readout("0", "and one tick later the zero is on the glass");
}

static void arithmetic(void)
{
    static const char *sum[] = {"d.1", "d.2", "op.+", "d.3", "d.0", "eq"};
    keys(sum, 6);
    readout("42", "12 + 30");

    static const char *chain[] = {"clear", "d.2", "op.+", "d.3", "op.+", "d.4", "eq"};
    keys(chain, 7);
    readout("9", "2 + 3 + 4 settles the first addition before holding the "
                 "second");

    static const char *mul[] = {"clear", "d.6", "op.*", "d.7", "eq"};
    keys(mul, 5);
    readout("42", "6 * 7");

    static const char *div[] = {"clear", "d.9", "op./", "d.2", "eq"};
    keys(div, 5);
    readout("4", "9 / 2 truncates, because the arithmetic here is integer and "
                 "says so");

    static const char *sub[] = {"clear", "d.5", "op.-", "d.8", "eq"};
    keys(sub, 5);
    readout("-3", "5 - 8 goes negative rather than wrapping");
}

static void refusing(void)
{
    static const char *bad[] = {"clear", "d.7", "op./", "d.0", "eq"};
    keys(bad, 5);
    readout("cannot divide by 0",
            "dividing by zero is refused on the panel, not crashed - PLG-16's "
            "one reachable failure in this plugin");

    /* A calculator that has to be told twice that you are finished being
     * wrong is a calculator nobody uses. */
    hp_emit("d.5");
    readout("5", "and the next key clears the error rather than needing "
                 "`clear` first");
}

static void bounds(void)
{
    hp_emit("clear");
    for (int i = 0; i < 12; i++) {
        hp_emit("d.1");
    }
    hp_eq_int((long) strlen(hp_state_str("readout")), 8,
              "the readout stops at the eight digits it has room for, whatever "
              "digit is being pressed");

    hp_emit("clear");
    for (int i = 0; i < 12; i++) {
        hp_emit("d.9");
    }
    hp_eq_str(hp_state_str("readout"), "99999999",
              "and the last value it will hold is all nines");
}

static void redrawing(void)
{
    hp_emit("clear");
    hp_render_reset();
    hp_emit("d.4");
    hp_emit("d.2");
    hp_eq_int(hp_render_count(), 2,
              "each key asks for exactly one redraw - a plugin that redraws "
              "twice per tap is a panel that flickers");

    hp_render_reset();
    hp_emit("nonsense");
    hp_eq_int(hp_render_count(), 0,
              "and a verb this document never emits changes nothing");
}

static void going_home(void)
{
    /* `home` is not this plugin's to interpret. It calls plug_home() and the
     * core decides where home is (PLG-9); what the plugin is responsible for
     * is not deciding. */
    hp_emit("clear");
    hp_emit("d.7");
    readout("7", "a number is on the readout");
    hp_render_reset();
    hp_emit("home");
    hp_eq_int(hp_render_count(), 1,
              "the home verb hands the screen back to the core, which "
              "re-enters an app");
    hp_check(hp_state() == NULL,
             "and the core re-enters it with no state, exactly as it did at "
             "boot - the plugin does not get to keep the screen it had");

    /* stop() is not reachable in a one-app set: plug.c only tears an app down
     * when a different one takes the screen. Whether the calculator forgets
     * its number when it is closed is a two-app question, and belongs in a
     * test of a set that has two. */
}

int main(void)
{
    fake_reset_all();
    hp_boot();
    opening();
    arithmetic();
    refusing();
    bounds();
    redrawing();
    going_home();
    return hp_done(CALC_ID);
}
