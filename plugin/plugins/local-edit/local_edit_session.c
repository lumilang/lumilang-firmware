/* What a connected program may do here: two connections at most, one design on trial, one question to the person at the
 * panel. All of it lives on the UI task; the server's task reaches it through session_on_ui() alone. The design lies in the
 * plugin storage under a name of its own, never whole in memory; what a restart leaves of it is taken out at boot. @req PLG-198 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "cap_control.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "local_edit.h"
#include "plug.h"

#define SECOND          4u         /* times here are quarters of a second in 32 bits, which last 34 years */
#define LOGINS          2
#define LOGIN_SECONDS   (2 * 3600)
#define TRIAL_SECONDS   300
#define TRIAL_LEAST     10
#define ASK_SECONDS     120        /* a question nobody answers is a no */
#define NO_REST         (60 * SECOND)   /* after a no, or no answer, a program may not ask again before */
#define PRESS_AFTER     (SECOND + 1)   /* a question that just came up under a finger takes no press yet */
#define CARD_SECONDS    6          /* the sheet stays open that long when a trial starts */
#define UI_WAIT_MS      3000
#define SHEET           "sys_agent"
#define BUSY LOCAL_EDIT_BUSY
static const char NO_TRIAL[] = "nothing is on trial: POST /api/try first";
static const char BAD_ID[] = "?id= is 1 to 15 letters, digits, . - _";
static const char ASKED[] = "the person is being asked: see GET /api/status";

static struct { char token[LOCAL_EDIT_TOKEN]; uint32_t until, seen; } s_login[LOGINS];

/* The design on trial: stored under LOCAL_EDIT_TRIAL, on the glass while `up`; a program is only held, for the question. */
static struct {
    size_t length;                        /* stored, 0 for none */
    char id[CAP_PLUGINS_ID_LEN];          /* the name it was sent under */
    uint32_t until;
    bool up, program;
    bool from_page;                       /* this app's page was up before it */
    char before[CAP_PLUGINS_ID_LEN];      /* the stored design that was up before it, "" for none */
} s_trial;

/* Who may touch the trial's storage now. */
static enum { FREE, UPLOADING, KEEPING } s_busy;
static bool s_dirty = true;               /* a trial may be left in storage, also from before a restart */

typedef enum { ASK_KEEP, ASK_REPLACE, ASK_REMOVE, ASK_APP, ASK_REPLACE_APP } ask_kind_t;   /* the sheet's `ask` */
typedef enum { ASK_NONE, ASK_WAITING, ASK_WORKING, ASK_DONE, ASK_REFUSED, ASK_FAILED, ASK_NOBODY } ask_state_t;
static const char *const ASK_STATE[] = { "", "waiting", "working", "done", "refused", "failed", "nobody answered" };
static struct {
    ask_kind_t kind;
    ask_state_t state;
    char id[CAP_PLUGINS_ID_LEN];
    char why[96];
    uint32_t until;
    int finished;                         /* set by the worker, last: 1 stored, -1 refused with `why` */
} s_ask;

static uint32_t s_asks_from;              /* that rest is over */

static bool asking(void) { return s_ask.state == ASK_WAITING || s_ask.state == ASK_WORKING; }

static bool s_card;
static uint32_t s_keep_from;              /* the sheet came up, or has something new, under a finger on its way: no press counts before */
static uint32_t s_card_until;             /* 0: open until pressed */

static uint32_t now(void) { return (uint32_t) (esp_timer_get_time() / (1000000 / SECOND)); }

static void card_for_a_while(void)
{
    s_keep_from = now() + PRESS_AFTER;
    s_card = true;
    s_card_until = now() + CARD_SECONDS * SECOND;
}

/* --- the way from the server's task --- */

enum { UI_IDLE, UI_CLAIMED, UI_POSTED, UI_RUNNING, UI_DONE };
static struct { int state; session_work_t *work; local_edit_call_t *call; } s_ui;

static bool ui_moves(int from, int to)
{
    return __atomic_compare_exchange_n(&s_ui.state, &from, to, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

static void ui_take(void)
{
    if (!ui_moves(UI_POSTED, UI_RUNNING)) return;
    s_ui.work(s_ui.call);
    __atomic_store_n(&s_ui.state, UI_DONE, __ATOMIC_RELEASE);
}

bool session_on_ui(session_work_t *work, local_edit_call_t *call)
{
    if (!ui_moves(UI_IDLE, UI_CLAIMED)) return false;
    s_ui.work = work;
    s_ui.call = call;
    __atomic_store_n(&s_ui.state, UI_POSTED, __ATOMIC_RELEASE);
    for (int waited = 0; !ui_moves(UI_DONE, UI_IDLE); waited += 10) {
        if (waited >= UI_WAIT_MS && ui_moves(UI_POSTED, UI_IDLE)) return false;   /* never started; one that did is waited for */
#ifdef ESP_PLATFORM
        usleep(10000);
#else
        ui_take();   /* the host test has one thread */
#endif
    }
    return true;
}

/* --- connections --- */

/* Every byte is looked at, so the time taken says nothing about how much was right. */
static bool same_token(const char *kept, const char *given)
{
    if (!kept[0] || strlen(given) != LOCAL_EDIT_TOKEN - 1) return false;
    unsigned different = 0;
    for (size_t at = 0; at < LOCAL_EDIT_TOKEN - 1; at++) different |= (unsigned) (kept[at] ^ given[at]);
    return different == 0;
}

static int login_of(const char *token)
{
    for (int slot = 0; slot < LOGINS; slot++)
        if (same_token(s_login[slot].token, token)) return slot;   /* one past its time is gone with the next pass */
    return -1;
}

bool session_known(const char *token)
{
    int slot = login_of(token);
    if (slot >= 0) s_login[slot].seen = now();
    return slot >= 0;
}

void session_connect(local_edit_call_t *call)
{
    if (!local_edit_on()) return local_edit_refuse(call, 503, "Local editing was turned off");
    if (local_edit_resting()) return local_edit_refuse(call, 429, "five wrong codes: wait a minute");
    if (!local_edit_code_ok(call->code)) return local_edit_refuse(call, 401, "wrong code: ask the person again");
    int slot = 0;   /* a free one (never heard of), else the one unheard of the longest: the person just gave a new code away */
    for (int other = 1; other < LOGINS; other++)
        if (s_login[other].seen < s_login[slot].seen) slot = other;
    for (size_t word = 0; word < 4; word++)
        snprintf(s_login[slot].token + word * 8, 9, "%08x", (unsigned) esp_random());
    s_login[slot].seen = now();
    s_login[slot].until = now() + LOGIN_SECONDS * SECOND;
    card_for_a_while();
    local_edit_say(call, 200, "{\"token\":\"%s\",\"seconds\":%d}", s_login[slot].token, LOGIN_SECONDS);
}

void session_disconnect(local_edit_call_t *call)
{
    memset(&s_login[login_of(call->token)], 0, sizeof s_login[0]);   /* known: the route asked */
    local_edit_ok(call);
}

/* --- the trial --- */

/* Takes a trial that is over out of storage: here, because a removal gives the app's bytes back, which is the UI task's. */
static void tidy(void)
{
    if (s_busy != FREE || !s_dirty || s_trial.length || s_ask.state == ASK_WAITING) return;
    char why[96];
    char byte;
    s_dirty = cap_plugins_remove(LOCAL_EDIT_TRIAL, why, sizeof why) != ESP_OK
        && cap_plugins_read(LOCAL_EDIT_TRIAL, 0, &byte, 1) >= 0;   /* still there: storage was busy, and the next pass tries again */
}

static bool trial_lent(void) { return !strcmp(plug_loan_id(), LOCAL_EDIT_TRIAL); }

static bool asks_for_app(void) { return s_ask.kind == ASK_APP || s_ask.kind == ASK_REPLACE_APP; }
static bool asked_about(void) { return s_ask.state == ASK_WAITING && s_ask.kind != ASK_REMOVE; }

/* The trial off the glass and, unless the person is being asked about it, over. */
static void trial_left(void)
{
    s_trial.up = false;
    if (s_busy == FREE && !asked_about()) s_trial.length = 0;
}

/* What was on the glass before the trial, again. */
static void trial_end(void)
{
    bool up = s_trial.up;
    trial_left();
    s_trial.program = false;
    if (!up) return;
    if (s_trial.before[0]) {
        plug_leave_front();
        if (!plug_open(s_trial.before)) plug_home();
    } else if (s_trial.from_page) {
        plug_leave_front();
        plug_open(LOCAL_EDIT_ID);
    } else {
        plug_back(true);
    }
}

/* The stored trial onto the glass; false, and the old screen back, when it made none. */
static bool trial_shows(local_edit_call_t *call)
{
    if (plug_loan_id()[0]) plug_leave_front();   /* the runtime lends one at a time */
    const char *report = "";
    s_trial.up = true;   /* trial_end() goes back also when nothing was opened */
    const plug_entry_t *host = plug_open(LOCAL_EDIT_TRIAL);
    if (host && !strcmp(host->id, LOCAL_EDIT_ID) && plug_render_result(&report) == ESP_OK) {
        local_edit_say(call, 200, "{\"ok\":true,\"seconds\":%ld,\"made\":{%s}}", call->seconds, report);
        return true;
    }
    local_edit_say(call, 422, "{\"error\":\"not shown: see /api/check, or memory ran short\",\"made\":{%s}}", report);
    trial_end();
    return false;
}

static bool id_fits(const char *id)
{
    size_t length = strlen(id);
    return length && length < CAP_PLUGINS_ID_LEN && id[0] != '.' && strspn(id, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") == length;
}

/* Whether a design may be stored as `id`; else the answer is said. */
static bool id_free(local_edit_call_t *call)
{
    if (!id_fits(call->id)) local_edit_refuse(call, 400, BAD_ID);
    else if (plug_is_built_in(call->id)) local_edit_refuse(call, 409, "a built-in app has that name");
    else return true;
    return false;
}

void session_try(local_edit_call_t *call)
{
    if (!local_edit_body_fits(call, LOCAL_EDIT_MAX)) return;
    if (call->id[0] && !id_free(call)) return;
    if (asking()) return local_edit_refuse(call, 409, ASKED);
    if (s_busy != FREE) return local_edit_refuse(call, 503, BUSY);
    if (!s_trial.up) {   /* one trial after the other: still what was there before the first */
        snprintf(s_trial.before, sizeof s_trial.before, "%s", plug_loan_id());
        s_trial.from_page = local_edit_in_front();
    }
    s_dirty = true;
    s_busy = UPLOADING;
    if (trial_lent()) plug_leave_front();   /* storage takes no new bytes for a design that is being read */
}

void session_tried(local_edit_call_t *call)
{
    s_busy = FREE;
    bool again = s_trial.up;
    if (call->stored && !session_known(call->token)) {   /* ended at the panel meanwhile: nothing shows for nobody */
        call->stored = false;
        local_edit_refuse(call, 401, "not connected any more");
    }
    if (!call->stored && call->replaced) {   /* and the one before it is gone too */
        s_trial.length = 0;
        return trial_end();
    }
    if (!call->stored) {
        s_trial.up = false;
        if (again && s_trial.length) trial_shows(call);
        return;
    }
    s_trial.length = call->bytes;
    snprintf(s_trial.id, sizeof s_trial.id, "%s", call->id[0] ? call->id : "trial");
    call->seconds = call->seconds < 0 || call->seconds > TRIAL_SECONDS ? TRIAL_SECONDS
                  : call->seconds < TRIAL_LEAST ? TRIAL_LEAST : call->seconds;
    s_trial.until = now() + (uint32_t) call->seconds * SECOND;
    s_trial.program = call->program;
    memset(&s_ask, 0, sizeof s_ask);
    if (s_trial.program) {
        s_trial.up = false;
        if (again) plug_back(true);   /* the old trial went, and nothing of this one shows */
        return local_edit_say(call, 200, "{\"ok\":true,\"held\":\"an app is not shown before it is kept\"}");
    }
    if (trial_shows(call)) card_for_a_while();
}

void session_state(local_edit_call_t *call)
{
    if (!s_trial.up || !trial_lent()) return local_edit_refuse(call, 409, NO_TRIAL);
    plug_patch_doc(call->values);   /* which frees them */
    call->values = NULL;
    local_edit_ok(call);
}

/* What a tap, a drag or a field of the trial sent; a program reads the last ones in the status. */
void session_event(const char *verb, const char *from, const char *value, bool cut)
{
    if (!s_trial.up) return;
    char event[36], who[24], text[PRESS_ROOM];
    cut |= plug_escape(event, sizeof event, verb) < strlen(verb);
    cut |= plug_escape(who, sizeof who, from ? from : "") < strlen(from ? from : "");
    snprintf(text, sizeof text, "\"event\":\"%s\",\"from\":\"%s\",\"value\":%s%s", event, who, value ? value : "null", cut ? ",\"cut\":true" : "");
    log_press(text);
}

/* --- questions --- */

/* Bytes of the stored entry, 0 for none; a trial is not listed, so it is none. */
static uint32_t stored_bytes(const char *id)
{
    cap_plugins_entry_t entries[CAP_PLUGINS_MAX];
    size_t count = cap_plugins_installed(entries, CAP_PLUGINS_MAX);
    while (count-- > 0)
        if (count < CAP_PLUGINS_MAX && !strcmp(entries[count].id, id)) return entries[count].length;
    return 0;
}

/* Whether the entry the call names is stored; else the answer is said. */
static bool names_stored(local_edit_call_t *call)
{
    if ((call->length = stored_bytes(call->id))) return true;
    local_edit_refuse(call, 404, "nothing stored has that name");
    return false;
}

static void ask_person(ask_kind_t kind, const char *id)
{
    memset(&s_ask, 0, sizeof s_ask);
    s_ask.kind = kind;
    s_ask.state = ASK_WAITING;
    snprintf(s_ask.id, sizeof s_ask.id, "%s", id);
    s_keep_from = now() + PRESS_AFTER;
    s_ask.until = now() + ASK_SECONDS * SECOND;
}

static ask_kind_t keep_kind(const char *id)
{
    return stored_bytes(id) ? s_trial.program ? ASK_REPLACE_APP : ASK_REPLACE : s_trial.program ? ASK_APP : ASK_KEEP;
}

/* The question to the person, when one may be asked now. */
static void ask_for(local_edit_call_t *call, ask_kind_t kind)
{
    if (asking()) return local_edit_refuse(call, 409, ASKED);
    if (now() < s_asks_from) return local_edit_refuse(call, 429, "refused or unanswered: wait a minute, ask the person");
    ask_person(kind, call->id);
    local_edit_say(call, 202, "{\"ok\":true,\"question\":\"%s\"}", ASKED);
}

void session_publish(local_edit_call_t *call)
{
    if (!s_trial.length) return local_edit_refuse(call, 409, NO_TRIAL);
    if (!id_free(call)) return;
    if (!stored_bytes(call->id) && cap_plugins_installed(NULL, 0) >= CAP_PLUGINS_MAX - 1)   /* storage holds the new one beside the trial and the old ones */
        return local_edit_refuse(call, 507, "no room: have one removed first");
    ask_for(call, keep_kind(call->id));
}

void session_remove(local_edit_call_t *call)
{
    if (names_stored(call)) ask_for(call, ASK_REMOVE);
}

static int pull_trial(void *context, void *out, size_t room)
{
    uint32_t *at = context;
    long piece = cap_plugins_read(LOCAL_EDIT_TRIAL, *at, out, room);
    if (piece > 0) *at += (uint32_t) piece;
    return (int) piece;
}

/* On the worker: the storage blocks. The UI task leaves s_trial and s_ask alone while the state is ASK_WORKING. */
static void work(void *unused)
{
    (void) unused;
    uint32_t at = 0;
    esp_err_t result = cap_plugins_put(s_ask.id, asks_for_app() ? "python" : "document", (uint32_t) s_trial.length, pull_trial, &at, s_ask.why, sizeof s_ask.why);
    __atomic_store_n(&s_ask.finished, result == ESP_OK ? 1 : -1, __ATOMIC_RELEASE);
}

static void ask_over(ask_state_t state, const char *why)
{
    s_ask.state = state;
    if (state == ASK_REFUSED || state == ASK_NOBODY) s_asks_from = now() + NO_REST;
    if (s_busy == KEEPING) s_busy = FREE;
    if (why) snprintf(s_ask.why, sizeof s_ask.why, "%s", why);
    if (!s_trial.up && !s_trial.program) s_trial.length = 0;
    if (s_ask.why[0]) card_for_a_while();   /* said on the glass too */
}

static void keep_pressed(void)
{
    if (s_ask.state == ASK_WORKING) return;
    if (s_ask.state != ASK_WAITING) {   /* the sheet's own Keep */
        if (!s_trial.up) return;
        ask_person(keep_kind(s_trial.id), s_trial.id);
        if (s_ask.kind == ASK_REPLACE || s_ask.kind == ASK_REPLACE_APP) return;   /* asks first: it overwrites */
    }
    if (s_busy != FREE) return ask_over(ASK_FAILED, BUSY);
    s_ask.state = ASK_WORKING;
    s_busy = KEEPING;
    if (s_ask.kind == ASK_REMOVE) {
        local_edit_forget(s_ask.id);
        s_ask.finished = cap_plugins_remove(s_ask.id, s_ask.why, sizeof s_ask.why) == ESP_OK ? 1 : -1;
    } else if (!plug_submit(work, NULL)) ask_over(ASK_FAILED, BUSY);
}

static void work_done(void)
{
    int finished = __atomic_load_n(&s_ask.finished, __ATOMIC_ACQUIRE);
    if (s_ask.state != ASK_WORKING || !finished) return;
    if (finished < 0) return ask_over(ASK_FAILED, NULL);
    s_ask.why[0] = '\0';
    ask_over(ASK_DONE, NULL);
    if (s_ask.kind != ASK_REMOVE) {
        s_trial.program = false;
        s_trial.length = 0;   /* kept under its name now */
        local_edit_show(s_ask.id, true);
    }
}

/* --- the sheet over the app --- */

static long seconds_left(uint32_t until) { return until > now() ? (long) ((until - now()) / SECOND) + 1 : 0; }

bool session_verb(const char *verb)
{
    if (strncmp(verb, PLUG_VERB_OVER, sizeof PLUG_VERB_OVER - 1)) return false;
    verb += sizeof PLUG_VERB_OVER - 1;
    if (!strcmp(verb, "keep") && now() < s_keep_from) return true;
    s_card_until = 0;
    bool open = s_card;
    s_card = false;
    if (!strcmp(verb, "more")) {   /* the tab, and the sheet's Close */
        s_card = !open;
    } else if (!strcmp(verb, "keep")) {
        keep_pressed();
    } else if (!strcmp(verb, "no")) {   /* to the question, or to the trial */
        if (s_ask.state == ASK_WAITING) ask_over(ASK_REFUSED, NULL);
        else if (s_busy == FREE) trial_end();
    } else if (!strcmp(verb, "end")) {
        session_end_all();
    }
    return true;
}

void session_end_all(void)
{
    memset(s_login, 0, sizeof s_login);
    s_card = false;
    if (s_ask.state == ASK_WAITING) s_ask.state = ASK_REFUSED;
    if (s_busy == FREE) trial_end();
    else s_trial.until = 0;   /* as soon as it may */
}

/* The panel's language setting; an image without it speaks English. */
__attribute__((weak)) const char *plug_language(void);
static bool german(void)
{
    const char *tag = plug_language ? plug_language() : NULL;
    return tag && tag[0] == 'd' && tag[1] == 'e';
}

static void sheet_draw(void)
{
    static char drawn[300];
    char state[sizeof drawn] = "";
    bool connected = false;
    for (size_t slot = 0; slot < LOGINS; slot++) {
        connected |= s_login[slot].token[0];
    }
    if (asking() || s_trial.up || connected || s_card) {
        int open = asking() ? 2 : s_card;
        long left = open ? seconds_left(s_trial.until) : 0;   /* closed, nothing of it shows */
        char why[2 * sizeof s_ask.why];
        plug_escape(why, sizeof why, s_ask.state == ASK_WORKING ? "Saving" : s_ask.state == ASK_FAILED ? s_ask.why : "");
        bool de = german();
        snprintf(state, sizeof state, "{\"k\":%d,\"t\":%d,\"left\":\"%ld:%02ld\",\"n\":\"%s\",\"de\":%d,\"ask\":%d,\"app\":\"%s\",\"said\":\"%s\"}", open,
                 s_trial.up, left / 60, left % 60, asking() ? s_ask.id : s_trial.id, de, s_ask.kind, asks_for_app() ? de ? " App" : " app" : "", why);
    }
    if (!strcmp(state, drawn)) return;
    plug_over(SHEET, state[0] ? state : NULL);
    memcpy(drawn, state, sizeof drawn);   /* also after a refusal: tried again when something moves, not at every pass */
}

static void logins_expire(void)
{
    for (size_t slot = 0; slot < LOGINS; slot++)
        if (s_login[slot].token[0] && now() >= s_login[slot].until) memset(&s_login[slot], 0, sizeof s_login[slot]);
}

void session_service(void)
{
    work_done();
    if (s_trial.up && s_busy != UPLOADING && !trial_lent()) trial_left();   /* the person went elsewhere */
    ui_take();   /* after that, so that no call acts on another app's screen */
    tidy();
    logins_expire();
    if (s_ask.state == ASK_WAITING && now() >= s_ask.until) ask_over(ASK_NOBODY, NULL);
    if ((s_trial.up || (s_trial.program && !asked_about())) && s_busy == FREE && now() >= s_trial.until) trial_end();   /* what is asked about stays in storage */
    if (s_card && s_card_until && now() >= s_card_until) s_card = false;
    sheet_draw();
}

/* --- answers --- */

void session_show(local_edit_call_t *call)
{
    if (!names_stored(call)) return;
    if (s_busy != FREE) return local_edit_refuse(call, 503, BUSY);
    if (local_edit_show(call->id, false)) local_edit_ok(call);
    else local_edit_refuse(call, 422, "it did not open");
}

void session_stop(local_edit_call_t *call)
{
    if (s_busy != FREE) return local_edit_refuse(call, 503, BUSY);
    if (s_trial.up) trial_end();
    else plug_home();
    local_edit_ok(call);
}

/* The next bytes of the stored entry, on the server's task; one that is replaced meanwhile is not sent as if it were whole: asked
 * after the read, so that a change during it counts. */
static void file_more(local_edit_call_t *call)
{
    long got = cap_plugins_read(call->id, call->at, call->out, LOCAL_EDIT_ANSWER);
    call->broken = got < 0 || call->run != cap_plugins_stamp();
    if (got <= 0) call->more = NULL;
    else call->at += (uint32_t) (call->length = (size_t) got);
}

void session_file(local_edit_call_t *call)
{
    call->run = cap_plugins_stamp();
    if (!names_stored(call)) return;
    unsigned char start[2] = { 0, 0 };
    cap_plugins_read(call->id, 0, start, sizeof start);
    call->compressed = start[0] == 0x1f && start[1] == 0x8b;
    call->status = 200;
    call->more = file_more;
}

#if LOCAL_EDIT_TREE
/* Whole rows from row `at` on, as many as fit one piece. */
static bool tree_row(void *context, const char *text, size_t length)
{
    local_edit_call_t *call = context;
    if (call->until) return call->until--, true;
    if (call->length + length >= LOCAL_EDIT_ANSWER) return false;
    memcpy(call->out + call->length, text, length);
    call->length += length;
    call->at++;
    return true;
}

static void tree_more(local_edit_call_t *call)
{
    call->until = call->at;   /* rows to pass over */
    plug_screen_rows(tree_row, call);
    if (!call->length) call->more = NULL;
}

void session_tree(local_edit_call_t *call)
{
    call->status = 200;
    call->type = "application/x-ndjson";
    call->more = tree_more;
    call->on_ui = true;
}
#endif

static void add_facts(local_edit_call_t *call)
{
    char display[160] = "{}", board[40] = "";
    cap_control_display(display, sizeof display);
    cap_control_board(board, sizeof board);
    local_edit_add(call, "{\"board\":\"%s\",\"firmware\":\"%s\",\"display\":%s,\"memory\":{\"free\":%u,\"psram_free\":%u},\"python\":%d", board,
        esp_app_get_description()->version, display, (unsigned) heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
        (unsigned) heap_caps_get_free_size(MALLOC_CAP_SPIRAM), local_edit_python());
}

/* What a program that asks for `/` reads first. */
void session_start(local_edit_call_t *call)
{
    call->status = 200;
    call->type = "text/plain";
    local_edit_add(call, "A LumiLang touch panel a coding agent can make designs for. It is:\n");
    add_facts(call);
    local_edit_add(call, "}\nHow: curl --compressed http://%s/agents.md\n", call->host);
}

/* The script's log, as far as one piece takes it. */
static void status_log(local_edit_call_t *call)
{
    size_t room = LOCAL_EDIT_ANSWER - 4;
    size_t taken = call->held ? plug_escape(call->out, room, call->held + call->at) : 0;
    call->length = strlen(call->out);
    call->at += (uint32_t) taken;
    if (call->held && call->held[call->at]) return;
    local_edit_add(call, "\"}");
    call->more = NULL;
}

/* A press a piece, then the script's log, copied as it is now. */
static void status_presses(local_edit_call_t *call)
{
    uint32_t before = call->at;
    const char *press = log_press_after(&call->at);
    if (press) return local_edit_add(call, "%s{\"n\":%u,%s}", before ? "," : "", (unsigned) call->at, press);
    local_edit_add(call, "],\"log\":\"");
    call->held = local_edit_script_log();
    call->at = 0;
    call->more = status_log;
}

/* The stored entries in one piece, so the list is one moment's. */
static void status_files(local_edit_call_t *call)
{
    cap_plugins_entry_t entries[CAP_PLUGINS_MAX];
    size_t count = cap_plugins_installed(entries, CAP_PLUGINS_MAX);
    local_edit_add(call, ",\"files\":[");
    for (size_t index = 0; index < count && index < CAP_PLUGINS_MAX; index++)
        local_edit_add(call, "%s{\"id\":\"%s\",\"bytes\":%u}", index ? "," : "", entries[index].id, (unsigned) entries[index].length);
    local_edit_add(call, "],\"events\":[");
    call->more = status_presses;
}

static void status_session(local_edit_call_t *call)
{
    local_edit_add(call, ",\"shown\":\"%s\",\"trial\":", trial_lent() ? "" : plug_loan_id());
    if (s_trial.up) local_edit_add(call, "{\"id\":\"%s\",\"seconds_left\":%ld}", s_trial.id, seconds_left(s_trial.until));
    else local_edit_add(call, "null");
    char why[2 * sizeof s_ask.why];
    plug_escape(why, sizeof why, s_ask.why);
    local_edit_add(call, ",\"question\":");
    if (s_ask.state) local_edit_add(call, "{\"about\":\"%s\",\"id\":\"%s\",\"answer\":\"%s\",\"why\":\"%s\"}", s_ask.kind == ASK_REMOVE ? "remove" : "publish",
                                    s_ask.id, ASK_STATE[s_ask.state], why);
    else local_edit_add(call, "null");
    call->more = status_files;
}

static void status_facts(local_edit_call_t *call)
{
    add_facts(call);
    call->more = status_session;
}

void session_status(local_edit_call_t *call)
{
    call->status = 200;
    call->more = status_facts;
    call->on_ui = true;
}
