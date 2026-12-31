/* @req SEC-44 @req SEC-71 */
#include "ask.h"

#include <string.h>

/* values.json: design_ask_timeout_s, design_ask_gap_s, design_asks_in_a_row, prompt_deaf_ms, hold_ms */
enum { TIMEOUT = 120, GAP = 60, IN_A_ROW = 3, DEAF_MS = 1000, HOLD_MS = 1000, DAY = 86400, DOUBLED_MAX = 6 };

static bool of(const ask_design_t *design, const char *agent)
{
    return design && !strcmp(design->agent, agent);
}

static void drop(ask_t *ask, ask_design_t **design)
{
    if (*design) ask->calls->drop(ask->context, *design);
    *design = NULL;
}

/* The question is over; `why` NULL: nobody is told. */
static void leaves(ask_t *ask, const char *why)
{
    if (!ask->waits) return;
    if (ask->page) ask->calls->page(ask->context, NULL);
    ask->page = ask->timed = false;
    if (why) ask->calls->answer(ask->context, ask->waits, why);
    drop(ask, &ask->waits);
}

static void rest(ask_rest_t *rest, const ask_now_t *now)
{
    rest->until = now->clock.running_s + ((uint32_t) GAP << (rest->row < DOUBLED_MAX ? rest->row : DOUBLED_MAX));
    if (rest->row < UINT8_MAX) rest->row++;
}

static bool rests(const ask_rest_t *rest, const ask_now_t *now)
{
    return rest->row && now->clock.running_s < rest->until;
}

/* What is on the glass goes: the design before comes back, else the home screen. */
static void back(ask_t *ask, const ask_now_t *now)
{
    ask_design_t *gone = ask->shown;
    ask->shown = ask->before;
    ask->before = NULL;
    ask->shown_ms = now->ms;
    if (!ask->shown || !ask->calls->draw(ask->context, ask->shown)) {
        drop(ask, &ask->shown);
        ask->calls->home(ask->context);
    }
    drop(ask, &gone);
}

static bool store(void *context, const grant_t *approval)
{
    ask_t *ask = context;
    return ask->calls->store(ask->context, approval, ask->agent);
}

/* What was drawn under the approval stands still, or goes. */
static void ended(ask_t *ask, const ask_now_t *now, bool goes)
{
    if (ask->shown) ask->shown->still |= ask->shown->approved;
    if (ask->before) ask->before->still |= ask->before->approved;
    if (goes && ask->before && ask->before->approved) drop(ask, &ask->before);
    if (goes && ask->shown && ask->shown->approved) back(ask, now);
    ask->calls->changed(ask->context, !ask->approval.unsaved);
}

static bool approved(ask_t *ask, const ask_now_t *now, const char *agent)
{
    bool ran = ask->approval.until, unsaved = ask->approval.unsaved;
    grant_state_t state = grant_step(&ask->approval, now->clock, store, ask);
    if (ran && state == GRANT_ENDED) ended(ask, now, false);
    if (unsaved && !ask->approval.unsaved) ask->calls->changed(ask->context, true);
    return state == GRANT_LIVE && !strcmp(ask->agent, agent);
}

static void show(ask_t *ask, const ask_now_t *now)
{
    ask_design_t *design = ask->waits;
    if (!ask->calls->draw(ask->context, design)) {
        leaves(ask, "failed");
        return;
    }
    ask->waits = NULL;
    if (ask->page) ask->calls->page(ask->context, NULL);
    ask->page = ask->timed = false;
    drop(ask, &ask->before);
    ask->before = ask->shown;
    ask->shown = design;
    ask->shown_ms = now->ms;
    ask->calls->answer(ask->context, design, NULL);
}

/* The person has said no lately: neither a question nor, after its own Undo, a design under the approval. */
static bool quiet(const ask_t *ask, const ask_now_t *now, bool approved)
{
    return rests(approved ? &ask->own : &ask->questions, now) || (!approved && ask->questions.row >= IN_A_ROW);
}

/* Draws it, or asks, as soon as the glass is free; whether it needs a question is judged at that moment. */
static void goes_on(ask_t *ask, const ask_now_t *now)
{
    if (!ask->waits) return;
    if (ask->waits->approved && !approved(ask, now, ask->waits->agent)) {
        if (quiet(ask, now, false)) {
            leaves(ask, "busy");
            return;
        }
        ask->waits->approved = ask->timed = false;   /* it becomes a question, whose time starts when it shows */
    }
    if (ask->timed && now->clock.running_s >= ask->due) {
        if (!ask->waits->approved) rest(&ask->questions, now);
        leaves(ask, "timed_out");
    } else if (!ask->page && now->access && ask->calls->free(ask->context)) {
        if (ask->waits->approved) {
            show(ask, now);
            return;
        }
        if (!ask->timed) ask->due = now->clock.running_s + TIMEOUT;
        ask->page = ask->timed = true;
        ask->page_ms = now->ms;
        ask->calls->page(ask->context, ask->waits);
    }
}

void ask_screen(ask_t *ask, const ask_now_t *now, ask_design_t *design)
{
    design->approved = approved(ask, now, design->agent);
    bool same = of(ask->shown, design->agent) && !ask->shown->still && !memcmp(ask->shown->hash, design->hash, sizeof design->hash);
    bool other = ask->waits && !of(ask->waits, design->agent);
    const char *why = !now->access ? "failed" : same ? NULL : other || quiet(ask, now, design->approved) ? "busy" : "";
    if (!why || *why) {
        ask->calls->answer(ask->context, design, why);
        drop(ask, &design);
        return;
    }
    bool timed = ask->timed && ask->waits->approved == design->approved;   /* the question that is replaced gives its time to the new one, and nothing else */
    leaves(ask, "replaced");
    ask->waits = design;
    ask->timed = timed || design->approved;
    if (!timed) ask->due = now->clock.running_s + TIMEOUT;
    goes_on(ask, now);
    if (ask->waits) ask->calls->asking(ask->context, ask->waits);
}

bool ask_press(ask_t *ask, const ask_now_t *now, ask_press_t press, uint8_t days, uint32_t began_ms)
{
    int32_t held = (int32_t) (now->ms - began_ms);
    if (!ask->page || !now->access || held < 0 || (int32_t) (began_ms - ask->page_ms) < DEAF_MS) return false;
    if (press == ASK_NOT_NOW) {
        rest(&ask->questions, now);
        leaves(ask, "declined");
        return true;
    }
    if (press == ASK_ALWAYS) {
        if ((days != 1 && days != 3 && days != 7) || held < HOLD_MS) return false;
        char agent[ASK_AGENT];
        strcpy(agent, ask->agent);
        strcpy(ask->agent, ask->waits->agent);
        if (!grant_give(&ask->approval, now->clock, days * (uint32_t) DAY, ask->access, store, ask)) {
            strcpy(ask->agent, agent);
            return false;
        }
        ask->own = (ask_rest_t) {0};
        ask->waits->approved = true;
        ended(ask, now, false);   /* the approval before */
    }
    ask->questions = (ask_rest_t) {0};
    show(ask, now);
    return true;
}

/* Whether what is shown is alive: not still, and what was drawn under the approval only while that counts. */
static bool alive(ask_t *ask, const ask_now_t *now)
{
    bool live = approved(ask, now, ask->shown ? ask->shown->agent : "");
    return now->access && ask->shown && !ask->shown->still && (live || !ask->shown->approved);
}

bool ask_state(ask_t *ask, const ask_now_t *now, const char *agent)
{
    return alive(ask, now) && !ask->waits && of(ask->shown, agent);
}

const ask_design_t *ask_input(ask_t *ask, const ask_now_t *now)
{
    return alive(ask, now) && !ask->page && now->ms - ask->shown_ms >= DEAF_MS ? ask->shown : NULL;
}

bool ask_clear(ask_t *ask, const ask_now_t *now, const char *agent)
{
    bool some = of(ask->shown, agent) || of(ask->before, agent) || of(ask->waits, agent);
    if (of(ask->waits, agent)) {
        if (ask->page) rest(&ask->questions, now);   /* else an AI gets a new page, with new time, as often as it likes */
        leaves(ask, "declined");
    }
    if (of(ask->before, agent)) drop(ask, &ask->before);
    if (of(ask->shown, agent)) back(ask, now);
    return some;
}

static bool end(ask_t *ask, const ask_now_t *now)
{
    bool ran = ask->approval.until;
    if (!ran && !ask->approval.unsaved) return true;
    bool stored = grant_end(&ask->approval, store, ask);
    if (ran) ended(ask, now, true);
    else if (stored) ask->calls->changed(ask->context, true);
    return stored;
}

bool ask_end_approval(ask_t *ask, const ask_now_t *now, const char *agent)
{
    if (of(ask->waits, agent)) leaves(ask, "declined");
    return strcmp(ask->agent, agent) || end(ask, now);
}

void ask_end(ask_t *ask, const ask_now_t *now)
{
    if (ask->waits && ask->waits->approved) leaves(ask, "declined");
    end(ask, now);
}

void ask_undo(ask_t *ask, const ask_now_t *now)
{
    if (!ask->shown) return;
    if (ask->shown->approved) rest(&ask->own, now);
    rest(&ask->questions, now);
    if (!ask->page) leaves(ask, "busy");
    ask->calls->undone(ask->context, ask->shown);
    back(ask, now);
}

void ask_over(ask_t *ask, const ask_now_t *now)
{
    leaves(ask, "declined");
    drop(ask, &ask->before);
    if (ask->shown) back(ask, now);
    end(ask, now);
}

void ask_session_over(ask_t *ask)
{
    leaves(ask, NULL);
}

void ask_welcome(ask_t *ask)
{
    ask->questions = (ask_rest_t) {0};
}

void ask_tick(ask_t *ask, const ask_now_t *now)
{
    approved(ask, now, "");
    goes_on(ask, now);
}
