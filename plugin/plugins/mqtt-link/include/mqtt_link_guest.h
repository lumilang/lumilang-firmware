#pragma once
/* @req PROV-2 @req SEC-36. mqtt-link's guest sessions behind cap_mqtt_join_*(): mqtt_link.c opens it from init() for a
 * panel with no server, or seeks with it for a LAN server that stopped answering, and ticks it on the UI task. */
#include <stdbool.h>
#include <stddef.h>

#include "mqtt_client.h"

#define GUEST_TICK_MS 250

typedef enum {
    GUEST_OPEN,         /* still browsing, reaching or waiting for the answer */
    GUEST_KEPT,         /* a login is kept: mqtt-link dials as itself */
    GUEST_CHANGED,      /* the server proved itself and serves another certificate: only pairing again takes it */
    GUEST_ENDED,        /* nothing open: a seek found no moved server, or was refused */
} guest_result_t;

/* init() found no server: the setup screen may now look for one. False when its state found no heap. */
bool guest_open(void);

/* The kept LAN server did not answer at `uri`: browse for its id, and keep a new address only once the server there
 * proved the kept pairing key. False with no LAN server kept, a guest session open, or no heap. */
bool guest_seek(const char *uri);

/* Once per tick on the UI task while open; `taken` is what plug_take() answered. */
guest_result_t guest_step(const void *taken, size_t taken_size);

/* A server is found and only the panel's id is missing: its key is made now, clock or not. @req UI-212 */
bool guest_awaits_id(void);

/* stop(): the browse rows, the guest session and the window go. */
void guest_close(void);

/* Whether `client` is still dialing, which it is told to give up: destroying it would wait that dial out. */
bool guest_dial_cut(esp_mqtt_client_handle_t client, bool secure);

/* Ends the connection from outside, whatever `client` waits for on it: a message that comes a byte at a time holds the client's lock.
 * From the client's own task alone: elsewhere its socket may be closed by now and its number another's. */
void guest_socket_cut(esp_mqtt_client_handle_t client, bool secure);

/* Each tick, guest or none: the worker ends those on their way out. */
void guest_closing_step(void);

/* From mqtt_link.c, UI task: the panel's id once its key exists, else NULL; the announce a guest sends. */
const char *mqtt_link_panel_id(void);
/* The server's retained dn/lumilang/doc has reached this client: its first design is ready to draw. */
bool mqtt_link_design_heard(void);
const char *mqtt_link_guest_announce(void);
/* Say goodbye to a connected server: one left without holds the panel's session for 90 s and lets no guest of its id in. */
void mqtt_link_leave(void);
