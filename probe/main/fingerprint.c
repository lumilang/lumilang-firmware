/* @req HW-34 @req HW-96 @req WEB-40
 * `fingerprint [silicon|pins|decay|race|i2c [pairs=S/C,...]|all|collect [order=down]]`: one record v4 line
 * (FINGERPRINT.md §1). pins adds the inventory; decay (the quick sweep, ~0.3 s, then the pin race, ~0.2 s), race (the
 * race alone, where the decay may not run) and i2c (the pairs given, else the board files' and the corpus's) add
 * theirs on top. collect puts the full sweep (~7 s) in the record and runs the
 * quick one beside it, both as fpscan lines. The slow sections stay in every later record of the session. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bfp_esp.h"
#include "board_io.h"
#include "panel_map.h"
#include "probe.h"

typedef enum { LUMIP_SILICON, LUMIP_PINS, LUMIP_DECAY, LUMIP_I2C, LUMIP_ALL, LUMIP_COLLECT, LUMIP_RACE } lumip_level_t;

/* The session's decay and i2c sections; heap, made on first use. The raw values live once, in s_session_obs. */
static bfp_record_t *s_session;
static bfp_decay_obs_t *s_session_obs;
static board_fingerprint_race_t *s_session_race;

typedef struct {
    bfp_decay_obs_t obs[BFP_GPIO_LIMIT];
    int n;
} decay_acc_t;

static void on_decay_pin(void *ctx, const bfp_decay_obs_t *o)
{
    decay_acc_t *a = ctx;
    if (a->n < BFP_GPIO_LIMIT) {
        a->obs[a->n++] = *o;
    }
}

/* One sweep: with `store` its classes and raw values go into `r`, judged against this run's own medians; without, it
 * runs for the fpscan lines alone. The quick sweep leaves out the pins the inventory found held: their class follows from the pin class. */
/* What a sweep takes (the quick one and the race leave out held pins; FINGERPRINT.md §1.3's decayEligible). */
static bool swept(char cls, bool quick)
{
    return cls && cls != 'R' && cls != 'B' && cls != 'O' && !(quick && (cls == 'H' || cls == 'L'));
}

static bool run_sweep(bfp_record_t *r, bool store, bool quick, bool down, int sid)
{
    decay_acc_t *a = calloc(1, sizeof(*a));
    const char **state = calloc(49, sizeof(*state));
    if (!a || !state) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"fingerprint: no memory for the decay sweep\"}");
        free(a);
        free(state);
        return false;
    }
    for (int g = 0; g < 49 && g < BFP_GPIO_LIMIT; g++) {
        char c = r->pins[g].cls;
        state[g] = swept(c, quick) ? probe_pin_word(c) : NULL;
    }
    bfp_decay_scan_t scan = {0};
    probe_decay_opts_t o = {.only_gpio = -1, .descending = down, .on_pin = on_decay_pin, .ctx = a,
                            .quick = quick, .sid = sid, .scan = &scan};
    probe_pins_decay_sweep(state, &o);
    bool ok = store ? bfp_decay_classes(r, a->obs, a->n, &scan) : a->n >= BFP_DECAY_MIN_PINS;
    if (!ok) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"fingerprint: fewer than %d pins measured, no %s decay\"}",
                    BFP_DECAY_MIN_PINS, quick ? "quick" : "full");
    }
    free(a);
    free(state);
    return ok;
}

static int s_sid;   /* one per collect on this boot: the fpscan lines and the record that names them */

static bool panel_is_off(const char *section)
{
    if (probe_panel_is_up()) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"fingerprint: no %s while a panel is driven - run: panel off\"}", section);
        return false;
    }
    return true;
}

static void run_race(const bfp_record_t *record)
{
    uint64_t candidates = 0;
    for (int gpio = 0; gpio < BFP_GPIO_LIMIT; gpio++) {
        candidates |= (uint64_t) swept(record->pins[gpio].cls, true) << gpio;
    }
    probe_pins_race(candidates, s_session_race);
}

/* Step 3. decay is the quick sweep, for matching; collect runs the full one into the record, then the quick one beside it
 * for the fpscan lines (into the record only when the full one measured too few pins), on the same boot. The pin race
 * follows. */
static void collect_decay(bfp_record_t *r, bool full, bool down)
{
    if (!panel_is_off("decay")) {
        return;
    }
#if PROBE_QEMU
    /* QEMU never finishes the sweep (no answer in 400 s), and every later command would queue behind it. */
    probe_emitf("{\"t\":\"note\",\"msg\":\"fingerprint: no decay on a QEMU image\"}");
#else
    int sid = full ? ++s_sid : 0;
    bool have_full = full && run_sweep(r, true, false, down, sid);
    run_sweep(r, !have_full, true, down, sid);
#endif
    run_race(r);
}

typedef struct {
    int sda, scl;
} pair_t;

/* The idle gate: free or held high. */
static bool idles_high(const bfp_pin_t *pin)
{
    return pin->cls == 'F' || pin->cls == 'H';
}

static bool usable_pair(const bfp_record_t *r, int sda, int scl)
{
    if (sda < 0 || scl < 0 || sda == scl || sda >= BFP_GPIO_LIMIT || scl >= BFP_GPIO_LIMIT) {
        return false;
    }
    return idles_high(&r->pins[sda]) && idles_high(&r->pins[scl]);
}

#define PAIRS_LIMIT 32   /* the boot scan lists 19 */

/* The boot scan's safe touch pairs; which pairs a board uses is the server's to order (i2cscan). */
static int candidate_pairs(const bfp_record_t *record, pair_t *out, int most)
{
    int listed[PAIRS_LIMIT][2], usable = 0, count = probe_i2c_candidates(listed, most < PAIRS_LIMIT ? most : PAIRS_LIMIT);
    for (int pair_index = 0; pair_index < count; pair_index++) {
        if (usable_pair(record, listed[pair_index][0], listed[pair_index][1])) {
            out[usable++] = (pair_t) {listed[pair_index][0], listed[pair_index][1]};
        }
    }
    return usable;
}

/* @req HW-80 */
static bool scan_pair(bfp_record_t *record, pair_t pair, bool *answered)
{
    *answered = false;
    if (probe_pin_is_dangerous(pair.sda) || probe_pin_is_dangerous(pair.scl) || pair.sda == pair.scl) {
        probe_emitf("{\"t\":\"i2cscan\",\"sda\":%d,\"scl\":%d,\"outcome\":\"reserved\"}", pair.sda, pair.scl);
        return false;
    }
    probe_i2c_found_t found;
    probe_i2c_scan(pair.sda, pair.scl, NULL, &found);
    if (strcmp(found.outcome, "ok")) {
        return false;
    }
    int kept = found.count > BFP_I2C_ADDRS ? BFP_I2C_ADDRS : found.count;
    *answered = kept > 0;
    return kept == 0
           || bfp_add_i2c(record, pair.sda, pair.scl, found.address, (const char (*)[8]) found.identity, kept, false);
}

/* `pairs=S/C,S/C,...`, at most BFP_I2C_MAX; 0 without the word, -1 when it is malformed. */
static int given_pairs(const char *what, pair_t *out)
{
    const char *at = what ? strstr(what, "pairs=") : NULL;
    char list[96];
    size_t length = at ? strcspn(at + 6, " ") : 0;
    if (!at || length >= sizeof list) {
        return at ? -1 : 0;
    }
    snprintf(list, sizeof list, "%.*s", (int) length, at + 6);
    int count = 0;
    for (char *token = strtok(list, ","); token; token = strtok(NULL, ",")) {
        int sda, scl;
        char tail;
        if (count >= BFP_I2C_MAX || sscanf(token, "%d/%d%c", &sda, &scl, &tail) != 2 || sda < 0 || scl < 0
            || sda >= BFP_GPIO_LIMIT || scl >= BFP_GPIO_LIMIT) {
            return -1;
        }
        out[count++] = (pair_t) {sda, scl};
    }
    return count ? count : -1;
}

static void collect_i2c(bfp_record_t *record, const char *what)
{
    if (probe_panel_is_up() || probe_safe_mode()) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"fingerprint: no I2C scan while a panel is "
                    "driven or in safe mode\"}");
        return;
    }
    pair_t pair[PAIRS_LIMIT + BFP_I2C_MAX], empty[PAIRS_LIMIT + BFP_I2C_MAX];
    int count = given_pairs(what, pair), n_empty = 0, dropped = 0;
    if (count < 0) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"usage: fingerprint i2c pairs=S/C,S/C (at most %d)\"}", BFP_I2C_MAX);
        return;
    }
    if (count == 0) {
        count = candidate_pairs(record, pair, PAIRS_LIMIT);
    }
    record->have_i2c = true;
    for (int index = 0; index < count; index++) {
        bool answered = false;
        if (!scan_pair(record, pair[index], &answered)) {
            dropped += answered;
        } else if (!answered) {
            empty[n_empty++] = pair[index];
        }
    }
    for (int index = 0; index < n_empty; index++) {
        dropped += !bfp_add_i2c(record, empty[index].sda, empty[index].scl, NULL, NULL, 0, false);
    }
    if (dropped) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"fingerprint: %d scanned I2C pairs left out, "
                    "the record holds %d\"}", dropped, BFP_I2C_MAX);
    }
}

static bool level_of(const char *what, lumip_level_t *out)
{
    static const char *const NAME[] = {"silicon", "pins", "decay", "i2c", "all", "collect", "race"};
    if (!what || !*what) {
        *out = LUMIP_PINS;
        return true;
    }
    for (int level = 0; level <= LUMIP_RACE; level++) {
        size_t length = strlen(NAME[level]);
        if (!strncmp(what, NAME[level], length) && (!what[length] || ((level == LUMIP_COLLECT || level == LUMIP_I2C) && what[length] == ' '))) {
            *out = (lumip_level_t) level;
            return true;
        }
    }
    return false;
}

/* The decay group of a record, as one: the classes, the sweep that wrote them and its settings travel together. */
static void copy_decay(bfp_record_t *to, const bfp_record_t *from)
{
    memcpy(to->decay, from->decay, sizeof(to->decay));
    to->have_decay = from->have_decay;
    to->decay_scan = from->decay_scan;
}

/* This session's decay and i2c: collected now when asked for, else carried from earlier. */
static void session_sections(bfp_record_t *record, lumip_level_t level, const char *what)
{
    bool down = what && strstr(what, "order=down");
    if (level == LUMIP_DECAY || level == LUMIP_ALL || level == LUMIP_COLLECT) {
        collect_decay(record, level == LUMIP_COLLECT, down);
    }
    if (level == LUMIP_RACE && panel_is_off("race")) {
        run_race(record);
    }
    if (record->have_decay) {
        copy_decay(s_session, record);
    } else {   /* not asked for, or refused (a panel is driven): the session's own, if any */
        copy_decay(record, s_session);
    }
    if (level == LUMIP_I2C || level == LUMIP_ALL) {
        collect_i2c(record, level == LUMIP_I2C ? what : NULL);
    }
    if (record->have_i2c) {
        memcpy(s_session->i2c, record->i2c, sizeof(record->i2c));
        s_session->n_i2c = record->n_i2c;
        s_session->have_i2c = true;
    } else {
        memcpy(record->i2c, s_session->i2c, sizeof(record->i2c));
        record->n_i2c = s_session->n_i2c;
        record->have_i2c = s_session->have_i2c;
    }
}

/* The line, within the budget: the race is shed first, then I2C pairs last-first, and each says so. */
static void emit_record(bfp_record_t *r, char *line)
{
    int len = bfp_format(r, line, BFP_RECORD_MAX + 1), cut = 0;
    if (len < 0 && r->race) {
        r->race = NULL;
        len = bfp_format(r, line, BFP_RECORD_MAX + 1);
        probe_emitf("{\"t\":\"note\",\"msg\":\"fingerprint: the pin race left out to fit %d bytes\"}", BFP_RECORD_MAX);
    }
    while (len < 0 && r->n_i2c > 0) {
        r->n_i2c--;
        cut++;
        len = bfp_format(r, line, BFP_RECORD_MAX + 1);
    }
    if (len < 0) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"fingerprint: no record - over %d bytes, or the "
                    "chip or flash size unread\"}", BFP_RECORD_MAX);
        return;
    }
    if (cut) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"fingerprint: %d I2C pairs left out to fit %d "
                    "bytes\"}", cut, BFP_RECORD_MAX);
    }
    probe_emit_line(line);
}

void probe_fingerprint(const char *what)
{
    lumip_level_t lv;
    if (!level_of(what, &lv)) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"usage: fingerprint [silicon|pins|decay|race|i2c [pairs=S/C,...]|all|collect [order=down]]\"}");
        return;
    }
    bfp_record_t *r = malloc(sizeof(*r));
    char *line = malloc(BFP_RECORD_MAX + 1);
    if (!s_session) {
        s_session = calloc(1, sizeof(*s_session));
        s_session_obs = calloc(BFP_GPIO_LIMIT, sizeof(*s_session_obs));
        s_session_race = calloc(1, sizeof(*s_session_race));
    }
    if (r && line && s_session && s_session_obs && s_session_race) {
        bfp_esp_silicon(r, "probe");
        r->decay_obs = s_session_obs;
        r->race = s_session_race;
        r->con_u0 = probe_console_uart0_input_seen();
        r->con_usj = probe_console_usj_input_seen();
        if (lv >= LUMIP_PINS) {
            bfp_collect_pins(r, probe_pin_hal(), 0, probe_panel_is_up());
            session_sections(r, lv, what);
        }
        emit_record(r, line);
    } else {
        probe_emitf("{\"t\":\"err\",\"msg\":\"fingerprint: no memory for the record\"}");
    }
    free(line);
    free(r);
}
