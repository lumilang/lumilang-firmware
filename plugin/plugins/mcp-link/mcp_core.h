#pragma once
/* @req SEC-29
 * The panel's side of an AI agent's access: the codes, the exchange that turns one into trust, the trust and its end, and what a trusted
 * service may ask. One thread at a time, no network and no glass of its own: the world below is mcp_link.c's on a panel and
 * plugin/test/mcp_panel_host.c's on a host. Contract: lumilang-interfaces/mcp-panel/CONTRACT.md. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cap_mcp.h"
#include "mcp_frame.h"

typedef enum { MCP_DIAL_NONE, MCP_DIAL_PAIRING, MCP_DIAL_PANELS } mcp_dial_t;

typedef struct {
    mcp_dial_t kind;
    const char *address, *client;   /* "" where the pairing listener's is the build's own */
    const uint8_t *certificate;     /* the panels listener only */
    size_t certificate_length;
    const mcp_key_t *key;
} mcp_call_t;

typedef struct {
    bool (*now)(uint64_t *seconds);          /* false while the panel has no network time */
    uint64_t (*uptime_ms)(void);
    void (*random_fill)(void *bytes, size_t count);
    size_t (*load)(const char *name, void *bytes, size_t room);
    bool (*save)(const char *name, const void *bytes, size_t length);
    void (*erase)(const char *name);
    bool (*dial)(const mcp_call_t *call);    /* replaces the connection there is; mcp_link_up() or mcp_link_down() follows */
    void (*hang_up)(void);
    bool (*send)(const char *topic, const void *bytes, size_t length, int qos);
    /* One HTTPS POST of a JSON body: the answer's status with its body, a text of less than `room`, or 0 when none came. */
    int (*post)(const char *address, const char *body, char *answer, size_t room);
    /* The agent's screen, a new state for it, or (NULL) its removal: the bytes are the caller's. NULL, or why not; mcp_shown() answers
     * later with the same `ticket`, which no other screen of this start had. */
    const char *(*show)(uint32_t ticket, bool state, const char *json, size_t length);
    bool (*screen_up)(void);
    const char *(*run)(const char *line);    /* one control line; NULL, or why not; mcp_replied() brings its answer */
    void (*stop_tools)(unsigned permissions);   /* what ran under these, a bit each, and what it changed on the panel */
    const char *(*fact)(const char *name);   /* "pairing" (its address, "" for none), "board", "fw" */
    void (*size)(int *width, int *height);
    size_t frame_max;
} mcp_world_t;

typedef struct mcp_core mcp_core_t;

/* What was kept is read; NULL on no memory. */
mcp_core_t *mcp_core_open(const mcp_world_t *world);
void mcp_core_close(mcp_core_t *core);

/* Timers: call it at least once a second while mcp_core_busy(). */
void mcp_core_step(mcp_core_t *core);
/* Whether anything runs: a pairing page, a live trust or an owed release. False: nothing to step until a person acts. */
bool mcp_core_busy(const mcp_core_t *core);
void mcp_core_view(const mcp_core_t *core, cap_mcp_view_t *view);

void mcp_link_up(mcp_core_t *core);
void mcp_link_down(mcp_core_t *core, bool refused);
void mcp_link_message(mcp_core_t *core, const char *bytes, size_t length, bool retained);
void mcp_link_delivered(mcp_core_t *core);   /* a QoS 1 message reached the broker */

/* What a person did on the glass; the caller has made sure it was a person. */
void mcp_person(mcp_core_t *core, cap_mcp_act_t act, int permission);
void mcp_input(mcp_core_t *core, const char *id, const char *event, const char *value);
void mcp_shown(mcp_core_t *core, uint32_t ticket, const char *why);       /* why NULL: drawn */
void mcp_replied(mcp_core_t *core, const char *text, bool cut);
bool mcp_code_read(const char *typed, char code[CAP_MCP_CODE_MAX]);
