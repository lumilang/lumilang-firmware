/* @req SEC-29. The pairing page, the trust and the connection; mcp_request.c answers what comes over it. */
#include "mcp_core_state.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_pair.h"
#include "hex_text.h"
#include "json_pick.h"

#define RECORD_VERSION 1
#define BUSY_AGAIN_MS 30000
#define WINDOW_AGAIN_MS 5000   /* a window the service ended is asked for anew no sooner */
#define SAVE_AGAIN_MS 30000
#define CERTIFICATE_AGAIN_MS 600000
#define ISSUED_MAX 4096          /* the registry's answer to a renewal: a certificate of 1 KB as text, and a few members */
#define HOURS_MAX (MCP_TRUST_S / 3600)

static uint64_t since(const mcp_core_t *core, uint64_t then)
{
    return core->world.uptime_ms() - then;
}

bool core_now(const mcp_core_t *core, uint64_t *now)
{
    return core->world.now(now);
}

/* --- what is kept */

static bool record_save(mcp_core_t *core)
{
    core->record.version = RECORD_VERSION;
    return core->world.save("pairing", &core->record, sizeof core->record);
}

static void hours_save(mcp_core_t *core)
{
    core->world.save("hours", &core->hours, sizeof core->hours);
}

static bool record_held(const mcp_core_t *core)
{
    return core->record.version == RECORD_VERSION;
}

/* The key, the certificate and all else: the panel is as before its first pairing. */
static void record_erase(mcp_core_t *core)
{
    core->world.erase("pairing");
    core->world.erase("certificate");
    core->world.erase("hours");
    join_wipe(&core->record, sizeof core->record);
}

/* Everything the agent put on the panel, off the glass and out of storage. */
static void content_erase(mcp_core_t *core)
{
    core->world.show(0, false, NULL, 0);
    core->world.stop_tools(~0u);
}

static void hang_up(mcp_core_t *core)
{
    if (core->dialed != MCP_DIAL_NONE) {
        core->world.hang_up();
    }
    core->dialed = MCP_DIAL_NONE;
    core->up = false;
    core->failures = 0;
    core->dial_after_ms = 0;
    core->screen_request = 0;   /* its number means nothing on the next connection */
    join_wipe(&core->session, sizeof core->session);
}

/* The trust is over: the key it was in, what a person allowed and what the agent put here go. The panel's own key and certificate stay. */
static void trust_end(mcp_core_t *core, bool owes)
{
    record_t *record = &core->record;
    uint64_t now = 0;
    record->trusted = false;
    record->permissions = 0;
    record->until = 0;
    memset(record->service_key, 0, sizeof record->service_key);
    record->owes = owes;
    record->owes_until = owes && core_now(core, &now) ? now + MCP_RELEASE_EXPIRY_S : 0;
    core->renew = core->unsaved = core->save_due = false;
    if (core->page == CAP_MCP_PAIRED) {
        core->page = CAP_MCP_PAGE_CLOSED;   /* the glass must not go on saying "Connected" */
    }
    if (!record_save(core)) {
        record_erase(core);   /* a flash that takes no write still forgets: a restart must not bring the trust back */
    }
    core_screen_drop(core, "the access ended");
    content_erase(core);
    if (core->dialed == MCP_DIAL_PANELS) {
        hang_up(core);
    }
}

/* Trust is over when its end has passed or the panel was powered that long, whichever comes first. */
static void trust_step(mcp_core_t *core)
{
    uint64_t now;
    if (!core->record.trusted) {
        return;
    }
    while (since(core, core->hour_ms) >= 3600000) {
        core->hour_ms += 3600000;
        core->hours++;
        hours_save(core);
    }
    bool timed = core_now(core, &now);
    if (core->hours >= HOURS_MAX || (timed && now >= core->record.until)) {
        trust_end(core, false);
        core->ended = true;
        return;
    }
    if (timed && !core->renew_said && !core->record.declined && core->record.until - now <= MCP_RENEW_PROMPT_LAST_S) {
        core->renew = core->renew_said = true;
    }
}

static void trust_renew(mcp_core_t *core)
{
    uint64_t now;
    if (!core->record.trusted || !core_now(core, &now)) {
        return;
    }
    core->record.until = now + core->record.trust;
    core->record.declined = false;
    core->renew = core->renew_said = false;
    core->hours = 0;
    core->hour_ms = core->world.uptime_ms();
    hours_save(core);
    record_save(core);
    core_status(core);
}

/* --- the pairing page */

static void pair_send(mcp_core_t *core, const char *format, ...) __attribute__((format(printf, 2, 3)));
static void pair_send(mcp_core_t *core, const char *format, ...)
{
    char topic[8 + sizeof core->client], *text = malloc(MCP_PAIRING_MESSAGE_MAX);
    if (!text) {
        return;
    }
    va_list arguments;
    va_start(arguments, format);
    int size = vsnprintf(text, MCP_PAIRING_MESSAGE_MAX, format, arguments);
    va_end(arguments);
    snprintf(topic, sizeof topic, "pair/%s/up", core->client);
    if (size > 0 && size < MCP_PAIRING_MESSAGE_MAX) {
        core->world.send(topic, text, (size_t) size, 0);
    }
    free(text);
}

static bool window_live(const mcp_core_t *core, const window_t *window)
{
    return window->code[0] && since(core, window->shown_ms) < MCP_CODE_VALID_S * 1000ULL;
}

/* A new code gives no new tries: else whoever guesses goes on for as long as the page is open. */
static bool tries_used(const mcp_core_t *core)
{
    return core->tries >= MCP_FAILED_EXCHANGES_PER_CODE_ON_PANEL;
}

/* The newest window takes the place of the older one, and a new one is asked for. */
static void window_open(mcp_core_t *core)
{
    uint8_t nonce[PAIR_NONCE];
    join_wipe(&core->windows[1], sizeof core->windows[1]);
    if (window_live(core, &core->windows[0])) {
        core->windows[1] = core->windows[0];
    }
    window_t *window = &core->windows[0];
    join_wipe(window, sizeof *window);
    core->world.random_fill(nonce, sizeof nonce);
    HEX_ENCODE(nonce, sizeof nonce, window->nonce);
    window->asked_ms = core->world.uptime_ms();
    window->asked = true;
    pair_send(core, "{\"v\":1,\"t\":\"open\",\"n\":\"%s\",\"board\":\"%s\",\"fw\":\"%s\"}", window->nonce, core->world.fact("board"), core->world.fact("fw"));
}

static void windows_end(mcp_core_t *core)
{
    join_wipe(core->windows, sizeof core->windows);
}

static void exchange_end(mcp_core_t *core)
{
    join_wipe(&core->exchange, sizeof core->exchange);
}

/* The page is over, with what it says from now on. */
static void pairing_end(mcp_core_t *core, cap_mcp_page_t page)
{
    core->page = page;
    windows_end(core);
    exchange_end(core);
    if (core->dialed == MCP_DIAL_PAIRING) {
        hang_up(core);
    }
}

static bool pairing_open(const mcp_core_t *core)
{
    return core->page >= CAP_MCP_ABSENT && core->page <= CAP_MCP_FINISHING;
}

static void name_take(mcp_core_t *core, window_t *window, const char *name)
{
    uint8_t secret[MCP_CODE_CHARACTERS - MCP_WINDOW_NAME_CHARACTERS];
    if (!window->asked || window->code[0] || strlen(name) != MCP_WINDOW_NAME_CHARACTERS ||
        strspn(name, MCP_CODE_ALPHABET) != MCP_WINDOW_NAME_CHARACTERS) {
        return;
    }
    memcpy(window->name, name, sizeof window->name);
    memcpy(window->code, name, MCP_WINDOW_NAME_CHARACTERS);
    core->world.random_fill(secret, sizeof secret);
    _Static_assert(sizeof MCP_CODE_ALPHABET == 33, "five bits of a random byte pick a character, each as likely");
    for (size_t at = 0; at < sizeof secret; at++) {
        window->code[MCP_WINDOW_NAME_CHARACTERS + at] = MCP_CODE_ALPHABET[secret[at] & 31];
    }
    join_wipe(secret, sizeof secret);
    window->shown_ms = core->world.uptime_ms();
    core->busy_ms = 0;
}

/* The panel's half of the code exchange, its request and the proof of its key: the `share`. */
static bool share_make(mcp_core_t *core, const window_t *window, const char *service, const char *account)
{
    exchange_t *exchange = &core->exchange;
    char open[MCP_OPEN_TEXT], signature[MCP_SIGNATURE_TEXT], tag[65], share_text[2 * PAIR_SHARE + 1];
    char server[128], bind[256], text[(MCP_REQUEST_MAX * 4 + 2) / 3 + 2 + MCP_SIGNATURE_TEXT];
    uint8_t request[MCP_REQUEST_MAX], share[PAIR_SHARE];
    const record_t *record = &core->record;
    exchange->kept_key = record_held(core) && !record->owes && !core->key_burned && !strcmp(record->account, account);
    if (exchange->kept_key) {
        exchange->key = record->key;
    } else if (!mcp_key_make(&exchange->key)) {
        return false;
    }
    int size = snprintf(server, sizeof server, "mcp1.%s.%s.%s", service, window->name, account);
    if (size < 0 || (size_t) size >= sizeof server) {
        return false;
    }
    /* The panel's text is its nonce: the service makes its share before it can know which key this panel will use. The share's tag and the
     * signature over both nonces bind the key. */
    pair_exchange_t pair = {.code = window->code, .panel = window->nonce, .server = server};
    if (!hex_decode_lowercase(window->nonce, 2 * PAIR_NONCE, pair.panel_nonce, PAIR_NONCE) ||
        !hex_decode_lowercase(exchange->nonce, 2 * PAIR_NONCE, pair.server_nonce, PAIR_NONCE)) {
        return false;
    }
    memcpy(pair.server_share, exchange->service_share, PAIR_SHARE);
    size_t length = mcp_request(&exchange->key, request);
    mcp_text_of(exchange->key.open, MCP_OPEN, open);
    size = snprintf(bind, sizeof bind, "lumilang-mcp-bind-1\n%s\n%s\n%s", window->nonce, exchange->nonce, open);
    if (!length || !pair_answer(&pair, core->world.random_fill, share, exchange->secret) || !mcp_sign(&exchange->key, bind, (size_t) size, signature)) {
        return false;
    }
    mcp_text_of(request, length, text);
    size_t request_length = strlen(text);
    snprintf(text + request_length, sizeof text - request_length, ".%s", signature);
    if (!mcp_tag(exchange->secret, "mcp-share", text, strlen(text), tag)) {
        return false;
    }
    HEX_ENCODE(share, sizeof share, share_text);
    pair_send(core, "{\"t\":\"share\",\"n\":\"%s\",\"s\":\"%s\",\"y\":\"%s\",\"csr\":\"%.*s\",\"sig\":\"%s\",\"tag\":\"%s\"}", window->nonce,
              exchange->nonce, share_text, (int) request_length, text, signature, tag);
    return true;
}

/* What a name the panel puts into signed text and onto its glass may be made of. */
static bool plain(const char *text, size_t room)
{
    static const char LETTERS[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789.-";
    return text && *text && strlen(text) < room && text[strspn(text, LETTERS)] == '\0';
}

static bool hex_text(const char *text, size_t length)
{
    return text && strlen(text) == length && strspn(text, "0123456789abcdef") == length;
}

typedef struct {
    const char *kind, *nonce, *name, *why, *service_nonce, *share, *service, *account, *offer, *certificate, *tag;
} pair_message_t;

static void begin_take(mcp_core_t *core, window_t *window, const pair_message_t *message)
{
    exchange_t *exchange = &core->exchange;
    if (tries_used(core) || !window_live(core, window) || !hex_text(message->service_nonce, 2 * PAIR_NONCE) || !hex_text(message->account, ACCOUNT_MAX - 1) ||
        !plain(message->service, 100) || !message->share) {
        return;
    }
    exchange_end(core);
    if (!hex_decode_lowercase(message->share, strlen(message->share), exchange->service_share, PAIR_SHARE)) {
        return;
    }
    strcpy(exchange->nonce, message->service_nonce);
    strcpy(exchange->account, message->account);
    strcpy(exchange->window, window->nonce);
    core->tries++;     /* before the share leaves: whoever then goes silent has used one */
    exchange->since_ms = core->world.uptime_ms();
    exchange->stage = STAGE_SHARED;
    if (!share_make(core, window, message->service, message->account)) {
        exchange_end(core);
    }
}

enum { OFFER_VERSION, OFFER_PAIRING, OFFER_PANEL, OFFER_KEY, OFFER_BROKER, OFFER_RENEWAL, OFFER_LABEL, OFFER_TRUST, OFFER_PATHS };
static const char *const OFFER[OFFER_PATHS] = {"/v", "/pairing", "/panel", "/mcp", "/broker", "/renew", "/label", "/trust"};

/* A label a person reads: printable, nothing that could look like another line or a brace. */
static bool label_good(const char *label)
{
    if (!label || !*label || strlen(label) >= CAP_MCP_LABEL_MAX) {
        return false;
    }
    for (const char *at = label; *at; at++) {
        if (*at < ' ' || *at > '~' || strchr("\"\\{}", *at)) {
            return false;
        }
    }
    return true;
}

static bool address_good(const char *address, const char *scheme)
{
    return address && !strncmp(address, scheme, strlen(scheme)) && strlen(address) < BROKER_MAX && !address[strcspn(address, "@ \"\\")];
}

/* Whether the offer is for this panel's key and this exchange; `pairing` takes the pairing's id. */
static bool offer_names_this(const exchange_t *exchange, const char *named_panel, const char *named_pairing, char pairing[MCP_ID])
{
    char id[MCP_ID];
    return named_panel && named_pairing && mcp_key_id(exchange->key.open, id) && mcp_pairing_id(exchange->secret, pairing) && !strcmp(named_panel, id) &&
           !strcmp(named_pairing, pairing);
}

/* 0 for anything but one to nine digits. */
static unsigned long whole_number(const char *text)
{
    return text && text[strspn(text, "0123456789")] == '\0' && strlen(text) < 10 ? strtoul(text, NULL, 10) : 0;
}

static bool offer_read(mcp_core_t *core, const char *text)
{
    exchange_t *exchange = &core->exchange;
    char pairing[MCP_ID];
    json_pick_t *pick = json_pick_read(OFFER, OFFER_PATHS, text, strlen(text));
    if (!pick) {
        return false;
    }
    const char *version = json_pick_first(pick, OFFER_VERSION, JSON_STREAM_NUMBER);
    const char *key = json_pick_first(pick, OFFER_KEY, JSON_STREAM_STRING);
    const char *broker = json_pick_first(pick, OFFER_BROKER, JSON_STREAM_STRING);
    const char *renewal = json_pick_first(pick, OFFER_RENEWAL, JSON_STREAM_STRING);
    const char *label = json_pick_first(pick, OFFER_LABEL, JSON_STREAM_STRING);
    const char *trust = json_pick_first(pick, OFFER_TRUST, JSON_STREAM_NUMBER);
    unsigned long seconds = whole_number(trust);
    bool good = version && !strcmp(version, "1") && key && seconds && label_good(label) && address_good(broker, "mqtts://") && address_good(renewal, "https://") &&
                offer_names_this(exchange, json_pick_first(pick, OFFER_PANEL, JSON_STREAM_STRING), json_pick_first(pick, OFFER_PAIRING, JSON_STREAM_STRING), pairing) &&
                mcp_bytes_of(key, strlen(key), exchange->service_key, MCP_OPEN) && mcp_key_good(exchange->service_key);
    if (good) {
        strcpy(exchange->pairing, pairing);
        strcpy(exchange->broker, broker);
        strcpy(exchange->renewal, renewal);
        strcpy(exchange->label, label);
        exchange->trust = seconds < MCP_TRUST_S ? (uint32_t) seconds : MCP_TRUST_S;
    }
    json_pick_close(pick);
    return good;
}

static bool offer_open(mcp_core_t *core, const char *offer)
{
    uint8_t tag[PAIR_TAG], *sealed = NULL;
    char *text = NULL;
    size_t digits = strlen(offer);
    bool good = digits > 2 * PAIR_TAG + 1 && offer[2 * PAIR_TAG] == '.' && hex_decode_lowercase(offer, 2 * PAIR_TAG, tag, sizeof tag);
    size_t length = good ? (digits - 2 * PAIR_TAG - 1) / 2 : 0;
    good = good && (sealed = malloc(length)) && (text = malloc(length + 1)) &&
           hex_decode_lowercase(offer + 2 * PAIR_TAG + 1, digits - 2 * PAIR_TAG - 1, sealed, length) &&
           pair_open(core->exchange.secret, tag, sealed, length, text, length + 1) && offer_read(core, text);
    free(sealed);
    free(text);
    return good;
}

/* `release` with the id it is for, when the panel leaves another account; NULL otherwise. */
static void answer_send(mcp_core_t *core, const char *word, uint64_t until, const char *release)
{
    char text[32], tag[65], leaving[320] = "", id[MCP_ID];
    if (release && mcp_key_id(core->record.key.open, id)) {
        snprintf(leaving, sizeof leaving, ",\"released\":\"%s\",\"release\":\"%s\"", id, release);
    }
    snprintf(text, sizeof text, "%s.%llu", word, (unsigned long long) until);
    if (mcp_tag(core->exchange.secret, "mcp-answer", text, strlen(text), tag)) {
        pair_send(core, "{\"t\":\"answer\",\"n\":\"%s\",\"s\":\"%s\",\"a\":\"%s\",\"until\":%llu,\"tag\":\"%s\"%s}", core->exchange.window,
                  core->exchange.nonce, word, (unsigned long long) until, tag, leaving);
    }
}

/* The signed word that this panel's key leaves the account it was with; "" when there is none. */
static size_t release_make(mcp_core_t *core, char *out, size_t room)
{
    char id[MCP_ID];
    uint64_t now;
    const mcp_ends_t ends = {.panel = id, .pairing = core->record.pairing, .session = ""};
    out[0] = '\0';
    if (!record_held(core) || !core_now(core, &now) || !mcp_key_id(core->record.key.open, id)) {
        return 0;
    }
    return mcp_frame_make(&core->record.key, true, &ends, 0, now + MCP_RELEASE_EXPIRY_S, "release", "{}", out, room);
}

static void allow(mcp_core_t *core)
{
    exchange_t *exchange = &core->exchange;
    char release[256];
    uint64_t now;
    if (exchange->stage != STAGE_ASKING) {
        return;
    }
    if (!core_now(core, &now)) {
        answer_send(core, "refuse", 0, NULL);
        pairing_end(core, CAP_MCP_FAILED);
        return;
    }
    exchange->until = now + exchange->trust;
    bool leaves = !exchange->kept_key && release_make(core, release, sizeof release);
    answer_send(core, "allow", exchange->until, leaves ? release : NULL);
    if (record_held(core)) {   /* the old trust ends with the yes to a new one, whatever becomes of that */
        trust_end(core, false);
        if (!exchange->kept_key) {
            record_erase(core);
        }
    }
    exchange->stage = STAGE_ALLOWED;
    exchange->since_ms = core->world.uptime_ms();
    core->page = CAP_MCP_FINISHING;
}

static void offer_take(mcp_core_t *core, const char *offer)
{
    if (!offer || !offer_open(core, offer)) {
        exchange_end(core);   /* the code did not match, or somebody between: it stays, its try is counted */
        return;
    }
    windows_end(core);
    core->exchange.stage = STAGE_ASKING;
    core->exchange.since_ms = core->world.uptime_ms();
    if (!MCP_ASK_ON_PANEL) {
        allow(core);
    }
}

static void certificate_kept(mcp_core_t *core, const uint8_t *der, size_t length)
{
    core->certificate_from = mcp_certificate_from(der, length);
    core->certificate_ms = 0;
    core->certificate_final = false;
}

static void certificate_take(mcp_core_t *core, const pair_message_t *message)
{
    exchange_t *exchange = &core->exchange;
    char tag[65];
    uint8_t *der = malloc(CERTIFICATE_MAX), mine[32], given[32];
    uint64_t now;
    size_t length = 0;
    bool good = der && message->certificate && message->tag && mcp_tag(exchange->secret, "mcp-cert", message->certificate, strlen(message->certificate), tag) &&
                hex_decode_lowercase(tag, 64, mine, sizeof mine) && hex_decode_lowercase(message->tag, strlen(message->tag), given, sizeof given) &&
                join_same(mine, given) && (length = mcp_bytes_any(message->certificate, strlen(message->certificate), der, CERTIFICATE_MAX)) &&
                core_now(core, &now) && mcp_certificate_good(der, length, exchange->key.open, now);
    if (!good) {
        free(der);
        return;   /* a stranger's word: the real one may still come, or the wait runs out */
    }
    record_t *record = &core->record;
    join_wipe(record, sizeof *record);
    record->trusted = true;
    record->permissions = 1u << MCP_SCREENS;
    record->until = exchange->until;
    record->trust = exchange->trust;
    record->key = exchange->key;
    memcpy(record->service_key, exchange->service_key, MCP_OPEN);
    strcpy(record->pairing, exchange->pairing);
    strcpy(record->account, exchange->account);
    strcpy(record->label, exchange->label);
    strcpy(record->broker, exchange->broker);
    strcpy(record->renewal, exchange->renewal);
    core->hours = 0;
    core->hour_ms = core->world.uptime_ms();
    core->renew = core->renew_said = false;
    core->refused = NULL;
    core->key_burned = core->ended = false;
    core->tries = 0;
    record->version = RECORD_VERSION;
    bool kept = core->world.save("certificate", der, length) && core->world.save("hours", &core->hours, sizeof core->hours) &&
                core->world.save("pairing", record, sizeof *record);
    certificate_kept(core, der, length);
    free(der);
    if (!kept) {
        record_erase(core);
        pairing_end(core, CAP_MCP_FAILED);
        return;
    }
    if (mcp_tag(exchange->secret, "mcp-done", "ok", 2, tag)) {
        pair_send(core, "{\"t\":\"done\",\"n\":\"%s\",\"s\":\"%s\",\"tag\":\"%s\"}", exchange->window, exchange->nonce, tag);
    }
    pairing_end(core, CAP_MCP_PAIRED);
}

static void end_take(mcp_core_t *core, window_t *window, const char *why)
{
    bool ours = core->exchange.stage != STAGE_NONE;
    if (ours && why && !strcmp(why, "account")) {
        core->key_burned = true;   /* the service cannot bind this key again: the next exchange makes another */
    }
    if (ours && core->exchange.stage != STAGE_SHARED) {
        pairing_end(core, CAP_MCP_FAILED);
        return;
    }
    if (ours) {
        exchange_end(core);
    }
    if (window && why && !strcmp(why, "busy")) {
        core->busy_ms = core->world.uptime_ms();
        join_wipe(window, sizeof *window);
    } else if (window && why && strcmp(why, "code")) {
        join_wipe(window, sizeof *window);
        core->window_again_ms = core->world.uptime_ms() + WINDOW_AGAIN_MS;
    }
}

enum { P_KIND, P_NONCE, P_NAME, P_WHY, P_SERVICE_NONCE, P_SHARE, P_SERVICE, P_ACCOUNT, P_OFFER, P_CERTIFICATE, P_TAG, P_PATHS };
static const char *const PAIR_PATHS[P_PATHS] = {"/t", "/n", "/name", "/why", "/s", "/y", "/service", "/account", "/offer", "/der", "/tag"};

static window_t *window_of(mcp_core_t *core, const char *nonce)
{
    for (size_t index = 0; index < 2; index++) {
        if (core->windows[index].asked && !strcmp(core->windows[index].nonce, nonce)) {
            return &core->windows[index];
        }
    }
    return NULL;
}

/* What the service says inside the running exchange, each only at its own stage. */
static void exchange_take(mcp_core_t *core, const pair_message_t *message)
{
    if (core->exchange.stage == STAGE_SHARED && !strcmp(message->kind, "offer")) {
        offer_take(core, message->offer);
    } else if (core->exchange.stage == STAGE_ALLOWED && !strcmp(message->kind, "cert")) {
        certificate_take(core, message);
    }
}

static void pair_take(mcp_core_t *core, const pair_message_t *message)
{
    window_t *window = window_of(core, message->nonce);
    const exchange_t *exchange = &core->exchange;
    bool running = exchange->stage != STAGE_NONE && !strcmp(message->nonce, exchange->window);
    if (window && message->name && !strcmp(message->kind, "window")) {
        name_take(core, window, message->name);
    } else if (window && !strcmp(message->kind, "begin")) {
        begin_take(core, window, message);
    } else if ((window || running) && !strcmp(message->kind, "end")) {
        end_take(core, window, message->why);
    } else if (running && message->service_nonce && !strcmp(message->service_nonce, exchange->nonce)) {
        exchange_take(core, message);
    }
}

static void pair_message(mcp_core_t *core, const char *bytes, size_t length)
{
    json_pick_t *pick = length <= MCP_PAIRING_MESSAGE_MAX ? json_pick_read(PAIR_PATHS, P_PATHS, bytes, length) : NULL;
    if (!pick) {
        return;
    }
    const char *value[P_PATHS];
    for (size_t path = 0; path < P_PATHS; path++) {
        value[path] = json_pick_first(pick, path, JSON_STREAM_STRING);
    }
    const pair_message_t message = {value[P_KIND], value[P_NONCE], value[P_NAME], value[P_WHY], value[P_SERVICE_NONCE], value[P_SHARE],
                                    value[P_SERVICE], value[P_ACCOUNT], value[P_OFFER], value[P_CERTIFICATE], value[P_TAG]};
    if (message.kind && message.nonce) {
        pair_take(core, &message);
    }
    json_pick_close(pick);
}

/* A new code every few minutes beside the one before it; none while a person is being asked. */
static void windows_step(mcp_core_t *core)
{
    const window_t *newest = &core->windows[0];
    if (core->exchange.stage > STAGE_SHARED || (core->busy_ms && since(core, core->busy_ms) < BUSY_AGAIN_MS) ||
        core->world.uptime_ms() < core->window_again_ms) {
        return;
    }
    if (!newest->asked || (newest->code[0] ? since(core, newest->shown_ms) >= MCP_CODE_NEW_EVERY_S * 1000ULL || !window_live(core, newest)
                                           : since(core, newest->asked_ms) >= BUSY_AGAIN_MS)) {
        window_open(core);
    }
}

static void pairing_step(mcp_core_t *core)
{
    exchange_t *exchange = &core->exchange;
    if (!pairing_open(core)) {
        return;
    }
    if (exchange->stage == STAGE_ASKING && since(core, exchange->since_ms) >= MCP_ASK_TIMEOUT_S * 1000ULL) {
        answer_send(core, "timeout", 0, NULL);
        pairing_end(core, CAP_MCP_TIMED_OUT);
    } else if (exchange->stage == STAGE_ALLOWED && since(core, exchange->since_ms) >= MCP_CERTIFICATE_WAIT_S * 1000ULL) {
        pairing_end(core, CAP_MCP_FAILED);
    } else if (exchange->stage == STAGE_SHARED && since(core, exchange->since_ms) >= MCP_CERTIFICATE_WAIT_S * 1000ULL) {
        exchange_end(core);
    } else if (exchange->stage == STAGE_NONE && tries_used(core)) {
        pairing_end(core, CAP_MCP_TOO_MANY);
    } else if (exchange->stage < STAGE_ASKING && since(core, core->touched_ms) >= MCP_PAIRING_PAGE_IDLE_S * 1000ULL) {
        pairing_end(core, CAP_MCP_PAGE_CLOSED);
    } else if (core->up && core->dialed == MCP_DIAL_PAIRING) {
        windows_step(core);
    }
}

/* What the open page says. */
static cap_mcp_page_t page_now(const mcp_core_t *core)
{
    uint64_t now;
    if (!pairing_open(core) || core->page == CAP_MCP_FINISHING) {
        return core->page;
    }
    if (!core->world.fact("pairing")[0]) {
        return CAP_MCP_ABSENT;
    }
    if (core->exchange.stage == STAGE_ASKING) {
        return CAP_MCP_ASKING;
    }
    if (!core_now(core, &now)) {
        return CAP_MCP_NO_TIME;
    }
    if (!core->up || core->dialed != MCP_DIAL_PAIRING) {
        return CAP_MCP_REACHING;
    }
    if (core->exchange.stage == STAGE_SHARED) {
        return CAP_MCP_CHECKING;
    }
    return window_live(core, &core->windows[0]) || window_live(core, &core->windows[1]) ? CAP_MCP_CODE
         : core->busy_ms ? CAP_MCP_SERVICE_BUSY : CAP_MCP_REACHING;
}

/* --- the connection */

static bool panels_wanted(const mcp_core_t *core)
{
    return record_held(core) && !core->refused && (core->record.trusted || core->record.owes);
}

static mcp_dial_t dial_wanted(const mcp_core_t *core)
{
    uint64_t now;
    if (!core_now(core, &now)) {
        return MCP_DIAL_NONE;   /* neither a certificate nor an expiry can be judged */
    }
    if (pairing_open(core)) {
        return core->world.fact("pairing")[0] ? MCP_DIAL_PAIRING : MCP_DIAL_NONE;
    }
    return panels_wanted(core) ? MCP_DIAL_PANELS : MCP_DIAL_NONE;
}

static bool dial(mcp_core_t *core, mcp_dial_t kind)
{
    uint8_t nonce[16], *certificate = NULL;
    char id[MCP_ID] = "";
    mcp_call_t call = {.kind = kind, .address = core->world.fact("pairing"), .client = core->client};
    if (kind == MCP_DIAL_PAIRING) {
        core->world.random_fill(nonce, sizeof nonce);
        memcpy(core->client, "pair-", 5);
        hex_encode(nonce, sizeof nonce, core->client + 5);
        windows_end(core);
        exchange_end(core);
    } else {
        certificate = malloc(CERTIFICATE_MAX);
        call.certificate_length = certificate ? core->world.load("certificate", certificate, CERTIFICATE_MAX) : 0;
        if (!call.certificate_length || !mcp_key_id(core->record.key.open, id)) {
            free(certificate);
            return false;
        }
        call.address = core->record.broker;
        call.client = id;
        call.certificate = certificate;
        call.key = &core->record.key;
    }
    bool started = core->world.dial(&call);
    free(certificate);
    return started;
}

/* The wait before dialing again: doubling, with up to a quarter more at random so that not every panel meets a returning broker at once. */
static void dial_later(mcp_core_t *core)
{
    uint8_t dice;
    uint64_t wait = MCP_RECONNECT_FIRST_S * 1000ULL << (core->failures < 6 ? core->failures : 6);
    wait = wait < MCP_RECONNECT_MAX_S * 1000ULL ? wait : MCP_RECONNECT_MAX_S * 1000ULL;
    core->world.random_fill(&dice, 1);
    core->dial_after_ms = core->world.uptime_ms() + wait + wait * dice / 1024;
    core->failures++;
}

static void dial_step(mcp_core_t *core)
{
    mcp_dial_t wanted = dial_wanted(core);
    if (wanted != core->dialed) {
        hang_up(core);
        core->dialed = wanted;
    } else if (core->up || core->dialing) {
        return;
    }
    if (wanted == MCP_DIAL_NONE || core->world.uptime_ms() < core->dial_after_ms) {
        return;
    }
    core->dialing = dial(core, wanted);
    if (!core->dialing) {
        dial_later(core);
    }
}

/* What the registry answered to a renewal. The connection there is goes on until the broker ends it; the next one takes what is kept here. */
static void renewal_take(mcp_core_t *core, int status, const char *answer, uint64_t now)
{
    static const char *const PATHS[] = {"/error", "/credential", "/credential/leaf_pem"};
    json_pick_t *pick = json_pick_read(PATHS, 3, answer, strlen(answer));
    const char *why = pick ? json_pick_first(pick, 0, JSON_STREAM_STRING) : NULL, *pem = pick ? json_pick_first(pick, 2, JSON_STREAM_STRING) : NULL;
    uint8_t *der = malloc(CERTIFICATE_MAX);
    size_t length = der && status == 200 && pem ? mcp_certificate_der(pem, der, CERTIFICATE_MAX) : 0;
    if (length && mcp_certificate_good(der, length, core->record.key.open, now) && core->world.save("certificate", der, length)) {
        certificate_kept(core, der, length);
    }
    core->certificate_final = why && (!strcmp(why, "revoked") || !strcmp(why, "not_found") || !strcmp(why, "past_grace"));
    free(der);
    json_pick_close(pick);
}

/* The certificate is renewed while the trust lives, with the panel's key and no tap: it gives no access by itself, and the end does not move.
 * @req SEC-29 */
static void certificate_step(mcp_core_t *core)
{
    char id[MCP_ID], text[80], signature[MCP_SIGNATURE_TEXT], body[256];
    uint64_t now;
    if (!core->record.trusted || pairing_open(core) || core->certificate_final || core->world.uptime_ms() < core->certificate_ms || !core_now(core, &now) ||
        now < core->certificate_from + MCP_CERTIFICATE_RENEW_AFTER_S || !mcp_key_id(core->record.key.open, id)) {
        return;
    }
    core->certificate_ms = core->world.uptime_ms() + CERTIFICATE_AGAIN_MS;
    char *answer = malloc(ISSUED_MAX);
    int size = snprintf(text, sizeof text, "renew\n%s\n%llu\n", id, (unsigned long long) now);
    if (answer && mcp_sign(&core->record.key, text, (size_t) size, signature)) {
        snprintf(body, sizeof body, "{\"id\":\"%s\",\"ts\":%llu,\"signature\":\"%s\"}", id, (unsigned long long) now, signature);
        int status = core->world.post(core->record.renewal, body, answer, ISSUED_MAX);
        if (status) {
            renewal_take(core, status, answer, now);
        }
    }
    free(answer);
}

static void release_step(mcp_core_t *core)
{
    uint64_t now;
    if (!record_held(core) || !core->record.owes || !core_now(core, &now)) {
        return;
    }
    if (!core->record.owes_until) {
        core->record.owes_until = now + MCP_RELEASE_EXPIRY_S;   /* unpaired while the panel did not know the time */
        record_save(core);
    } else if (now >= core->record.owes_until) {
        record_erase(core);
    }
}

void mcp_link_up(mcp_core_t *core)
{
    char release[256], topic[8 + MCP_ID], id[MCP_ID];
    core->up = true;
    core->dialing = false;
    core->failures = 0;
    if (core->dialed == MCP_DIAL_PAIRING) {
        core->busy_ms = core->window_again_ms = 0;
        windows_step(core);
    } else if (core->record.owes) {
        size_t length = release_make(core, release, sizeof release);
        if (length && mcp_key_id(core->record.key.open, id)) {
            snprintf(topic, sizeof topic, "mcp/%s/up", id);
            core->world.send(topic, release, length, 1);
        }
    } else {
        core->session.hello_tries = 0;
        core_hello(core);
    }
}

void mcp_link_down(mcp_core_t *core, bool refused)
{
    core->up = core->dialing = false;
    core->screen_request = 0;
    join_wipe(&core->session, sizeof core->session);
    if (core->dialed == MCP_DIAL_PANELS && refused && core->record.owes) {
        record_erase(core);   /* the service knows already */
        return;
    }
    if (core->exchange.stage >= STAGE_ASKING) {
        pairing_end(core, CAP_MCP_FAILED);   /* the service holds an exchange by its connection */
        return;
    }
    windows_end(core);
    exchange_end(core);
    dial_later(core);
}

void mcp_link_delivered(mcp_core_t *core)
{
    if (core->dialed == MCP_DIAL_PANELS && core->record.owes) {
        record_erase(core);
        hang_up(core);
    }
}

void mcp_link_message(mcp_core_t *core, const char *bytes, size_t length, bool retained)
{
    if (retained || !core->up) {
        core->dropped++;
    } else if (core->dialed == MCP_DIAL_PAIRING) {
        pair_message(core, bytes, length);
    } else {
        core_frame(core, bytes, length);
    }
}

void core_refused(mcp_core_t *core, const char *why)
{
    core->refused = why;
    hang_up(core);
}

void core_removed(mcp_core_t *core)
{
    trust_end(core, false);
    record_erase(core);
    core->ended = true;
}

/* --- from outside */

mcp_core_t *mcp_core_open(const mcp_world_t *world)
{
    mcp_core_t *core = calloc(1, sizeof *core);
    if (!core) {
        return NULL;
    }
    core->world = *world;
    core->hour_ms = world->uptime_ms();
    if (world->load("pairing", &core->record, sizeof core->record) != sizeof core->record || !record_held(core)) {
        join_wipe(&core->record, sizeof core->record);
    } else if (core->record.trusted) {
        if (world->load("hours", &core->hours, sizeof core->hours) != sizeof core->hours) {
            core->hours = HOURS_MAX;   /* a count that cannot be read has run out */
        }
        core->hours++;   /* the hour the power went in counts whole */
        hours_save(core);
        uint8_t *der = malloc(CERTIFICATE_MAX);
        certificate_kept(core, der, der ? world->load("certificate", der, CERTIFICATE_MAX) : 0);
        free(der);
    }
    return core;
}

void mcp_core_close(mcp_core_t *core)
{
    if (core) {
        hang_up(core);
        join_wipe(core, sizeof *core);
        free(core);
    }
}

/* A withdrawal the flash did not take: the restart would bring the permission back. */
static void permission_step(mcp_core_t *core)
{
    if (core->save_due && since(core, core->save_ms) >= SAVE_AGAIN_MS) {
        core->save_ms = core->world.uptime_ms();
        core->unsaved = core->save_due = !record_save(core);
    }
}

void mcp_core_step(mcp_core_t *core)
{
    trust_step(core);
    permission_step(core);
    release_step(core);
    pairing_step(core);
    certificate_step(core);
    dial_step(core);
    core_session_step(core);
}

bool mcp_core_busy(const mcp_core_t *core)
{
    return pairing_open(core) || core->dialed != MCP_DIAL_NONE || (record_held(core) && (core->record.trusted || core->record.owes));
}

void mcp_core_view(const mcp_core_t *core, cap_mcp_view_t *view)
{
    const record_t *record = &core->record;
    const window_t *window = &core->windows[window_live(core, &core->windows[0]) ? 0 : 1];
    *view = (cap_mcp_view_t) {.page = page_now(core)};
    if (view->page == CAP_MCP_CODE) {
        memcpy(view->code, window->code, sizeof view->code);
        view->valid_s = MCP_CODE_VALID_S - (int) (since(core, window->shown_ms) / 1000);
        view->next_s = MCP_CODE_NEW_EVERY_S - (int) (since(core, window->shown_ms) / 1000);
        view->next_s = view->next_s > 0 ? view->next_s : 0;
    }
    char id[MCP_ID];
    if (view->page == CAP_MCP_CHECKING && mcp_key_id(core->exchange.key.open, id)) {
        snprintf(view->number, sizeof view->number, "%.4s %.4s", id, id + 4);
    }
    if (view->page == CAP_MCP_ASKING) {
        strcpy(view->asking, core->exchange.label);
        view->replaced = record_held(core) && !record->owes && strcmp(record->account, core->exchange.account);
    }
    view->ended = core->ended;
    if (record_held(core)) {
        view->live = record->trusted;
        view->connected = core->session.text[0] != '\0';
        view->ended = !record->trusted && !record->owes;
        view->unsaved = core->unsaved;
        strcpy(view->account, record->owes ? "" : record->label);
        view->until = (int64_t) record->until;
        view->renew = core->renew;
        view->permissions = record->permissions;
        view->refused = core->refused;
    }
}

static void page_open(mcp_core_t *core, bool by_hand)
{
    core->touched_ms = core->world.uptime_ms();
    if (by_hand) {
        core->tries = 0;   /* a person may always go on, whatever a stranger tried */
    } else if (tries_used(core)) {
        core->page = pairing_open(core) ? core->page : CAP_MCP_TOO_MANY;
        return;
    }
    if (!pairing_open(core)) {
        core->page = CAP_MCP_REACHING;
        core->busy_ms = core->window_again_ms = 0;
    } else if (core->up && core->dialed == MCP_DIAL_PAIRING && core->exchange.stage == STAGE_NONE && core->windows[0].code[0] &&
               since(core, core->windows[0].shown_ms) >= WINDOW_AGAIN_MS) {
        window_open(core);   /* a person wants another code; the one before it still works */
    }
}

static void page_leave(mcp_core_t *core)
{
    if (core->exchange.stage == STAGE_ASKING) {
        answer_send(core, "refuse", 0, NULL);
    }
    core->unsaved &= core->save_due;
    if (core->page != CAP_MCP_FINISHING) {   /* allowed: the certificate still comes with the page gone */
        pairing_end(core, CAP_MCP_PAGE_CLOSED);
    }
    core->renew = false;
}

static void permission_set(mcp_core_t *core, int permission, bool on)
{
    if (!core->record.trusted || permission <= MCP_SCREENS || permission >= MCP_PERMISSIONS) {
        return;
    }
    unsigned bit = 1u << permission, before = core->record.permissions;
    core->record.permissions = (uint8_t) (on ? before | bit : before & ~bit);
    if (core->record.permissions == before) {
        return;
    }
    core->unsaved = !record_save(core);
    if (core->unsaved && on) {
        core->record.permissions = (uint8_t) before;   /* what is not stored is not given */
        return;
    }
    core->save_due = core->unsaved;   /* withdrawn it stays, and the flash is asked again */
    core->save_ms = core->world.uptime_ms();
    if (!on) {
        core->world.stop_tools(bit);
    }
    core_status(core);
}

void mcp_person(mcp_core_t *core, cap_mcp_act_t act, int permission)
{
    switch (act) {
    case CAP_MCP_PAIR:
        page_open(core, permission != 0);
        break;
    case CAP_MCP_LEAVE:
        page_leave(core);
        break;
    case CAP_MCP_ALLOW:
        allow(core);
        break;
    case CAP_MCP_REFUSE:
        if (core->exchange.stage == STAGE_ASKING) {
            answer_send(core, "refuse", 0, NULL);
            pairing_end(core, CAP_MCP_REFUSED);
        }
        break;
    case CAP_MCP_RENEW:
        trust_renew(core);
        break;
    case CAP_MCP_DECLINE:
        if (core->record.trusted) {
            core->renew = false;
            core->record.declined = true;
            record_save(core);
        }
        break;
    case CAP_MCP_GRANT:
    case CAP_MCP_WITHDRAW:
        permission_set(core, permission, act == CAP_MCP_GRANT);
        break;
    case CAP_MCP_UNPAIR:
        if (record_held(core) && !core->record.owes) {
            core->refused = NULL;
            trust_end(core, true);
        }
        break;
    }
}

bool mcp_code_read(const char *typed, char code[CAP_MCP_CODE_MAX])
{
    size_t count = 0;
    for (; *typed; typed++) {
        char letter = *typed >= 'a' && *typed <= 'z' ? (char) (*typed - 32) : *typed;
        if (letter == ' ' || letter == '-') {
            continue;
        }
        letter = letter == 'O' ? '0' : letter == 'I' || letter == 'L' ? '1' : letter;
        if (count == MCP_CODE_CHARACTERS || !strchr(MCP_CODE_ALPHABET, letter)) {
            return false;
        }
        code[count++] = letter;
    }
    code[count] = '\0';
    return count == MCP_CODE_CHARACTERS;
}
