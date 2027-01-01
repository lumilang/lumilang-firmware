/* Local editing: the app (local_edit.c), what a connected program may do (local_edit_session.c), the log it reads
 * (local_edit_log.c) and the HTTP server (local_edit_http.c). @req PLG-186 @req PLG-198 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cap_plugins.h"
#include "plug.h"

#define LOCAL_EDIT_ID       "local-edit"
#define LOCAL_EDIT_MAX      131072u  /* of one upload; it goes to storage a piece at a time, none of it held */
#define LOCAL_EDIT_TRIAL    ".trial"   /* what a design on trial is stored under; cap_plugins_installed() lists no such name */
#define LOCAL_EDIT_TOKEN    33u      /* 128 bits as hex, and its NUL */

/* --- the app (UI task, unless said) */
bool local_edit_on(void);
const char *local_edit_code(void);
/* Whether `code` is the one on the glass, which is then used up; a fifth miss in a row draws a new one too. */
bool local_edit_code_ok(const char *code);
/* A minute after the fifth miss in a row: no code is taken. */
bool local_edit_resting(void);
bool local_edit_in_front(void);          /* the page of this app, not a document on loan, is on the glass */
bool local_edit_has_script(const uint8_t *bytes, size_t length);
/* Opens a stored entry; false: home, as it did not open. `keep`: it opens again after a restart, which only a press at the panel decides. */
bool local_edit_show(const char *id, bool keep);
void local_edit_forget(const char *id);  /* before it is removed: off the glass, and no longer what a restart opens */
bool local_edit_python(void);           /* this image runs Python apps */
char *local_edit_script_log(void);      /* the script's printed lines and its last report, masked; the caller frees it; NULL: none, or no memory */

/* --- one request and its answer: the server's task reads the one and sends the other, the UI task does what it asks */
#define LOCAL_EDIT_ANSWER 600u   /* one piece of an answer; the log and the status are sent in as many as they take */
#define LOCAL_EDIT_BUSY "busy, ask again"
typedef struct local_edit_call {
    /* as the server read it; every text is "" when absent */
    const char *method;   /* GET, POST or OPTIONS */
    const char *path;     /* without the query */
    const char *id;
    const char *token;    /* Authorization: Bearer */
    const char *code;     /* X-Pairing */
    const char *origin;   /* Origin */
    const char *host;     /* Host */
    const char *accept;   /* Accept */
    long seconds;         /* -1 when absent */
    const char *since;    /* where a reader of the log goes on */
    uint32_t bytes;       /* the body's length */
    cap_plugins_pull_t pull;
    void *context;
    plug_doc_t *values;   /* a state's, read */
    bool stored, program; /* the trial lies in storage; it names a script */
    bool replaced;        /* what was on trial before is gone from storage */
    size_t index;         /* of the route */
    /* the answer */
    int status;
    const char *type;
    char *out;            /* LOCAL_EDIT_ANSWER bytes, the caller's */
    const char *page;     /* instead of `out`: bytes of the image */
    size_t length;
    bool compressed;      /* gzip: Content-Encoding says so */
    bool allowed_site;    /* the one site a browser may call from: the CORS headers */
    char head[32];        /* more lines of the head */
    /* An answer in pieces: `more` writes the next one to `out` and is NULL after the last; the connection is held open for none of
     * the UI task's time. `broken`: what comes is not whole, so the connection is cut, which the reader sees. */
    void (*more)(struct local_edit_call *call);
    bool on_ui, broken;
    uint32_t at, until, run;   /* how far it is */
    char *held;           /* the script's log while it is sent; freed with the call */
} local_edit_call_t;

/* Status and text of an answer, as printf; `status` 0 writes nothing. */
void local_edit_say(local_edit_call_t *call, int status, const char *format, ...) __attribute__((format(printf, 3, 4)));
void local_edit_ok(local_edit_call_t *call);
/* Appends to `out`; what does not fit makes the answer `broken`. */
void local_edit_add(local_edit_call_t *call, const char *format, ...) __attribute__((format(printf, 2, 3)));
/* The next piece into `out`; false after the last, or when the answer broke. The server's task. */
bool local_edit_more(local_edit_call_t *call);
bool local_edit_body_fits(local_edit_call_t *call, uint32_t most);   /* false: the answer is said */
void local_edit_refuse(local_edit_call_t *call, int status, const char *why);

/* --- connections, trials and questions: the UI task, each pass and each event of the document on trial */
void session_service(void);
void session_end_all(void);
void session_event(const char *verb, const char *from, const char *value, bool cut);   /* `value` JSON, or NULL; `cut`: it was longer */
bool session_verb(const char *verb);     /* one of the panel's own sheet over the app; false for any other */

/* Runs `work` on the UI task and waits; false when it was too busy to take it, and then it never runs. The server's task. */
bool session_on_ui(void (*work)(local_edit_call_t *call), local_edit_call_t *call);
bool session_known(const char *token);   /* a connection's, and it lives */

/* The calls. One that leaves `status` 0 lets the server's part go on. */
typedef void session_work_t(local_edit_call_t *call);
session_work_t session_start, session_connect, session_disconnect, session_status, session_file, session_log, session_tree;
session_work_t session_try;        /* before the upload: whether one may be stored now */
session_work_t session_tried;      /* and after it: shows what was stored */
session_work_t session_state, session_publish, session_remove, session_show, session_stop;

/* --- the log and the presses: nothing held while local editing is off. The UI task. */
#define PRESS_ROOM 148u
void log_keep(bool on);
void log_mask(char *text);               /* takes what announces a secret, and what SEC-70 marks, out of `text` */
void log_press(const char *text);        /* the members of a JSON object, shorter than PRESS_ROOM */
const char *log_press_after(uint32_t *number);   /* the oldest one kept after `number`, which moves to it; NULL: none */

/* --- the server, for the app */
/* False when it could not start. */
bool local_edit_serve(void);
/* Waits for the server's task, which may wait for the UI task: never called there. */
void local_edit_serve_end(void);
#define LOCAL_EDIT_HEAD_US 5000000LL   /* for a whole request's head, however it trickles in: it holds the only task */
#define LOCAL_EDIT_NEXT_US 1000000LL   /* and after one that never came whole, so that several in a row hold it little longer */
typedef struct { int64_t begun; bool hurry; } local_edit_head_t;   /* begun: since when it is read, 0 once it came whole */
/* At each read of a head, `first` at its first: false once its time is over or Local editing is off. */
bool local_edit_head_goes_on(local_edit_head_t *head, bool first, int64_t now);
/* The panel's IPv4 address as text, or "" with none. */
void local_edit_address(char *out, size_t room);
/* The page for people, or the guide for programs, gzip, as the answer. */
void local_edit_page(local_edit_call_t *call, bool guide);
/* Answers one request; portable, so the host test drives it without a socket. */
void local_edit_route(local_edit_call_t *call);
