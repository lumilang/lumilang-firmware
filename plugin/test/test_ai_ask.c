/* @req SEC-44 @req SEC-71. Who decides what an AI shows: ai-panel's ask.c with a glass, a storage and a service that only take notes. Cases
 * first, each named by what it shows; then random orders of everything that can happen, with what must hold after each step. */
#include <stdlib.h>
#include <string.h>

#include "ask.h"
#include "host_check.h"

enum { DAY = 86400, NOW = 1800000000 };
static const char A[] = "a", B[] = "b";

static struct {
    ask_t ask;
    grant_t access, stored;
    char stored_agent[ASK_AGENT];
    ask_now_t now;
    bool busy, no_memory, no_storage, page;
    const ask_design_t *glass;             /* NULL: the home screen */
    int documents, asking, undone, changed, pages, answers;
    bool told;                           /* the last change was in storage */
    const char *why;                     /* of the last answer */
    uint32_t number;                     /* and the request it is for */
    uint32_t requests;
} s;

static bool is_free(void *context) { return (void) context, !s.busy; }
static bool draw(void *context, const ask_design_t *design)
{
    (void) context;
    if (!s.no_memory) s.glass = design;
    return !s.no_memory;
}
static void home(void *context) { (void) context, s.glass = NULL; }
static void page(void *context, const ask_design_t *who) { (void) context, s.page = who, s.pages += who != NULL; }
static void drop_design(void *context, ask_design_t *design)
{
    (void) context;
    CHECK(design != s.glass);
    free(design);
    s.documents--;
}
static void answer(void *context, const ask_design_t *who, const char *why) { (void) context, s.why = why ? why : "shown", s.number = who->number, s.answers++; }
static void asking(void *context, const ask_design_t *who) { (void) context, (void) who, s.asking++; }
static void undone(void *context, const ask_design_t *who) { (void) context, (void) who, s.undone++; }
static void changed(void *context, bool stored) { (void) context, s.changed++, s.told = stored; }
static bool store(void *context, const grant_t *approval, const char *agent)
{
    (void) context;
    if (s.no_storage) return false;
    s.stored = *approval;
    strcpy(s.stored_agent, agent);
    return true;
}
static const ask_calls_t CALLS = {is_free, draw, home, page, drop_design, answer, asking, undone, changed, store};

static void begin(void)
{
    ask_session_over(&s.ask);
    s.glass = NULL;
    free(s.ask.shown);
    free(s.ask.before);
    memset(&s, 0, sizeof s);
    s.access = (grant_t) {.until = NOW + 7 * DAY, .latest = NOW, .hours = 200};
    s.ask = (ask_t) {.calls = &CALLS, .access = &s.access};
    s.now = (ask_now_t) {{NOW, 1000}, 1000000, true};
}

static void later(uint32_t seconds)
{
    s.now.clock.now += seconds;
    s.now.clock.running_s += seconds;
    s.now.ms += seconds * 1000;
    ask_tick(&s.ask, &s.now);
}

/* What was answered at once, or "asked". */
static const char *sends(const char *agent, int name)
{
    ask_design_t *design = malloc(sizeof *design);
    uint32_t number = ++s.requests;
    *design = (ask_design_t) {.number = number, .hash = {(uint8_t) name}};
    strcpy(design->agent, agent);
    s.documents++;
    s.why = "asked";
    ask_screen(&s.ask, &s.now, design);
    return s.number == number ? s.why : "asked";
}

static bool press(ask_press_t kind, uint8_t days)
{
    later(2);
    uint32_t began = s.now.ms;
    s.now.ms += kind == ASK_ALWAYS ? 1000 : 50;
    return ask_press(&s.ask, &s.now, kind, days, began);
}

static bool on_glass(int name) { return name ? s.glass && s.glass->hash[0] == name : !s.glass; }
#define SAYS(text, expected) CHECK(!strcmp(text, expected))

static void check_once(void)   /* approval-1: shown once, and the next one is asked about again */
{
    begin();
    SAYS(sends(A, 1), "asked");
    CHECK(s.page && s.asking == 1 && on_glass(0));
    CHECK(press(ASK_SHOW, 0) && !s.page && on_glass(1) && !s.stored.until);
    SAYS(s.why, "shown");
    SAYS(sends(A, 1), "shown");                     /* it is there already */
    SAYS(sends(A, 2), "asked");
    s.now.ms += 5000;
    CHECK(on_glass(1) && !ask_state(&s.ask, &s.now, A) && !ask_input(&s.ask, &s.now));
    CHECK(press(ASK_NOT_NOW, 0) && on_glass(1));
    SAYS(s.why, "declined");
    CHECK(ask_state(&s.ask, &s.now, A) && !ask_state(&s.ask, &s.now, B));
}

static void check_press(void)   /* approval-8: only a press that was meant for this question */
{
    begin();
    sends(A, 1);
    s.now.ms += 1500;
    CHECK(!ask_press(&s.ask, &s.now, ASK_SHOW, 0, s.now.ms - 600));    /* began before a second had passed */
    CHECK(!ask_press(&s.ask, &s.now, ASK_SHOW, 0, s.now.ms - 5000));   /* and before the page */
    CHECK(!ask_press(&s.ask, &s.now, ASK_ALWAYS, 3, s.now.ms - 400));  /* no hold */
    s.now.ms += 1000;
    CHECK(!ask_press(&s.ask, &s.now, ASK_ALWAYS, 2, s.now.ms - 1000) && !ask_press(&s.ask, &s.now, ASK_ALWAYS, 0, s.now.ms - 1000));
    SAYS(sends(A, 2), "asked");                      /* takes its place, and the press meant for the first one shows nothing */
    CHECK(!ask_press(&s.ask, &s.now, ASK_SHOW, 0, s.now.ms) && s.page && s.pages == 2);
    s.now.access = false;
    s.now.ms += 1000;
    CHECK(!ask_press(&s.ask, &s.now, ASK_SHOW, 0, s.now.ms));
    begin();
    s.now.ms += 5000;
    CHECK(!ask_press(&s.ask, &s.now, ASK_SHOW, 0, s.now.ms) && on_glass(0));
}

static void approve(void)
{
    begin();
    sends(B, 9);
    CHECK(press(ASK_SHOW, 0));
    sends(A, 1);
    CHECK(press(ASK_ALWAYS, 3));
    sends(A, 2);
    CHECK(on_glass(2));
}

static void check_always(void)   /* approval-2: for 1, 3 or 7 days, and it ends by itself */
{
    static const uint8_t DAYS[] = {1, 3, 7};
    for (int at = 0; at < 3; at++) {
        begin();
        s.access.until = NOW + 30 * DAY;
        sends(A, 1);
        CHECK(press(ASK_ALWAYS, DAYS[at]) && on_glass(1) && s.changed == 1);
        uint32_t until = s.stored.until;
        CHECK(until == s.now.clock.now + DAYS[at] * DAY);
        SAYS(s.stored_agent, A);
        SAYS(sends(A, 2), "shown");
        CHECK(on_glass(2) && s.asking == 1);          /* no question, and none announced */
        SAYS(sends(B, 3), "asked");                   /* another AI's is asked about */
        CHECK(press(ASK_NOT_NOW, 0));
        for (int hour = 0; hour < DAYS[at] * 24 - 1; hour++) later(3600);
        CHECK(ask_state(&s.ask, &s.now, A) && s.stored.until == until);   /* use did not move it */
        SAYS(sends(A, 4), "shown");
        later(3600);
        CHECK(!s.stored.until && s.changed == 2 && on_glass(4));    /* it stays, still */
        CHECK(!ask_state(&s.ask, &s.now, A) && !ask_input(&s.ask, &s.now));
        SAYS(sends(A, 4), "asked");
    }
    begin();                                          /* never past the access */
    s.access.until = NOW + DAY / 2;
    sends(A, 1);
    CHECK(press(ASK_ALWAYS, 7) && s.stored.until == s.access.until);
    approve();                                        /* approval-3: without the time it does not count, and has not ended */
    s.now.clock.now = 0;
    SAYS(sends(A, 3), "asked");
    CHECK(s.page && s.stored.until);
    begin();                                          /* storage fails: nothing is given, and the question stands */
    s.no_storage = true;
    sends(A, 1);
    CHECK(!press(ASK_ALWAYS, 1) && s.page && on_glass(0) && !s.ask.approval.until && !s.ask.agent[0]);
}

static void check_ends(void)   /* approval-4, approval-5, off-1 */
{
    approve();
    CHECK(ask_end_approval(&s.ask, &s.now, B) && s.ask.approval.until && on_glass(2));   /* another one's ends nothing */
    CHECK(ask_end_approval(&s.ask, &s.now, A) && !s.stored.until && on_glass(0) && s.changed == 2);
    SAYS(sends(A, 3), "asked");
    approve();
    sends(B, 5);                                     /* a sign-in that ended takes its question along */
    CHECK(ask_end_approval(&s.ask, &s.now, B) && !s.page && s.ask.approval.until);
    SAYS(s.why, "declined");
    begin();                                         /* trust-1: nothing is shown past the access */
    s.now.access = false;
    SAYS(sends(A, 1), "failed");
    approve();
    s.busy = true;
    sends(A, 3);
    s.now.access = s.busy = false;
    later(1);
    CHECK(on_glass(2) && !s.page);
    approve();
    s.no_storage = true;
    CHECK(!ask_end_approval(&s.ask, &s.now, A) && on_glass(0) && s.stored.until && !s.told);        /* ended here, and not said to be stored */
    SAYS(sends(A, 3), "asked");
    ask_session_over(&s.ask);
    int changes = s.changed;
    CHECK(!ask_end_approval(&s.ask, &s.now, A) && s.changed == changes);
    s.no_storage = false;
    CHECK(ask_end_approval(&s.ask, &s.now, A) && !s.stored.until && s.told && s.changed == changes + 1);
    approve();
    s.no_storage = true;
    ask_end(&s.ask, &s.now);
    CHECK(!s.told);
    s.no_storage = false;
    later(1);                                        /* or by itself, and the service hears of it then */
    CHECK(s.told && !s.stored.until);
    approve();
    s.busy = true;
    SAYS(sends(A, 3), "asked");
    ask_end(&s.ask, &s.now);
    SAYS(s.why, "declined");
    CHECK(on_glass(0) && !s.stored.until);
    begin();                                         /* what the person had allowed by itself stays */
    sends(A, 1);
    CHECK(press(ASK_ALWAYS, 1));
    sends(B, 2);
    CHECK(press(ASK_SHOW, 0));
    ask_end(&s.ask, &s.now);
    CHECK(on_glass(2) && !s.ask.before);
    approve();
    sends(B, 5);
    ask_over(&s.ask, &s.now);
    CHECK(on_glass(0) && !s.page && !s.stored.until && !s.documents);
    approve();                                       /* a new approval takes the place of the old one */
    sends(B, 5);
    CHECK(press(ASK_ALWAYS, 1) && on_glass(5));
    SAYS(s.stored_agent, B);
    ask_undo(&s.ask, &s.now);
    CHECK(on_glass(2) && !ask_state(&s.ask, &s.now, A));
}

static void check_waiting(void)   /* judged when it would be drawn, not when it came */
{
    approve();
    s.busy = true;
    SAYS(sends(A, 3), "asked");
    CHECK(s.asking == 3 && !s.page);
    s.access.until = s.ask.approval.until = s.now.clock.now + 60;
    later(70);
    s.busy = false;
    later(1);
    CHECK(s.page && on_glass(2));                     /* a question by now, with its own time */
    later(110);
    CHECK(s.page);
    later(10);
    CHECK(!s.page);
    SAYS(s.why, "timed_out");
    SAYS(sends(B, 7), "busy");                       /* no answer is a no */
    approve();
    s.busy = true;
    sends(A, 3);
    s.ask.approval.until = s.now.clock.now += 100;    /* it ended, and no tick has seen it yet */
    s.now.clock.running_s += 100;
    sends(A, 4);
    later(1000);
    CHECK(s.ask.waits && !s.page);
    approve();
    s.busy = true;
    sends(A, 3);
    later(120);
    SAYS(s.why, "timed_out");
    s.busy = false;
    SAYS(sends(A, 4), "shown");                       /* no rest for it: the person said nothing */
    SAYS(sends(B, 5), "asked");
    begin();
    s.busy = true;
    sends(A, 1);
    CHECK(s.asking == 1);                            /* the service hears of it before the glass is free */
    later(1000);
    CHECK(s.ask.waits && !s.page);           /* a question's time starts when it shows */
    s.busy = false;
    later(1);
    CHECK(s.page);
    later(100);
    sends(A, 2);                                      /* takes over the time of the first */
    later(20);
    CHECK(!s.page);
}

static void check_rests(void)
{
    begin();
    sends(A, 1);
    SAYS(sends(B, 2), "busy");                       /* no other one slips under the question */
    CHECK(press(ASK_NOT_NOW, 0));
    SAYS(sends(B, 2), "busy");
    later(60);
    SAYS(sends(B, 2), "asked");
    CHECK(press(ASK_NOT_NOW, 0));
    later(60);
    SAYS(sends(A, 3), "busy");
    later(60);
    SAYS(sends(A, 3), "asked");
    CHECK(press(ASK_NOT_NOW, 0));
    later(DAY);
    SAYS(sends(A, 3), "busy");                       /* three without a yes */
    ask_welcome(&s.ask);
    SAYS(sends(A, 3), "asked");
    CHECK(press(ASK_NOT_NOW, 0));
    later(60);
    sends(A, 3);
    CHECK(press(ASK_SHOW, 0));                       /* a yes, and the count starts anew */
    sends(A, 4);
    CHECK(press(ASK_NOT_NOW, 0));
    later(60);
    SAYS(sends(A, 4), "asked");
    approve();                                       /* no other connection silences the approved one */
    sends(B, 5);
    CHECK(press(ASK_NOT_NOW, 0));
    SAYS(sends(A, 3), "shown");
    ask_undo(&s.ask, &s.now);
    SAYS(sends(A, 4), "busy");                       /* its own Undo does */
    later(60);
    SAYS(sends(A, 4), "shown");
    ask_undo(&s.ask, &s.now);
    ask_welcome(&s.ask);
    ask_end(&s.ask, &s.now);
    sends(A, 5);
    CHECK(press(ASK_ALWAYS, 1));                     /* a new approval starts anew too */
    SAYS(sends(A, 6), "shown");
}

static bool store_plain(void *context, const grant_t *grant) { return (void) context, (void) grant, true; }

/* What the review of this file found, each once. */
static void check_corners(void)
{
    begin();                                         /* `clear` does not buy an AI a new page and new time */
    sends(A, 1);
    ask_clear(&s.ask, &s.now, A);
    SAYS(sends(A, 1), "busy");
    approve();                                       /* what waits does not come after an Undo */
    s.busy = true;
    sends(A, 3);
    ask_undo(&s.ask, &s.now);
    SAYS(s.why, "busy");
    s.busy = false;
    later(1);
    CHECK(on_glass(1));
    approve();                                       /* storage fails for one second: the page keeps its end */
    s.busy = true;
    sends(A, 3);
    s.now.clock.running_s += 3600;
    s.no_storage = true;
    s.busy = false;
    ask_tick(&s.ask, &s.now);
    CHECK(s.page && !ask_state(&s.ask, &s.now, A) && !ask_input(&s.ask, &s.now));
    s.no_storage = false;
    later(1);
    s.no_storage = true;
    s.now.clock.running_s += 3600;
    ask_tick(&s.ask, &s.now);
    CHECK(!s.page);
    approve();                                       /* while the approval does not count, nothing drawn under it lives */
    s.now.ms += 5000;
    CHECK(ask_input(&s.ask, &s.now) && ask_state(&s.ask, &s.now, A));
    s.now.clock.now = 0;
    CHECK(!ask_input(&s.ask, &s.now) && !ask_state(&s.ask, &s.now, A) && !s.ask.shown->still);
    approve();                                       /* an approved one that turns into a question rests like one */
    sends(B, 5);
    CHECK(press(ASK_NOT_NOW, 0));
    s.busy = true;
    sends(A, 3);
    s.now.clock.now = 0;
    s.busy = false;
    later(1);
    CHECK(!s.page);
    SAYS(s.why, "busy");
    begin();
    sends(A, 1);
    CHECK(!ask_press(&s.ask, &s.now, ASK_NOT_NOW, 0, s.now.ms) && s.page);
    s.now.ms += 3000;
    CHECK(!ask_press(&s.ask, &s.now, ASK_ALWAYS, 1, s.now.ms + 1));   /* began later than now */
    CHECK(!ask_press(&s.ask, &s.now, ASK_SHOW, 0, s.now.ms + 1));
    approve();                                       /* a new approval does not bring what the old one drew back to life */
    sends(A, 3);
    s.now.clock.now = s.ask.approval.until;
    later(1);
    s.access.until = s.now.clock.now + DAY;
    sends(A, 4);
    CHECK(press(ASK_ALWAYS, 1));
    ask_undo(&s.ask, &s.now);
    s.now.ms += 5000;
    CHECK(on_glass(3) && !ask_state(&s.ask, &s.now, A) && !ask_input(&s.ask, &s.now));
    approve();
    sends(B, 5);
    CHECK(press(ASK_SHOW, 0));
    s.now.clock.now = s.ask.approval.until;
    later(1);
    s.access.until = s.now.clock.now + DAY;
    strcpy(s.ask.agent, A);
    CHECK(grant_give(&s.ask.approval, s.now.clock, 3600, NULL, store_plain, NULL));
    ask_undo(&s.ask, &s.now);
    s.now.ms += 5000;
    CHECK(on_glass(2) && !ask_state(&s.ask, &s.now, A));
}

static void check_undo(void)   /* design-3, design-4 */
{
    begin();
    for (int name = 1; name < 4; name++) {
        sends(A, name);
        CHECK(press(ASK_SHOW, 0));
    }
    CHECK(s.documents == 2);
    later(5);
    ask_undo(&s.ask, &s.now);
    CHECK(on_glass(2) && s.undone == 1 && !ask_input(&s.ask, &s.now));   /* a tap meant for the one before */
    s.now.ms += 1000;
    CHECK(ask_input(&s.ask, &s.now)->hash[0] == 2);
    ask_undo(&s.ask, &s.now);
    CHECK(on_glass(0) && !s.documents);
    ask_undo(&s.ask, &s.now);
    CHECK(s.undone == 2);
    begin();
    sends(A, 1);
    CHECK(press(ASK_SHOW, 0));
    sends(A, 2);
    s.no_memory = true;
    CHECK(press(ASK_SHOW, 0) && on_glass(1) && s.documents == 1);
    SAYS(s.why, "failed");
    begin();
    sends(A, 1);
    CHECK(press(ASK_SHOW, 0));
    sends(B, 2);
    CHECK(ask_clear(&s.ask, &s.now, A) && on_glass(0) && s.page && !ask_clear(&s.ask, &s.now, A));
    CHECK(ask_clear(&s.ask, &s.now, B) && !s.page && !s.documents);
    SAYS(s.why, "declined");
}

/* Every order of everything. An answer comes once for each request, but for a question whose session ended. */
static void check_orders(unsigned seed)
{
    srand(seed);
    begin();
    s.access.until = NOW + 5 * DAY;
    int lost = 0;
    uint32_t end = 0;
    for (int step = 0; step < 400; step++) {
        const char *agent = rand() % 2 ? A : B;
        bool allowed = false, asked = s.ask.waits;
        const ask_design_t *question = s.page ? s.ask.waits : NULL;
        const ask_design_t *glass = s.glass, *held = s.ask.before;
        uint32_t time = NOW + s.now.clock.running_s - 1000;
        s.now.clock.now = rand() % 20 == 0 ? 0 : rand() % 20 == 0 ? time - DAY : time;   /* lost, set back, or right */
        bool may = s.now.clock.now < s.ask.approval.until && s.now.clock.now && s.now.clock.now + 30 >= s.ask.approval.latest;
        char holder[ASK_AGENT];
        strcpy(holder, s.ask.agent);
        s.busy = rand() % 4 == 0;
        s.no_memory = rand() % 20 == 0;
        s.no_storage = rand() % 20 == 0;
        if (rand() % 10 == 0) s.now.access = !s.now.access;
        bool ends = false;
        switch (rand() % 15) {
        case 0: case 1: case 2: case 3: sends(agent, 1 + rand() % 6); break;
        case 4: allowed = press(ASK_SHOW, 0); break;
        case 5: allowed = press(ASK_ALWAYS, 1 + 2 * (rand() % 2)); break;
        case 6: press(ASK_NOT_NOW, 0); break;
        case 7: ask_undo(&s.ask, &s.now); break;
        case 8: ends = !strcmp(agent, holder), ask_end_approval(&s.ask, &s.now, agent); break;
        case 9: ask_clear(&s.ask, &s.now, agent); break;
        case 10: ask_session_over(&s.ask), lost += asked; break;
        case 11: later(rand() % 3 ? 70 : DAY / 3); break;
        case 12: rand() % 4 ? ask_welcome(&s.ask) : ask_over(&s.ask, &s.now); break;
        case 13: ends = true, ask_end(&s.ask, &s.now); break;
        case 14:                                     /* the power goes: what is stored is what there is */
            lost += asked;
            free(s.ask.waits), free(s.ask.shown), free(s.ask.before);
            s.documents = 0, s.glass = NULL, s.page = false;
            s.ask = (ask_t) {.calls = &CALLS, .access = &s.access};
            s.ask.approval = (grant_t) {.until = s.stored.until, .latest = s.stored.latest, .hours = s.stored.hours};
            strcpy(s.ask.agent, s.stored_agent);
            end = s.ask.approval.until;
            held = NULL;
            break;
        }
        /* Something new on the glass: the person pressed for it, or its AI had an approval. */
        if (s.glass && s.glass != glass && s.glass != held) CHECK((allowed && s.glass == question) || (may && !strcmp(holder, s.glass->agent)));
        if (s.ask.approval.until && s.ask.approval.until != end) CHECK(allowed);
        end = s.ask.approval.until;
        CHECK(s.ask.approval.until <= s.access.until);
        CHECK(s.page == (s.ask.page && s.ask.waits));
        CHECK(s.documents == !!s.ask.waits + !!s.ask.shown + !!s.ask.before);
        CHECK(s.glass == s.ask.shown);
        CHECK(s.answers + lost + !!s.ask.waits == (int) s.requests);
        if (ends) CHECK(!(s.ask.shown && s.ask.shown->approved && !s.ask.shown->still) && !(s.ask.before && s.ask.before->approved && !s.ask.before->still));
        if (!s.now.access || s.page || !s.ask.shown || s.ask.shown->still) CHECK(!ask_input(&s.ask, &s.now) && !ask_state(&s.ask, &s.now, agent));
        if (s.ask.shown && s.ask.shown->approved && !s.ask.approval.until) CHECK(s.ask.shown->still);
    }
}

int main(void)
{
    check_once();
    check_press();
    check_always();
    check_ends();
    check_waiting();
    check_rests();
    check_undo();
    check_corners();
    for (unsigned seed = 1; seed <= 2000 && !s_failures; seed++) check_orders(seed);
    begin();
    printf("test_ai_ask: %d checks, %d failures\n", s_checks, s_failures);
    return s_failures != 0;
}
