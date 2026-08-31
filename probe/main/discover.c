/*
 * Working out a board that is in no board file.
 *
 * The arithmetic is why this needs a corpus at all. Choosing an ordered
 * 16-pin data bus from the ~30 usable GPIOs on an S3 is about 3e21
 * possibilities, and adding WR/RD/DC takes it past 6e24 - not slow, but
 * impossible. The 152 pin maps harvested from other projects turn that into a
 * list you can walk in a couple of minutes.
 *
 * Measurement then orders that list. It does not decide it: a panel's data
 * inputs are high-impedance, so a wired data pin does not have to look
 * different from a floating one. On the boards measured so far it does - real
 * data lines came back loaded rather than free - so loading is treated as
 * evidence for a candidate and never as proof, and a pin the chip reserves is
 * the one thing that rules a candidate out outright.
 *
 * The panel is the judge. Everything above only decides what order to ask it
 * in.
 */
/* @req HW-4 begin */
#include <string.h>

#include "board_profiles.h"
#include "probe.h"

#define TRY_LIMIT 6

static bool measured_loaded(const char *state)
{
    /* Anything that is not following our internal pull is connected to
     * something. Which is what a pin wired to a panel looks like. */
    return strcmp(state, "free") != 0 && strcmp(state, "reserved") != 0
        && strcmp(state, "unusable") != 0;
}

void probe_discover(void)
{
    if (PROBE_CANDIDATE_COUNT == 0) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"no candidate pin maps compiled in\"}");
        return;
    }
    probe_panel_down();

    /* 1 - measure every pin once, so 152 candidates cost one sweep. */
    probe_emitf("{\"t\":\"stage\",\"name\":\"inventory\",\"doing\":\"measuring every "
                "usable pin once, so the whole corpus can be scored against it\"}");
    /* Pins already accounted for by something we have positively identified.
     * A live I2C device on a pin is proof no panel signal shares it - the
     * strongest elimination available, and it costs nothing because the scan
     * already ran. */
    uint64_t spoken_for = 0;
    int bus_sda, bus_scl;
    if (probe_last_i2c_bus(&bus_sda, &bus_scl)) {
        spoken_for |= (1ULL << bus_sda) | (1ULL << bus_scl);
        probe_emitf("{\"t\":\"note\",\"msg\":\"a device answered on this bus, so "
                    "no panel signal can share those pins - excluding them\","
                    "\"sda\":%d,\"scl\":%d}", bus_sda, bus_scl);
    }

    /* Things only a person can see, and each one accounts for pins that would
     * otherwise look like panel wiring. Cheap to answer, and no instrument
     * here can establish any of them. */
    static const probe_option_t YN[] = {{"yes", "Yes"}, {"no", "No"}, {"skip", "Not sure"}};
    int sd = probe_ask("board.sd", "Does the board have a microSD card slot?",
                       PROBE_UI_BUTTONS, YN, 3, 60000);
    if (sd == 0) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"an SD slot accounts for about four "
                    "loaded pins that are not the panel - they will not be "
                    "excluded, because their identity is unknown, but they "
                    "explain loading that would otherwise score for a "
                    "candidate\"}");
    }

    const char *state[49];
    int loaded = 0, freep = 0;
    for (int p = 0; p < 49; p++) {
        state[p] = probe_pin_observe(p, NULL);
        if (!strcmp(state[p], "free")) {
            freep++;
        } else if (measured_loaded(state[p])) {
            loaded++;
        }
    }
    probe_emitf("{\"t\":\"inventory\",\"loaded\":%d,\"free\":%d,\"note\":\"loaded "
                "means something is holding or damping the pin. A panel's inputs "
                "are high-impedance, so this ranks candidates - it does not "
                "decide them.\"}", loaded, freep);

    /* 2 - score. A candidate needing a pin the chip reserves is impossible;
     *     everything else is a matter of degree. */
    int score[PROBE_CANDIDATE_COUNT];
    for (size_t i = 0; i < PROBE_CANDIDATE_COUNT; i++) {
        const probe_candidate_t *c = &PROBE_CANDIDATES[i];
        int s = 0;
        bool impossible = false;
        for (int k = 0; k < 7 && !impossible; k++) {
            int pin = c->sig[k];
            if (pin < 0 || pin > 48) {
                continue;
            }
            if (probe_pin_is_dangerous(pin) || (spoken_for >> pin & 1ULL)) {
                impossible = true;
            } else if (measured_loaded(state[pin])) {
                s += 2;
            }
        }
        for (int k = 0; k < c->data_width && !impossible; k++) {
            int pin = c->data[k];
            if (pin < 0 || pin > 48) {
                continue;
            }
            if (probe_pin_is_dangerous(pin) || (spoken_for >> pin & 1ULL)) {
                impossible = true;
            } else if (!strcmp(state[pin], "held_low")) {
                /* A data line has to swing. One tied hard to ground cannot be
                 * one - unlike CS or RST, which are legitimately strapped low
                 * and are checked in the loop above without this rule. */
                impossible = true;
            } else if (measured_loaded(state[pin])) {
                s += 1;
            }
        }
        /* Only buses this build can actually drive are worth offering. */
        if (c->bus != BUS_I80) {
            impossible = true;
        }
        score[i] = impossible ? -1 : s;
    }

    /* 3 - present the shortlist before driving anything. */
    probe_emitf("{\"t\":\"stage\",\"name\":\"shortlist\",\"doing\":\"ranking %d "
                "candidate pin maps by how well each agrees with the "
                "measurements\"}", (int) PROBE_CANDIDATE_COUNT);
    int order[TRY_LIMIT];
    int n = 0;
    for (int slot = 0; slot < TRY_LIMIT; slot++) {
        int best = -1;
        for (size_t i = 0; i < PROBE_CANDIDATE_COUNT; i++) {
            bool taken = false;
            for (int j = 0; j < n; j++) {
                taken |= (order[j] == (int) i);
            }
            if (!taken && score[i] >= 0 && (best < 0 || score[i] > score[best])) {
                best = (int) i;
            }
        }
        if (best < 0) {
            break;
        }
        order[n++] = best;
        const probe_candidate_t *c = &PROBE_CANDIDATES[best];
        probe_emitf("{\"t\":\"candidate\",\"rank\":%d,\"id\":\"%s\","
                    "\"controller\":\"%s\",\"bus\":\"i80-%d\",\"score\":%d,"
                    "\"also_known_as\":\"%s\"}",
                    n, c->id, c->controller, c->data_width, score[best], c->aliases);
    }
    if (n == 0) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"every candidate needs a pin this chip "
                    "reserves, so none of them can be this board. That is a real "
                    "answer: this wiring is not in the corpus.\"}");
        return;
    }

    /* 4 - the panel decides. */
    static const probe_option_t GO[] = {
        {"go",   "Try them, in order"},
        {"stop", "Not now"},
    };
    if (probe_ask("discover.go",
                  "Ready to try these pin maps. Each one drives real pins - "
                  "candidates needing a reserved pin were already discarded",
                  PROBE_UI_BUTTONS, GO, 2, 120000) != 0) {
        return;
    }

    static const probe_option_t SAW[] = {
        {"bars",    "Coloured bars"},
        {"colours", "Colours, but not bars"},
        {"nothing", "Nothing at all"},
        {"stop",    "Stop trying"},
    };
    for (int i = 0; i < n; i++) {
        const probe_candidate_t *c = &PROBE_CANDIDATES[order[i]];
        probe_emitf("{\"t\":\"trying\",\"rank\":%d,\"of\":%d,\"id\":\"%s\","
                    "\"controller\":\"%s\"}", i + 1, n, c->id, c->controller);
        if (!probe_panel_up_candidate(c) || !probe_bars()) {
            probe_emitf("{\"t\":\"note\",\"msg\":\"this map would not initialise - "
                        "moving on\",\"id\":\"%s\"}", c->id);
            continue;
        }
        int saw = probe_ask("discover.saw", "Anything on the panel?",
                            PROBE_UI_BUTTONS, SAW, 4, 120000);
        if (saw == 3 || saw < 0) {
            probe_panel_down();
            return;
        }
        if (saw == 2) {
            probe_panel_down();
            continue;
        }
        /* Bars, or colour without structure. Either way pixels are landing,
         * which is the thing 6e24 possibilities were hiding. */
        probe_emitf("{\"t\":\"verdict\",\"found\":\"%s\",\"controller\":\"%s\","
                    "\"exact\":%s,\"note\":\"%s\"}",
                    c->id, c->controller, saw == 0 ? "true" : "false",
                    saw == 0 ? "pixels land and the data lines are in the right "
                               "order - this pin map is the board"
                             : "pixels land, so the pin set, WR and DC are right "
                               "and only the data line order is wrong - a "
                               "cosmetic error, not a wiring one");
        probe_emitf("{\"t\":\"boardfile\",\"id\":\"%s\",\"controller\":\"%s\","
                    "\"bus\":\"i80\",\"also_known_as\":\"%s\",\"wr\":%d,\"rd\":%d,"
                    "\"dc\":%d,\"cs\":%d,\"rst\":%d,\"backlight\":%d}",
                    c->id, c->controller, c->aliases,
                    c->sig[0], c->sig[1], c->sig[2], c->sig[3], c->sig[4], c->sig[5]);
        return;
    }
    probe_emitf("{\"t\":\"done\",\"note\":\"none of the shortlist lit the panel. The "
                "pin set may still be right with WR or DC wrong - try: pins wr, "
                "and pins dc\"}");
}
/* @req end */
