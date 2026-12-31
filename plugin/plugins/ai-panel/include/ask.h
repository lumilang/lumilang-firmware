#pragma once
/* @req SEC-44 @req SEC-71. Whether a design of an AI is shown: the question to the person, "Always show for", Undo and every end of them.
 * CONTRACT.md, section 4, "A person at the panel decides what is shown". Pure, and the UI task's alone; the caller judges a design with
 * design_gate() before it comes here, draws, and lets no press through that was not made on the glass. */
#include "grant.h"

#define ASK_AGENT 33
#define ASK_NAME (40 * 4 + 1)        /* values.json: shown_name_max, in UTF-8 */

/* A design, in one piece of the heap that the caller makes and `drop` frees. The last two are set here. */
typedef struct {
    uint32_t session, number;        /* of the request, to answer it */
    char agent[ASK_AGENT], ai[ASK_NAME], name[ASK_NAME];
    uint8_t hash[32];
    void *document;
    bool approved;                   /* drawn without a question */
    bool still;                      /* its approval ended: it takes no state and sends nothing */
} ask_design_t;

typedef struct {
    grant_clock_t clock;
    uint32_t ms;                     /* since the panel started */
    bool access;                     /* the account's access is GRANT_LIVE */
} ask_now_t;

/* None of them calls back into ask_…(). While the question's page is seen, `draw` and `home` change what lies under it. */
typedef struct {
    bool (*free)(void *context);                                      /* no page of the panel, other app or recent touch has the glass */
    bool (*draw)(void *context, const ask_design_t *design);          /* false: no memory, and what was there stays */
    void (*home)(void *context);
    void (*page)(void *context, const ask_design_t *design);                /* the question's page; NULL: it goes */
    void (*drop)(void *context, ask_design_t *design);
    void (*answer)(void *context, const ask_design_t *design, const char *why);   /* NULL: it is shown */
    void (*asking)(void *context, const ask_design_t *design);
    void (*undone)(void *context, const ask_design_t *design);
    void (*changed)(void *context);                                   /* the approval did: `status` */
    bool (*store)(void *context, const grant_t *approval, const char *agent);
} ask_calls_t;

typedef struct {
    uint32_t until;                  /* in seconds the panel runs */
    uint8_t row;                     /* noes one after the other */
} ask_rest_t;

typedef struct {
    const ask_calls_t *calls;
    void *context;
    const grant_t *access;           /* the account's: no approval outlasts it */
    grant_t approval;                /* as stored, and */
    char agent[ASK_AGENT];           /* whose it is */
    ask_design_t *waits, *shown, *before;
    bool page;                       /* the question can be seen */
    bool timed;                      /* `due` counts */
    uint32_t page_ms, shown_ms, due;
    ask_rest_t questions, own;       /* own: of the connection with the approval */
} ask_t;

typedef enum { ASK_NOT_NOW, ASK_SHOW, ASK_ALWAYS } ask_press_t;

/* Takes the design, whatever comes of it. */
void ask_screen(ask_t *ask, const ask_now_t *now, ask_design_t *design);
/* Whether this connection's values may go into the design that is shown. */
bool ask_state(ask_t *ask, const ask_now_t *now, const char *agent);
/* `clear`; false: nothing of it was shown. */
bool ask_clear(ask_t *ask, const ask_now_t *now, const char *agent);
/* `end-approval`; false: storage does not have the end yet. */
bool ask_end_approval(ask_t *ask, const ask_now_t *now, const char *agent);
/* A press on the question's page that began at `began_ms`; `days`: for ASK_ALWAYS. False: it does not count, and the question stands. */
bool ask_press(ask_t *ask, const ask_now_t *now, ask_press_t press, uint8_t days, uint32_t began_ms);
void ask_undo(ask_t *ask, const ask_now_t *now);
/* "End now". */
void ask_end(ask_t *ask, const ask_now_t *now);
/* Off, Unpair, the end of the access: the question, the approval and every design go. */
void ask_over(ask_t *ask, const ask_now_t *now);
/* The session ended: the question goes, and nobody is told. */
void ask_session_over(ask_t *ask);
/* The person opened the AI page: the panel asks again. */
void ask_welcome(ask_t *ask);
/* What a tap in the design is sent as; NULL: it is not sent. */
const ask_design_t *ask_input(ask_t *ask, const ask_now_t *now);
/* Once a second, and when the glass becomes free. */
void ask_tick(ask_t *ask, const ask_now_t *now);
