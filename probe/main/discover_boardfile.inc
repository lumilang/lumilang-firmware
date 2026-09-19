#pragma once
#ifndef DISCOVER_AMALGAMATION
#error "discover_boardfile.inc is a part of the discover.c amalgamation, not a translation unit on its own"
#endif

/* ---- what a matched board file settles, and what it refuses ------------ */
/* @req HW-5 */

/*
 * Stage 3 matches the live touch bus against the board files and reports each
 * hit with `pins_known`. Until now nothing downstream used that: the file went
 * into the same ranking as 154 harvested maps and could be, and was, outranked
 * by them.
 *
 * That is how the 7" run ended. The board matched a file that says bus rgb,
 * 800x480, backlight GPIO2 - every fact the run was trying to establish, read
 * off a schematic by a person. The run then ranked six SPI maps, drove all
 * six, and declared a 240x240 SPI panel.
 *
 * A board file is not a better guess. It is a fact needing one confirmation.
 *
 * That file is inert now, and deliberately: a probe handed the answer cannot
 * demonstrate that it could have found it, so the two Elecrow files are
 * commented out and the same wirings have to be earned from the published
 * corpus, which carries both. This code is unchanged by that - it is about
 * what to do WHEN a file matches, and dlc35010r still does. It is written
 * down here rather than deleted because the rule it states is the one that
 * will matter again the moment a file comes back.
 */

/* Does this file actually state a pin map? The same test probe_match_boards
 * reports as `pins_known`, so the refusal below and the match line above can
 * never disagree about what the file claims. */
static bool file_states_pins(const probe_board_t *b)
{
    return b->sig[0] != PIN_UNKNOWN;
}

/* The board file this run has matched, if exactly one did.
 *
 * Exactly one on purpose: two files on the same touch bus disagree about
 * something, and a contradiction between two facts is not a fact. With three
 * board files it cannot happen today; the check is here because the rule the
 * caller applies - "refuse anything that contradicts this" - is only sound for
 * a single unambiguous match. */
static const probe_board_t *matched_board_file(int sda, int scl, int *count)
{
    const probe_board_t *first = NULL;
    int n = 0;
    if (sda >= 0) {
        for (size_t i = 0; i < PROBE_BOARD_COUNT; i++) {
            const probe_board_t *fb = &PROBE_BOARDS[i];
            if (fb->touch[0] != sda || fb->touch[1] != scl) {
                continue;
            }
            if (!first) {
                first = fb;
            }
            n++;
        }
    }
    if (count) {
        *count = n;
    }
    return (n == 1) ? first : NULL;
}

/* @req HW-4
 *
 * A touch bus can also name a candidate directly, through PROBE_REF rather
 * than a board file - probe_match_boards() already reports this to the log
 * as "source":"reference", but that was informational only: nothing
 * downstream ever used it, so a candidate this exact measurement named could
 * still lose a tie to one with no name at all, on nothing but which index it
 * happens to occupy in the corpus array. Exactly one on purpose, the same
 * rule this function applies above: two reference entries on the same touch
 * bus disagree about something, and there is no name worth trusting in that
 * case. */
static const probe_ref_board_t *matched_ref_board(int sda, int scl, int *count)
{
    const probe_ref_board_t *first = NULL;
    int n = 0;
    if (sda >= 0) {
        for (size_t i = 0; i < PROBE_REF_COUNT; i++) {
            const probe_ref_board_t *r = &PROBE_REF[i];
            if (r->sda != sda || r->scl != scl) {
                continue;
            }
            if (!first) {
                first = r;
            }
            n++;
        }
    }
    if (count) {
        *count = n;
    }
    return (n == 1) ? first : NULL;
}

/* Exact membership in a comma-separated alias list, trimming the space
 * board_profiles.h always writes after each comma. A plain substring test
 * let "esp32_8048s070" match inside "esp32_8048s070c" - a different board,
 * one letter apart, one rgb resolution apart. */
static bool alias_list_contains(const char *list, const char *needle)
{
    if (!list || !needle || !needle[0]) {
        return false;
    }
    size_t need_len = strlen(needle);
    const char *p = list;
    while (*p) {
        while (*p == ' ' || *p == ',') {
            p++;
        }
        if (!*p) {
            break;
        }
        const char *start = p;
        while (*p && *p != ',') {
            p++;
        }
        const char *end = p;
        while (end > start && end[-1] == ' ') {
            end--;
        }
        if ((size_t) (end - start) == need_len
            && strncmp(start, needle, need_len) == 0) {
            return true;
        }
    }
    return false;
}

/* Does the touch-bus reference match name this candidate - by its id, or by
 * an alias either side already lists? Checked both ways, because which one
 * happens to spell a given name is an accident of which corpus entry was
 * harvested first. */
static bool candidate_named_by_ref(const probe_candidate_t *c,
                                   const probe_ref_board_t *ref)
{
    if (!ref) {
        return false;
    }
    if (strcmp(ref->id, c->id) == 0 || alias_list_contains(ref->aliases, c->id)) {
        return true;
    }
    return alias_list_contains(c->aliases, ref->id);
}

/* A tie is not a coin flip when the touch bus already named one side of it:
 * esp32_4827s043c and esp32_4827s043 score identically from the pin
 * inventory alone - the same control pins, the same sixteen colour lines in
 * a different order - and the one an actual measurement named was ranked
 * behind the one it did not, on nothing but array order. Only breaks an
 * exact tie; a real score difference still wins on its own. */
static bool rank_better(int score, int best_score, const probe_candidate_t *c,
                        const probe_candidate_t *best,
                        const probe_ref_board_t *ref)
{
    if (score != best_score) {
        return score > best_score;
    }
    return candidate_named_by_ref(c, ref) && !candidate_named_by_ref(best, ref);
}

/* Carries every board file the pin inventory promoted into `order[0..)`, in
 * score order, and returns how many - see probe_match_boards_by_pins() for
 * what earns that. A no-op (returns `n` unchanged) once a touch-bus match
 * already won the slot; more than one file can qualify at once (nm-epd-420,
 * dlc35010r share a pin), and requiring exactly one used to bury both in
 * score_impl()'s plain ranking. `score[i] >= 0` below is what keeps the
 * promotion narrow: every filter the run has applied still holds, the
 * declared panel class included. */
static int promote_pin_matched(const int *score, int n, int *order)
{
    if (n != 0) {
        return n;
    }
    int matched_idx[PROBE_BOARD_COUNT];
    int n_matched = 0;
    int pin_matched_count = probe_pin_matched_count();
    for (int pm = 0; pm < pin_matched_count
                     && n_matched < (int) (sizeof(matched_idx)
                                           / sizeof(matched_idx[0]));
         pm++) {
        const probe_board_t *pf = probe_pin_matched_at(pm);
        if (!pf || !file_states_pins(pf)) {
            continue;
        }
        for (size_t i = 0; i < PROBE_CANDIDATE_COUNT; i++) {
            if (strcmp(PROBE_CANDIDATES[i].id, pf->id) == 0 && score[i] >= 0) {
                matched_idx[n_matched++] = (int) i;
                break;
            }
        }
    }
    int promoted = pl_promote_matched(matched_idx, n_matched, score, order,
                                      TRY_LIMIT);
    for (int k = 0; k < promoted; k++) {
        const probe_candidate_t *c = &PROBE_CANDIDATES[order[k]];
        /* @req HW-24 - said here as well as at the trial, because this list is
         * where the operator forms an expectation about the run. A candidate
         * whose controller needs an init this build cannot send is going to be
         * skipped, and reading that next to its rank is the difference between
         * a shortlist and a promise. */
        probe_emitf("{\"t\":\"candidate\",\"rank\":%d,\"id\":\"%s\","
                    "\"controller\":\"%s\",\"bus\":\"%s\",\"score\":%d,"
                    "\"source\":\"pin inventory\",\"also_known_as\":\"%s\","
                    "\"needs_init\":%s}",
                    k + 1, c->id, c->controller, pl_bus_name((pl_bus_t) c->bus),
                    score[order[k]], c->aliases,
                    pl_panel_init_kind(c->controller) == PL_PANEL_INIT_SPI3
                      ? "true" : "false");
    }
    return promoted;
}

/* The board file's own configuration, so a refusal is still an answer. */
static void report_board_file(const probe_board_t *b)
{
    probe_emitf("{\"t\":\"config\",\"source\":\"board file\",\"id\":\"%s\","
                "\"controller\":\"%s\",\"bus\":\"%s\",\"width\":%d,"
                "\"height\":%d,\"backlight\":%d}",
                b->id, b->controller, pl_bus_name((pl_bus_t) b->bus),
                b->width, b->height,
                b->sig[pl_backlight_slot((pl_bus_t) b->bus)]);
}

/* The last gate before the run states its answer.
 *
 * Everything ranked has already been filtered against the matched file, so
 * this should never fire - which is exactly why it is here. A verdict is what
 * the whole run is for, and one that contradicts a schematic on file is worse
 * than no verdict at all: it is confidently wrong and nothing downstream can
 * tell. Cheap to check, and it fails loudly rather than silently. */
static bool verdict_agrees(const probe_candidate_t *c, const probe_board_t *mb)
{
    if (!mb) {
        return true;
    }
    pl_agree_t a = pl_candidate_agrees((pl_bus_t) c->bus, c->width, c->height,
                                       (pl_bus_t) mb->bus, mb->width, mb->height);
    if (a == PL_AGREE_OK) {
        return true;
    }
    probe_emitf("{\"t\":\"withheld\",\"id\":\"%s\",\"against\":\"%s\","
                "\"disagrees_on\":\"%s\",\"msg\":\"this map would have been "
                "reported as the board, and it contradicts the board file this "
                "run matched - %s %dx%d against %s %dx%d. A verdict that "
                "disagrees with a schematic on file is not a finding.\"}",
                c->id, mb->id, a == PL_AGREE_BUS ? "bus" : "panel size",
                pl_bus_name((pl_bus_t) c->bus), c->width, c->height,
                pl_bus_name((pl_bus_t) mb->bus), mb->width, mb->height);
    return false;
}
