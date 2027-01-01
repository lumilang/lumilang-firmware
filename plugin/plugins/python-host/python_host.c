/*
 * The Python app host: a stored Python app (PLG-103) is a LumiLang document whose top-level `script` the python
 * capability runs. Lent one by the runtime's store (plug.h), this shows that document as its own view; the
 * renderer starts the script when it goes up and stops it when it goes. No app is named here, and no binding
 * is added: the script reaches only what cap_python's `lumilang` module gives every script, and the network only under
 * the grant the app's stored bytes lead with (plugc's python_app_bytes), after a yes (PLG-150). Experimental.
 */
/* @req PLG-103 @req PLG-124 @req PLG-134 @req PLG-150 */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_python.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "json_stream.h"
#include "plug.h"

static const char *TAG = "python.host";

/* Linked only where the image carries the session's worker (PLG-134); NULL elsewhere, so a grant is refused. */
__attribute__((weak)) bool cap_python_lend_network(const uint8_t digest[32]);
__attribute__((weak)) bool cap_python_grant_fits(const uint8_t digest[32], const char *script, size_t length);
__attribute__((weak)) const char *cap_python_over(void);

__attribute__((weak)) void cap_python_lend_secrets(const char *app);
__attribute__((weak)) bool cap_python_secret_kept(const char *app, size_t *row, char *out, size_t room);

/* The network for the app of `digest`, and with it the secrets kept under the id the store holds that app by (SEC-67); NULL: neither, to none. */
static void lend_network(const uint8_t digest[32])
{
    if (cap_python_lend_network) cap_python_lend_network(digest);
    if (cap_python_lend_secrets) cap_python_lend_secrets(digest ? plug_loan_id() : NULL);
}

#define PYTHON_HOST_DOC_MAX (CAP_PYTHON_SOURCE_MAX * 4u)   /* the script and the scene it draws */
#ifndef PANEL_NETWORK_CONSENT
#ifdef ESP_PLATFORM
#define PANEL_NETWORK_CONSENT 0   /* no worker: a granted app is refused, so the question is not linked */
#else
#define PANEL_NETWORK_CONSENT 1
#endif
#endif
#define CAN_ASK (PANEL_NETWORK_CONSENT != 0)   /* 0 in the APK too: only an app it carries has the network (APP-16) */

static char *s_doc;   /* the lent app's document, NUL-terminated; NULL while none is lent */
static uint8_t s_digest[32];   /* the grant a yes lends */
static bool s_drawn;   /* the question as it stands has been handed to the renderer: a press before that answers nothing */

/* The panel's own words in place of the app: its screen consent_ask, the question, or with `refused` the note after a no. @req PLG-150 */
typedef enum { PANEL_NONE, PANEL_ASK, PANEL_REFUSED, PANEL_OVER } panel_view_t;
static panel_view_t s_panel;
static char *s_panel_doc;   /* that screen inflated, of PANEL_OVER its reason; NULL while none is shown, or when it could not be read */

/* True while the question on the glass is this plugin's own, not an app's document (plug.h own_view). */
static bool s_own_view;

/* `mark` in the question replaced by `text`. A question with no memory to say it in is dropped: what is not said is not asked. */
static void say_in_question(const char *mark, const char *text)
{
    char *at = s_panel_doc ? strstr(s_panel_doc, mark) : NULL;
    if (!at) return;
    size_t room = strlen(s_panel_doc) + strlen(text) + 1;
    char *said = malloc(room);
    if (said) snprintf(said, room, "%.*s%s%s", (int) (at - s_panel_doc), s_panel_doc, text, at + strlen(mark));
    free(s_panel_doc);
    s_panel_doc = said;
}

/* What the question asks for: which app, "This app (<id>) can then reach ...", and each secret a person stored for it with the one
 * address it goes to, for a yes sends them along (SEC-67). The marks are consent_ask.lumi.json's. */
static void name_the_question(void)
{
    const char *app = plug_loan_id();   /* the store's id, not the app's own claim */
    say_in_question("$", app[0] ? app : "?");
    char count[] = "0";   /* one digit: held where the rows are read, python_dev_session.c */
    size_t row = 0;
    char kept[120], said[200];   /* a secret's name, 15, and origin, 95, in a label */
    while (cap_python_secret_kept && cap_python_secret_kept(app, &row, kept, sizeof kept)) {
        count[0]++;
        say_in_question("|| 1", "|| 0");   /* the line about secrets is hidden until there is one */
        /* A label each: the renderer cuts a text at 256 bytes, and a secret cut off would go unasked. */
        snprintf(said, sizeof said, "\"},{\"type\":\"label\",\"class\":\"reach\",\"hidden\":\"{refused}\",\"max-lines\":8,\"text\":\"%s$", kept);
        say_in_question("$", said);
    }
    say_in_question("$", "");
    say_in_question("#", count);   /* all of them, also those the glass has no room to show at once */
}

/* The question's text whole, a piece at a time: its marks are filled in before it is parsed (FMT-31's exception). */
static bool hold_piece(void *unused, const char *text, size_t length)
{
    (void) unused;
    size_t held = s_panel_doc ? strlen(s_panel_doc) : 0;
    char *grown = realloc(s_panel_doc, held + length + 1);
    if (!grown) return false;
    memcpy(grown + held, text, length);
    grown[held + length] = '\0';
    s_panel_doc = grown;
    return true;
}

static void drop_panel_doc(void)
{
    free(s_panel_doc);
    s_panel_doc = NULL;
}

static void show_panel(panel_view_t shown)
{
    drop_panel_doc();
    s_panel = shown;
    s_own_view = shown != PANEL_NONE;
    s_drawn = false;
    if (shown != PANEL_NONE && !plug_builtin("consent_ask", hold_piece, NULL)) drop_panel_doc();
    if (shown == PANEL_ASK) name_the_question();
}

/* The app's screen gives way to this once its script has ended by a fault or a stop: what it showed would age unseen. @req PLG-190 */
static void show_over(const char *why)
{
    char *kept = strdup(why);   /* the app's end is forgotten once its document goes */
    if (!kept) return;   /* asked again on the next tick */
    show_panel(PANEL_NONE);
    s_panel = PANEL_OVER;
    s_panel_doc = kept;
    plug_refresh(NULL);
}

static const char *over_view(void)
{
    plug_doc_writer_t *writer = plug_view_write_begin();
    plug_doc_write(writer,
        "{\"lumilang\":1,\"id\":\"python_host_over\",\"classes\":{\"heading\":{\"font\":\"title\",\"color\":\"fg\"},\"words\":{\"font\":\"label\",\"color\":\"fg\"},"
        "\"answer\":{\"font\":\"label\",\"color\":\"fg\",\"background-color\":\"surface-3\",\"border-radius\":6}},"
        "\"root\":{\"type\":\"col\",\"width\":\"fill\",\"height\":\"fill\",\"padding\":\"4mm\",\"gap\":\"2mm\",\"justify\":\"center\",\"align\":\"center\",\"children\":["
        "{\"type\":\"label\",\"id\":\"python_host_over_title\",\"class\":\"heading\",\"width\":\"fill\",\"text-align\":\"center\",\"text\":\"");
    plug_doc_write(writer, s_doc ? "App stopped" : "App not started");   /* without a document nothing of it ran */
    plug_doc_write(writer,
        "\"},"
        "{\"type\":\"label\",\"id\":\"python_host_over_why\",\"class\":\"words\",\"width\":\"fill\",\"text-align\":\"center\",\"text-overflow\":\"wrap\",\"max-lines\":3,\"text\":\"");
    plug_doc_write_text(writer, s_panel_doc);   /* an exception's text is the app's own @req SEC-30 */
    plug_doc_write(writer, !s_doc ? "\"}]}}" :
        "\"},"
        "{\"type\":\"button\",\"id\":\"python_host_again\",\"class\":\"answer\",\"width\":\"30mm\",\"height\":\"9mm\",\"text\":\"Start again\",\"on\":{\"tap\":{\"emit\":\"app.again\"}}}]}}");
    return plug_view_written(writer);
}

static const char NONE_VIEW[] =
    "{\"lumilang\":1,\"id\":\"python_host\",\"root\":{\"type\":\"col\",\"width\":\"fill\",\"height\":\"fill\","
    "\"padding\":\"2mm\",\"justify\":\"center\",\"align\":\"center\",\"children\":["
    "{\"type\":\"label\",\"id\":\"python_host_none\",\"text\":\"No Python app is open\"}]}}";

/* A Python app is a JSON object with a top-level "script"; anything else is some other host's. */
static bool is_python_app(const uint8_t *bytes, size_t len)
{
    size_t at = 0;
    while (at < len && (bytes[at] == ' ' || bytes[at] == '\n' || bytes[at] == '\r' || bytes[at] == '\t')) at++;
    static const char key[] = "\"script\"";
    if (at == len || bytes[at] != '{') return false;
    for (size_t probe = at; probe + sizeof key - 1 <= len; probe++)
        if (!memcmp(bytes + probe, key, sizeof key - 1)) return true;
    return false;
}

/* PSRAM where the part is (the python heap needs it on a board); a host's one heap where none is. */
static uint32_t app_memory(void)
{
    return heap_caps_get_total_size(MALLOC_CAP_SPIRAM) ? MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT : MALLOC_CAP_8BIT;
}

static int hex_digit(uint8_t character)
{
    return character >= '0' && character <= '9' ? character - '0'
         : character >= 'a' && character <= 'f' ? character - 'a' + 10 : -1;
}

/* Some of an app's JSON text. */
typedef struct { const uint8_t *at, *end; } span_t;

static const uint8_t *past_space(const uint8_t *at, const uint8_t *end)
{
    while (at < end && memchr(" \t\r\n", *at, 4)) at++;
    return at;
}

/* Past the JSON value at `at`, whatever it nests; `end` when it is not finished. */
static const uint8_t *past_value(const uint8_t *at, const uint8_t *end)
{
    unsigned depth = 0;
    bool quoted = false;
    for (; at < end; at++) {
        if (quoted) {
            if (*at == '\\' && at + 1 < end) at++;
            else if (*at == '"') quoted = false;
        } else if (*at == '"') quoted = true;
        else if (*at == '{' || *at == '[') depth++;
        else if (!depth && (*at == ',' || *at == '}' || *at == ']')) return at;
        else if (*at == '}' || *at == ']') depth--;
    }
    return end;
}

/* The app's top-level members the host reads: `script` and `hardware` with the one comma that goes with it; `at` NULL for an absent one. */
typedef struct { span_t script, hardware, cut; bool twice; } members_t;

static bool named(span_t name, const char *wanted)
{
    size_t length = strlen(wanted);
    return (size_t) (name.end - name.at) == length && !memcmp(name.at, wanted, length);
}

/* The member after the brace or comma at `before`; false when there is none to read. */
static bool member_read(const uint8_t *before, const uint8_t *end, span_t *name, span_t *value)
{
    name->at = past_space(before + 1, end);
    const uint8_t *quote = name->at < end && *name->at == '"' ? memchr(name->at + 1, '"', (size_t) (end - name->at - 1)) : NULL;
    if (!quote) return false;
    name->end = quote + 1;
    const uint8_t *colon = past_space(name->end, end);
    if (colon == end || *colon != ':') return false;
    value->at = past_space(colon + 1, end);
    value->end = past_value(value->at, end);
    return true;
}

/* @cost O(length) once an app opens; length <= PYTHON_HOST_DOC_MAX */
static members_t members_of(const uint8_t *bytes, size_t length)
{
    members_t found = { 0 };
    const uint8_t *end = bytes + length, *before = past_space(bytes, end);   /* at the brace or comma before a member */
    span_t name, value;
    while (before < end && *before != '}' && member_read(before, end, &name, &value)) {
        if (!found.script.at && named(name, "\"script\"")) found.script = value;
        if (named(name, "\"hardware\"")) {
            found.twice = found.hardware.at != NULL;
            found.hardware = value;
            bool last = value.end == end || *value.end != ',';
            found.cut = last && *before == ',' ? (span_t) { before, value.end } : (span_t) { name.at, last ? value.end : value.end + 1 };
        }
        before = value.end;
    }
    return found;
}

/* `{"network":"<64 lowercase hex>"}`, spaced as it may be, into `digest`; anything else is no grant this panel knows. */
static bool grant_read(const members_t *app, uint8_t digest[32])
{
    static const char NETWORK[] = "{\"network\":\"", TAIL[] = "\"}";
    enum { HEX = sizeof NETWORK - 1, WHOLE = HEX + 64 + sizeof TAIL - 1 };
    char text[WHOLE];
    size_t held = 0;
    for (const uint8_t *at = app->hardware.at; (at = past_space(at, app->hardware.end)) < app->hardware.end; at++) {
        if (held == WHOLE) return false;
        text[held++] = (char) *at;
    }
    if (app->twice || held != WHOLE || memcmp(text, NETWORK, HEX) || memcmp(text + HEX + 64, TAIL, sizeof TAIL - 1)) return false;
    for (size_t index = 0; index < 32; index++) {
        int high = hex_digit((uint8_t) text[HEX + index * 2]), low = hex_digit((uint8_t) text[HEX + index * 2 + 1]);
        if (high < 0 || low < 0) return false;
        digest[index] = (uint8_t) (high << 4 | low);
    }
    return true;
}

typedef struct { const uint8_t *digest; bool other; } compared_t;

static void compare_script(void *context, size_t path, const char *script, size_t length, bool truncated)
{
    compared_t *compared = context;
    (void) path;
    compared->other = !truncated && !cap_python_grant_fits(compared->digest, script, length);
}

/* True when the grant is another script's: said before the question, as the network would be refused after a yes all the same. */
static bool script_changed(span_t script, const uint8_t digest[32])
{
    static const char *const PATHS[] = { "/s" };
    compared_t compared = { digest, false };
    size_t room = script.at ? (size_t) (script.end - script.at) : 0;
    char *decoded = room && cap_python_grant_fits ? heap_caps_malloc(room, app_memory()) : NULL;
    json_stream_t *stream = decoded ? json_stream_open(PATHS, 1, decoded, room, compare_script, &compared) : NULL;
    if (stream && json_stream_feed(stream, "{\"s\":", 5) && json_stream_feed(stream, script.at, room)) json_stream_feed(stream, "}", 1);
    json_stream_close(stream);
    heap_caps_free(decoded);
    return compared.other;   /* no memory to look: the capability compares again before it lends anything */
}

/* The panel's words in place of an app that is not started, which then asks for nothing and runs nothing. */
static esp_err_t not_started(const char *why)
{
    ESP_LOGW(TAG, "not started: %s", why);
    lend_network(NULL);
    show_panel(PANEL_NONE);
    heap_caps_free(s_doc);
    s_doc = NULL;
    s_panel_doc = strdup(why);
    if (!s_panel_doc) return ESP_ERR_NO_MEM;
    s_panel = PANEL_OVER;
    return ESP_OK;
}

/* Lends a granted app's network on a kept yes, else asks for it; any other app is lent none. @req PLG-150 */
static void settle_grant(bool granted, const uint8_t digest[32])
{
    bool allowed = granted && plug_loan_allowed();
    show_panel(CAN_ASK && granted && !allowed ? PANEL_ASK : PANEL_NONE);
    if (s_panel) memcpy(s_digest, digest, sizeof s_digest);   /* held for the answer */
    lend_network(allowed ? digest : NULL);
}

/* What keeps the app of `members` from starting, for the person to read; else NULL, and its grant in `digest`. */
static const char *grant_fault(const members_t *app, uint8_t digest[32])
{
    if (!app->hardware.at) return NULL;
    if (!grant_read(app, digest)) return "Its network grant cannot be read. It is \"hardware\": {\"network\": the script's sha256}.";
    if (!app->script.at) return "Its text ends before its script: it is not whole JSON.";
    return script_changed(app->script, digest) ? "Its script was changed after it got its network grant. Install the app again." : NULL;
}

/* plug.h's reload(): NULL gives the lent document back; bytes are copied, so the caller keeps its own. */
static esp_err_t reload(const uint8_t *bytes, size_t len)
{
    if (bytes == NULL) {
        lend_network(NULL);
        show_panel(PANEL_NONE);
        heap_caps_free(s_doc);
        s_doc = NULL;
        return ESP_OK;
    }
    if (!is_python_app(bytes, len)) return ESP_ERR_NOT_SUPPORTED;
    if (!cap_python_ready()) {
        ESP_LOGW(TAG, "a Python app was offered, and this panel has no python heap: not opened");
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (len > PYTHON_HOST_DOC_MAX) {
        ESP_LOGW(TAG, "a Python app of %u bytes is refused: %u is the bound", (unsigned) len,
                 (unsigned) PYTHON_HOST_DOC_MAX);
        return ESP_ERR_INVALID_SIZE;
    }
    uint8_t digest[32];
    members_t app = members_of(bytes, len);
    bool granted = app.hardware.at != NULL;
    if (granted && !cap_python_lend_network) {
        ESP_LOGW(TAG, "a Python app granted the network, and this image runs no such app: not opened");
        return ESP_ERR_NOT_SUPPORTED;
    }
    const char *fault = grant_fault(&app, digest);
    if (fault) return not_started(fault);
    if (!granted) app.cut = (span_t) { bytes + len, bytes + len };   /* only a grant is cut */
    size_t head = (size_t) (app.cut.at - bytes), rest = (size_t) (app.cut.end - bytes);
    char *copy = heap_caps_malloc(head + len - rest + 1, app_memory());
    if (copy == NULL) {
        ESP_LOGW(TAG, "no %u bytes for a Python app's document: not opened", (unsigned) len);
        return ESP_ERR_NO_MEM;
    }
    settle_grant(granted, digest);   /* a question that stood is closed and asked anew for this app */
    memcpy(copy, bytes, head);
    memcpy(copy + head, bytes + rest, len - rest);
    copy[head + len - rest] = '\0';
    heap_caps_free(s_doc);
    s_doc = copy;
    return ESP_OK;
}

static esp_err_t init(void)
{
    return ESP_OK;
}

static const char *view(void)
{
    if (s_panel) {   /* never the app while the panel speaks */
        s_drawn = s_panel == PANEL_ASK && s_panel_doc;
        if (s_panel == PANEL_OVER) return over_view();
        return s_panel_doc ? s_panel_doc : NONE_VIEW;
    }
    return s_doc ? s_doc : NONE_VIEW;
}

/* An app's verbs reach its script from the renderer (lumilang.on); the host takes only the question's answer. @req PLG-150 */
static void event(const char *verb)
{
    if (!verb) return;
    if (s_panel == PANEL_OVER && s_doc && !strcmp(verb, "app.again")) {
        show_panel(PANEL_NONE);
        plug_refresh(NULL);   /* the app's document is loaded anew, and its script with it */
        return;
    }
    if (s_panel != PANEL_ASK) return;   /* only the question takes an answer */
    bool allowed = !strcmp(verb, "network.allow");
    if (!allowed && strcmp(verb, "network.deny")) return;
    if (allowed && !s_drawn) return;   /* a yes answers a question that was drawn, and this one has not been (it changed under the press) */
    bool kept = false;
    if (allowed) {
        lend_network(s_digest);
        kept = plug_loan_allow();
    }
    ESP_LOGI(TAG, "network %s%s", allowed ? "allowed" : "denied", allowed && !kept ? ", not kept" : "");
    if (!allowed) {
        s_panel = PANEL_REFUSED;   /* the same screen, which then says the app has no network */
        plug_refresh("{\"refused\":1}");   /* a number: a place that reads a truth takes 0 or 1 */
        return;
    }
    show_panel(PANEL_NONE);
    plug_refresh(NULL);
}

static void tick(void)
{
    const char *why = s_doc && !s_panel && cap_python_over ? cap_python_over() : NULL;
    if (why) show_over(why);
}

/* The question's answer: only while the question is up, and only a press by hand completes it. */
static const char *const hand_verbs[] = { "network.allow", NULL };

const plug_api_t python_host_api = {
    .hand_verbs = hand_verbs,
    .own_view = &s_own_view,
    .init   = init,
    .view   = view,
    .tick   = tick,
    .event  = event,
    .reload = reload,
};
