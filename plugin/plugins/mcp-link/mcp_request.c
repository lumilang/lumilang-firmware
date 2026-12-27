/* @req SEC-29. The signed exchange that opens a connection, the requests that come over it and what the panel sends back. */
#include "mcp_core_state.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_pair.h"
#include "hex_text.h"
#include "json_pick.h"

static const int HELLO_RETRY_S[] = MCP_HELLO_RETRY_S;
/* Longer than the app lets a screen wait for its turn, and still inside the service's own wait. */
#define SCREEN_OUTCOME_MS 18000
#define HELLO_RETRIES (sizeof HELLO_RETRY_S / sizeof HELLO_RETRY_S[0])

/* One signed frame, sealed when it is in a session; its text's hash into `hash` when asked. */
static bool frame_send(mcp_core_t *core, const char *kind, const char *payload, uint8_t *hash)
{
    session_t *session = &core->session;
    char id[MCP_ID], topic[8 + MCP_ID];
    uint64_t now;
    bool inside = strcmp(kind, "hello") != 0;
    size_t room = strlen(payload) + MCP_FRAME_HEAD + 1;
    char *frame = core->up && core_now(core, &now) && mcp_key_id(core->record.key.open, id) ? malloc(room) : NULL;
    if (!frame) {
        return false;
    }
    const mcp_ends_t ends = {.panel = id, .pairing = core->record.pairing, .session = inside ? session->text : ""};
    uint32_t sequence = inside ? ++session->sent : 0;
    size_t length = mcp_frame_make(&core->record.key, true, &ends, sequence, now + MCP_FRAME_DEFAULT_EXPIRY_S, kind, payload, frame, room);
    snprintf(topic, sizeof topic, "mcp/%s/up", id);
    bool sent = length && (!hash || join_sha256(frame, length, hash));
    if (sent && inside && MCP_ENCRYPT_UP) {
        uint8_t *sealed = malloc(length + MCP_SEAL_HEAD);
        size_t sealed_length = sealed ? mcp_seal(session->up_key, &ends, sequence, frame, length, sealed, length + MCP_SEAL_HEAD) : 0;
        sent = sealed_length && core->world.send(topic, sealed, sealed_length, 0);
        free(sealed);
    } else if (sent) {
        sent = core->world.send(topic, frame, length, 0);
    }
    free(frame);
    return sent;
}

/* --- opening */

void core_hello(mcp_core_t *core)
{
    session_t *session = &core->session;
    uint8_t random[16];
    char number[33], open[MCP_OPEN_TEXT], payload[200], once[MCP_OPEN_TEXT + 8] = "";
    size_t tries = session->hello_tries;
    core->screen_request = 0;   /* of the session before */
    join_wipe(session, sizeof *session);
    session->hello_tries = tries + 1;
    session->hello_ms = core->world.uptime_ms();
    core->world.random_fill(random, sizeof random);
    HEX_ENCODE(random, sizeof random, number);
    if (MCP_ENCRYPT_UP) {
        if (!mcp_key_make(&session->once)) {
            return;
        }
        mcp_text_of(session->once.open, MCP_OPEN, open);
        snprintf(once, sizeof once, "\"e\":\"%s\",", open);
    }
    snprintf(payload, sizeof payload, "{\"v\":1,\"r\":\"%s\",%s\"max\":%u}", number, once, (unsigned) core->world.frame_max);
    frame_send(core, "hello", payload, session->hello);
}

enum { W_VERSION, W_HELLO, W_ONCE, W_WHY, W_PATHS };
static const char *const WELCOME[W_PATHS] = {"/v", "/hello", "/e", "/why"};

/* The hello this panel sent last, by the hash of its frame. */
static bool names_hello(const mcp_core_t *core, const char *named)
{
    uint8_t hash[32];
    return named && core->session.hello_tries && !core->session.text[0] && hex_decode_lowercase(named, strlen(named), hash, sizeof hash) &&
           join_same(hash, core->session.hello);
}

static void welcome_take(mcp_core_t *core, json_pick_t *pick, const char *bytes, size_t length)
{
    session_t *session = &core->session;
    uint8_t open[MCP_OPEN];
    const char *version = json_pick_first(pick, W_VERSION, JSON_STREAM_NUMBER), *once = json_pick_first(pick, W_ONCE, JSON_STREAM_STRING);
    if (!version || strcmp(version, "1") || !mcp_session_id(session->hello, bytes, length, session->text)) {
        session->text[0] = '\0';
        return;
    }
    if (MCP_ENCRYPT_UP && (!once || !mcp_bytes_of(once, strlen(once), open, sizeof open) || !mcp_up_key(&session->once, open, session->text, session->up_key))) {
        session->text[0] = '\0';
        return;
    }
    join_wipe(&session->once, sizeof session->once);
    core_status(core);
}

static const char *refusal_of(const char *why)
{
    static const char *const KNOWN[] = {"pairing_unknown", "trust_ended", "encryption_required", "version"};
    for (size_t index = 0; why && index < sizeof KNOWN / sizeof KNOWN[0]; index++) {
        if (!strcmp(why, KNOWN[index])) {
            return KNOWN[index];
        }
    }
    return "failed";
}

static void opening_take(mcp_core_t *core, const mcp_frame_t *frame, const char *bytes, size_t length)
{
    if (!strcmp(frame->kind, "call")) {
        uint64_t now = core->world.uptime_ms();
        if (!core->call_ms || now - core->call_ms >= MCP_CALL_ANSWER_EVERY_S * 1000ULL) {
            core->call_ms = now;
            core->session.hello_tries = 0;
            core_hello(core);
        }
        return;
    }
    json_pick_t *pick = json_pick_read(WELCOME, W_PATHS, frame->payload, frame->length);
    if (pick && names_hello(core, json_pick_first(pick, W_HELLO, JSON_STREAM_STRING))) {
        if (!strcmp(frame->kind, "welcome")) {
            welcome_take(core, pick, bytes, length);
        } else {
            core_refused(core, refusal_of(json_pick_first(pick, W_WHY, JSON_STREAM_STRING)));
        }
    }
    if (pick) {
        json_pick_close(pick);
    }
}

/* --- what the panel says */

void core_status(mcp_core_t *core)
{
    char payload[400];
    int width = 0, height = 0;
    if (!core->session.text[0]) {
        return;
    }
    int used = snprintf(payload, sizeof payload, "{\"until\":%llu,\"permissions\":[", (unsigned long long) core->record.until);
    for (int permission = 0; permission < MCP_PERMISSIONS; permission++) {
        if (core->record.permissions & 1u << permission) {
            used += snprintf(payload + used, sizeof payload - (size_t) used, "%s\"%s\"", payload[used - 1] == '[' ? "" : ",",
                             mcp_permission_name((mcp_permission_t) permission));
        }
    }
    core->world.size(&width, &height);
    used += snprintf(payload + used, sizeof payload - (size_t) used, "],\"board\":\"%.40s\",\"fw\":\"%.60s\",\"width\":%d,\"height\":%d}",
                     core->world.fact("board"), core->world.fact("fw"), width, height);
    if ((size_t) used < sizeof payload) {
        frame_send(core, "status", payload, NULL);
    }
}

static void answer_ok(mcp_core_t *core, uint32_t request)
{
    char payload[40];
    snprintf(payload, sizeof payload, "{\"re\":%u,\"ok\":true}", (unsigned) request);
    frame_send(core, "answer", payload, NULL);
}


/* `text` as the inside of a JSON string; what is no ASCII and no valid place for it becomes '?'. */
static size_t text_escape(char *out, size_t room, const char *text)
{
    size_t used = 0;
    for (; *text && used + 7 < room; text++) {
        unsigned char letter = (unsigned char) *text;
        if (letter == '"' || letter == '\\') {
            out[used++] = '\\';
            out[used++] = (char) letter;
        } else if (letter == '\n') {
            out[used++] = '\\';
            out[used++] = 'n';
        } else {
            out[used++] = letter < ' ' || letter > '~' ? '?' : (char) letter;
        }
    }
    out[used] = '\0';
    return used;
}

/* `permission` and `text` may be NULL. */
static void answer_no(mcp_core_t *core, uint32_t request, const char *why, const char *permission, const char *text)
{
    char payload[320], said[200] = "";
    text_escape(said, sizeof said, text ? text : "");
    snprintf(payload, sizeof payload, "{\"re\":%u,\"ok\":false,\"why\":\"%s\"%s%s%s%s%s%s}", (unsigned) request, why, permission ? ",\"permission\":\"" : "",
             permission ? permission : "", permission ? "\"" : "", text ? ",\"text\":\"" : "", said, text ? "\"" : "");
    frame_send(core, "answer", payload, NULL);
}

/* What the control channel refuses, it says on a line of its own; true when `text` holds one, which is then the answer. */
static bool answer_refused(mcp_core_t *core, uint32_t request, const char *text)
{
    static const char REFUSED[] = "@@ERR ", UNKNOWN[] = "unknown command", NO_SCREEN[] = "no_screen";
    const char *line = text;
    while (line && strncmp(line, REFUSED, sizeof REFUSED - 1)) {
        line = strchr(line, '\n');
        line = line ? line + 1 : NULL;
    }
    if (!line) {
        return false;
    }
    line += sizeof REFUSED - 1;
    if (!strncmp(line, UNKNOWN, sizeof UNKNOWN - 1)) {
        answer_no(core, request, "unknown_tool", NULL, NULL);
    } else if (!strncmp(line, NO_SCREEN, sizeof NO_SCREEN - 1)) {
        answer_no(core, request, "no_screen", NULL, NULL);
    } else {
        char said[120];
        snprintf(said, sizeof said, "%.*s", (int) strcspn(line, "\n"), line);
        answer_no(core, request, "failed", NULL, said);
    }
    return true;
}

void mcp_replied(mcp_core_t *core, const char *text, bool cut)
{
    uint32_t request = core->tool_request;
    core->tool_request = 0;
    if (request && answer_refused(core, request, text)) {
        return;
    }
    size_t room = 2 * strlen(text) + 80;
    char *payload = request ? malloc(room) : NULL;
    if (!payload) {
        if (request) {
            answer_no(core, request, "failed", NULL, "no memory for the answer");
        }
        return;
    }
    size_t used = (size_t) snprintf(payload, room, "{\"re\":%u,\"ok\":true,\"data\":{\"text\":\"", (unsigned) request);
    used += text_escape(payload + used, room - used - 16, text);
    snprintf(payload + used, room - used, "\"%s}}", cut ? ",\"cut\":true" : "");
    frame_send(core, "answer", payload, NULL);
    free(payload);
}

void core_screen_drop(mcp_core_t *core, const char *text)
{
    uint32_t request = core->screen_request;
    core->screen_request = 0;
    if (request) {
        answer_no(core, request, "failed", NULL, text);
    }
}

void mcp_shown(mcp_core_t *core, uint32_t ticket, const char *why)
{
    uint32_t request = core->screen_request;
    if (!request || ticket != core->screen_ticket) {
        return;
    }
    core->screen_request = 0;
    if (why) {
        answer_no(core, request, why, NULL, NULL);
    } else {
        answer_ok(core, request);
    }
}

/* --- what the service asks */

static bool permitted(mcp_core_t *core, uint32_t request, mcp_permission_t needs)
{
    if (needs == MCP_FREE || (needs < MCP_PERMISSIONS && core->record.permissions & 1u << needs)) {
        return true;
    }
    if (needs == MCP_UNKNOWN) {
        answer_no(core, request, "unknown_tool", NULL, NULL);
    } else {
        answer_no(core, request, "permission", mcp_permission_name(needs), NULL);
    }
    return false;
}

static void screen_take(mcp_core_t *core, const mcp_frame_t *frame)
{
    bool state = !strcmp(frame->kind, "state");
    if (!permitted(core, frame->sequence, MCP_SCREENS)) {
        return;
    }
    if (state && !core->world.screen_up()) {
        answer_no(core, frame->sequence, "no_screen", NULL, NULL);
        return;
    }
    if (core->screen_request) {
        answer_no(core, frame->sequence, "busy", NULL, NULL);
        return;
    }
    core->screen_request = frame->sequence;   /* before the call: its outcome may come from within it */
    core->screen_ms = core->world.uptime_ms();
    core->screen_ticket++;
    const char *why = core->world.show(core->screen_ticket, state, frame->payload, frame->length);
    if (why) {
        mcp_shown(core, core->screen_ticket, why);
    }
}

/* One line of the control channel: printable, so no second line rides on it. */
static bool line_good(const char *line)
{
    size_t length = strlen(line);
    for (const char *at = line; *at; at++) {
        if (*at < ' ' || *at > '~') {
            return false;
        }
    }
    return length && length < 200;
}

static void verb_run(mcp_core_t *core, uint32_t request, const char *line)
{
    bool on_screen = false;
    if (!line_good(line)) {
        answer_no(core, request, "bad_request", NULL, NULL);
        return;
    }
    if (!permitted(core, request, mcp_verb_needs(line, &on_screen))) {
        return;
    }
    if (on_screen && !core->world.screen_up()) {
        answer_no(core, request, "no_screen", NULL, NULL);
        return;
    }
    if (core->tool_request) {
        answer_no(core, request, "busy", NULL, NULL);
        return;
    }
    core->tool_request = request;
    const char *why = core->world.run(line);
    if (why) {
        core->tool_request = 0;
        answer_no(core, request, why, NULL, NULL);
    }
}

enum { T_TOOL, T_ARGUMENTS, T_VERB, T_PATHS };
static const char *const TOOL[T_PATHS] = {"/tool", "/args", "/args/verb"};

/* A tool is carried out by its control verb, which needs its own permission too; one without a verb has nothing on this panel to run it. */
static void tool_take(mcp_core_t *core, const mcp_frame_t *frame)
{
    json_pick_t *pick = json_pick_read(TOOL, T_PATHS, frame->payload, frame->length);
    const char *tool = pick ? json_pick_first(pick, T_TOOL, JSON_STREAM_STRING) : NULL;
    const char *verb = pick ? json_pick_first(pick, T_VERB, JSON_STREAM_STRING) : NULL;
    if (!tool) {
        answer_no(core, frame->sequence, "bad_request", NULL, NULL);
    } else if (!strcmp(tool, "panel_py_stop")) {
        core->world.stop_tools(1u << MCP_SCRIPTS);
        answer_ok(core, frame->sequence);
    } else if (permitted(core, frame->sequence, mcp_tool_needs(tool))) {
        if (verb) {
            verb_run(core, frame->sequence, verb);
        } else if (!strcmp(tool, "panel_ctrl")) {
            answer_no(core, frame->sequence, "bad_request", NULL, NULL);
        } else {
            answer_no(core, frame->sequence, "failed", NULL, "this image cannot run the tool");
        }
    }
    if (pick) {
        json_pick_close(pick);
    }
}

/* The service may have the panel ask its person, once a day and only in the last one. */
static void ask_renew_take(mcp_core_t *core, uint32_t request)
{
    uint64_t now;
    record_t *record = &core->record;
    if (!core_now(core, &now) || record->declined || record->until - now > MCP_RENEW_PROMPT_LAST_S ||
        (record->asked_at && now - record->asked_at < MCP_RENEW_ASK_EVERY_S)) {
        answer_no(core, request, "busy", NULL, NULL);
        return;
    }
    record->asked_at = now;
    core->world.save("pairing", record, sizeof *record);
    core->renew = core->renew_said = true;
    answer_ok(core, request);
}

static void request_take(mcp_core_t *core, const mcp_frame_t *frame)
{
    if (!strcmp(frame->kind, "screen") || !strcmp(frame->kind, "state")) {
        screen_take(core, frame);
    } else if (!strcmp(frame->kind, "clear")) {
        if (permitted(core, frame->sequence, MCP_SCREENS)) {
            core_screen_drop(core, "cleared before it was shown");
            core->world.show(0, false, NULL, 0);
            answer_ok(core, frame->sequence);
        }
    } else if (!strcmp(frame->kind, "tool")) {
        tool_take(core, frame);
    } else if (!strcmp(frame->kind, "ask-renew")) {
        ask_renew_take(core, frame->sequence);
    } else if (!strcmp(frame->kind, "remove")) {
        answer_ok(core, frame->sequence);
        core_removed(core);
    } else {
        answer_no(core, frame->sequence, "unknown_kind", NULL, NULL);
    }
}

void core_frame(mcp_core_t *core, const char *bytes, size_t length)
{
    char id[MCP_ID];
    uint64_t now;
    mcp_frame_t frame;
    bool alone = mcp_frame_alone(false, bytes, length);
    session_t *session = &core->session;
    const mcp_ends_t ends = {.panel = id, .pairing = core->record.pairing, .session = alone ? "" : session->text};
    if (!core->record.trusted || !core_now(core, &now) || now >= core->record.until || length > core->world.frame_max || (!alone && !session->text[0]) ||
        (alone && length > MCP_HANDSHAKE_FRAME_MAX) || !mcp_key_id(core->record.key.open, id) ||
        !mcp_frame_take(core->record.service_key, false, &ends, alone ? 0 : session->taken, now, bytes, length, &frame)) {
        core->dropped++;
        return;
    }
    if (alone) {
        opening_take(core, &frame, bytes, length);
        return;
    }
    session->taken = frame.sequence;
    request_take(core, &frame);
}

/* --- what a person does on the agent's screen */

static void input_send(mcp_core_t *core, input_t *input)
{
    char payload[NODE_MAX + VALUE_MAX + 64], id[NODE_MAX * 2];
    text_escape(id, sizeof id, input->id);
    int size = snprintf(payload, sizeof payload, "{\"id\":\"%s\",\"event\":\"%s\"%s%s}", id, input->event, input->value[0] ? ",\"value\":" : "", input->value);
    input->waiting = false;
    input->sent_ms = core->world.uptime_ms();
    if (size > 0 && (size_t) size < sizeof payload) {
        frame_send(core, "input", payload, NULL);
    }
}

static bool input_due(const mcp_core_t *core, const input_t *input)
{
    return !input->sent_ms || core->world.uptime_ms() - input->sent_ms >= MCP_INPUT_EVERY_MS;
}

/* The node's own slot, else the one longest quiet, which makes room. */
static input_t *input_slot(mcp_core_t *core, const char *id)
{
    input_t *slot = &core->inputs[0];
    for (size_t index = 0; index < INPUT_SLOTS; index++) {
        input_t *input = &core->inputs[index];
        if (!strcmp(input->id, id)) {
            return input;
        }
        if ((slot->waiting && !input->waiting) || (slot->waiting == input->waiting && input->sent_ms < slot->sent_ms)) {
            slot = input;
        }
    }
    return slot;
}

void mcp_input(mcp_core_t *core, const char *id, const char *event, const char *value)
{
    if (!core->session.text[0] || strlen(id) >= NODE_MAX || (value && strlen(value) >= VALUE_MAX)) {
        return;
    }
    input_t *slot = input_slot(core, id);
    if (strcmp(slot->id, id)) {
        if (slot->waiting) {
            input_send(core, slot);
        }
        *slot = (input_t) {0};
        strcpy(slot->id, id);
    }
    snprintf(slot->event, sizeof slot->event, "%s", event);
    snprintf(slot->value, sizeof slot->value, "%s", value ? value : "");
    slot->waiting = true;
    if (input_due(core, slot)) {
        input_send(core, slot);
    }
}

void core_session_step(mcp_core_t *core)
{
    session_t *session = &core->session;
    if (core->screen_request && core->world.uptime_ms() - core->screen_ms >= SCREEN_OUTCOME_MS) {
        core_screen_drop(core, "the panel did not say whether it was shown");
    }
    if (!core->up || core->dialed != MCP_DIAL_PANELS || core->record.owes) {
        return;
    }
    if (!session->text[0]) {
        size_t waits = session->hello_tries < HELLO_RETRIES ? session->hello_tries : HELLO_RETRIES;
        if (waits && core->world.uptime_ms() - session->hello_ms >= HELLO_RETRY_S[waits - 1] * 1000ULL) {
            core_hello(core);
        }
        return;
    }
    for (size_t index = 0; index < INPUT_SLOTS; index++) {
        if (core->inputs[index].waiting && input_due(core, &core->inputs[index])) {
            input_send(core, &core->inputs[index]);
        }
    }
}
