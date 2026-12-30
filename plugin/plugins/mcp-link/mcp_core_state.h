#pragma once
/* mcp_core.c's and mcp_request.c's shared state; nobody else includes it. */
#include "mcp_core.h"
#include "mcp_permission.h"
#include "mcp_values.h"

#define ACCOUNT_MAX 17
#define BROKER_MAX 128
#define CERTIFICATE_MAX 1024
#define CLIENT_MAX 38           /* `pair-`, 32 hex, a NUL */
#define INPUT_SLOTS 4
#define NODE_MAX 48
#define VALUE_MAX 40

/* What outlives a restart, written whole as one blob; `version` 0: nothing is kept. */
typedef struct {
    uint32_t version;
    bool trusted, declined, owes;     /* owes: unpaired, and the service has not heard it */
    uint8_t permissions;
    uint32_t trust;
    uint64_t until, owes_until, asked_at;
    mcp_key_t key;
    uint8_t service_key[MCP_OPEN];
    char pairing[MCP_ID], account[ACCOUNT_MAX], label[CAP_MCP_LABEL_MAX], broker[BROKER_MAX], renewal[BROKER_MAX];
} record_t;

typedef struct {
    bool asked;
    uint64_t asked_ms, shown_ms;
    char nonce[33], name[4], code[CAP_MCP_CODE_MAX];
} window_t;

typedef enum { STAGE_NONE, STAGE_SHARED, STAGE_ASKING, STAGE_ALLOWED } stage_t;

typedef struct {
    stage_t stage;
    bool kept_key;                    /* the account the panel is with already: its key stays */
    uint64_t since_ms, until;
    uint32_t trust;
    char window[33], nonce[33], account[ACCOUNT_MAX], pairing[MCP_ID], label[CAP_MCP_LABEL_MAX], broker[BROKER_MAX], renewal[BROKER_MAX];
    uint8_t service_share[32], secret[64], service_key[MCP_OPEN];
    mcp_key_t key;
} exchange_t;

typedef struct {
    char text[MCP_SESSION];           /* "" until a welcome was taken */
    uint8_t hello[32], up_key[32];
    mcp_key_t once;
    uint32_t sent, taken;
    uint64_t hello_ms;
    size_t hello_tries;
} session_t;

typedef struct {
    char id[NODE_MAX], event[8], value[VALUE_MAX];
    bool waiting;
    uint64_t sent_ms;
} input_t;

struct mcp_core {
    mcp_world_t world;
    record_t record;
    uint32_t hours;                   /* powered since the trust began or was renewed */
    uint64_t hour_ms;
    bool renew, renew_said, key_burned;
    bool ended;                       /* the access ended since the start, and nobody unpaired it here */
    bool unsaved, save_due;           /* a permission's switch was not stored; it was a withdrawal, which is tried again */
    uint64_t save_ms;
    uint64_t certificate_from;        /* when the kept certificate began; 0: unreadable, so due */
    uint64_t certificate_ms;          /* its renewal is asked for no sooner */
    bool certificate_final;           /* the registry will not renew it: only a new code helps */

    cap_mcp_page_t page;
    uint64_t touched_ms, busy_ms, window_again_ms;
    unsigned tries;                   /* exchanges begun since a hand last asked for a code, over every code */
    window_t windows[2];              /* the newest first */
    exchange_t exchange;

    mcp_dial_t dialed;
    bool dialing, up;
    unsigned failures, dropped;
    uint64_t dial_after_ms;
    char client[CLIENT_MAX];
    session_t session;
    uint64_t call_ms;                 /* when a `call` was last answered; 0: never */
    const char *refused;

    uint32_t screen_request, tool_request;   /* waiting for their outcome; 0: none */
    uint32_t screen_ticket;           /* of the last screen handed to the glass */
    uint64_t screen_ms;
    input_t inputs[INPUT_SLOTS];
};

bool core_now(const mcp_core_t *core, uint64_t *now);
void core_refused(mcp_core_t *core, const char *why);
void core_removed(mcp_core_t *core);

void core_hello(mcp_core_t *core);
void core_status(mcp_core_t *core);
void core_frame(mcp_core_t *core, const char *bytes, size_t length);
void core_session_step(mcp_core_t *core);
/* The screen that waits for the glass is answered with why it will not come; its outcome, if one follows, is nobody's. */
void core_screen_drop(mcp_core_t *core, const char *text);
