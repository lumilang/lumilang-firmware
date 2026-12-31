#pragma once
/* @req SEC-45. The panel's connection to the panel entry: CONTRACT.md, section 1. Its MQTT client's task only queues what comes, and one job at a
 * time on the firmware's worker is the one task link.h asks for. The UI task calls everything here but wire_session(),
 * from this plugin's own entry points: the job is asked for and waited for as the plugin that is current. */
#include "link.h"

typedef struct {
    const char *uri;                        /* wss:// */
    const char *panel, *password;           /* user and client id; the entry's password */
} wire_login_t;

typedef enum { WIRE_CLOSED, WIRE_DIALS, WIRE_REFUSED, WIRE_UP, WIRE_OPEN } wire_state_t;   /* refused: the entry does not know the login. open: a session stands */

/* What is given must outlive the connection. `calls` run on the worker, their `send` is not used. `max`: the largest message taken. The queue
 * holds one such message and one part more; what comes above it is dropped, as if it got lost, and the log says so. */
bool wire_open(const wire_login_t *login, const session_ends_t *known, const link_calls_t *calls, void *context, size_t max);
/* Each tick; `now`: network time, 0 without it. */
void wire_step(uint32_t now);
wire_state_t wire_state(void);
/* The session a message came in, for a callback to keep with it; what is said to another one is dropped. */
uint32_t wire_session(void);
/* False: no room, or no connection. */
bool wire_say(uint32_t session, const char *kind, const char *payload);
/* A question of that session opened or closed (link.h: busy). */
void wire_busy(uint32_t session, bool busy);
/* Ends in the background: wire_step() goes on until wire_state() is WIRE_CLOSED. */
void wire_close(void);
