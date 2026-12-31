/* Local editing's two halves: the app (local_edit.c) and its HTTP server (local_edit_http.c). @req PLG-186 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cap_plugins.h"

typedef enum { LOCAL_EDIT_SHOW, LOCAL_EDIT_STOP } local_edit_verb_t;

/* --- the app, for the server */
bool local_edit_on(void);
const char *local_edit_code(void);
/* Whether `code` is the one on the glass; a fifth miss in a row draws a new one. */
bool local_edit_code_ok(const char *code);
/* A minute after the fifth miss in a row: every API call is refused unread. */
bool local_edit_resting(void);
/* Leaves a show or stop for the UI task; false while the last one is not taken. Any task. */
bool local_edit_ask(local_edit_verb_t verb, const char *id);
size_t local_edit_json_text(char *out, size_t room, const char *text, size_t length);
size_t local_edit_status(char *out, size_t room);

/* --- the server, for the app */
/* Starts or stops it; false when it could not start. */
bool local_edit_serve(bool on);
/* The panel's IPv4 address as text, or "" with none. */
void local_edit_address(char *out, size_t room);

/* One request as the server read it; every text is "" when absent. */
typedef struct {
    const char *method;   /* GET, POST or OPTIONS */
    const char *path;     /* without the query */
    const char *id;
    const char *kind;
    const char *code;     /* X-Pairing */
    const char *origin;   /* Origin */
    const char *host;     /* Host */
    uint32_t bytes;       /* the body's length */
    cap_plugins_pull_t pull;
    void *context;
} local_edit_request_t;

typedef struct {
    int status;
    const char *type;
    char *body;           /* text into `room`, or the heap when `owned` (the caller frees it) */
    size_t room;
    size_t length;
    bool owned;
    bool compressed;   /* gzip: Content-Encoding says so */
    const char *allow_origin;   /* the CORS origin to answer, or NULL */
} local_edit_reply_t;

/* The page, gzip, into `reply`. */
void local_edit_page(local_edit_reply_t *reply);
/* Answers one request; portable, so the host test drives it without a socket. */
void local_edit_route(const local_edit_request_t *request, local_edit_reply_t *reply);
