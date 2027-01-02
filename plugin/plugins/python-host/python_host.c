/*
 * The Python app host (PLG-103): lent a stored app by the runtime's store (plug.h), it takes the document and the script out of the
 * bundle by its manifest's names, shows the document as its view and names the script to the core (plug_app_script()), which starts it
 * beside the document. The one-file form, the script a member of the document, opens as well (PLG-126). The script reaches the network
 * only under the document's grant and after a yes (PLG-150). Experimental.
 */
/* @req PLG-103 @req PLG-124 @req PLG-130 @req PLG-134 @req PLG-150 */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_python.h"
#include "lumibundle.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "json_stream.h"
#include "plug.h"

static const char *TAG = "python.host";

/* Linked only where the image carries the session's worker (PLG-134); NULL elsewhere, so a grant is refused. */
__attribute__((weak)) bool cap_python_lend_network(const uint8_t digest[32]);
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
static char *s_script;   /* and its script */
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
        snprintf(said, sizeof said, "\"},{\"type\":\"label\",\"class\":\"reach\",\"max-lines\":8,\"text\":\"%s$", kept);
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
        "{\"type\":\"label\",\"id\":\"python_host_over_title\",\"class\":\"heading\",\"width\":\"fill\",\"text-align\":\"center\",\"text\":\"App stopped\"},"
        "{\"type\":\"label\",\"id\":\"python_host_over_why\",\"class\":\"words\",\"width\":\"fill\",\"text-align\":\"center\",\"text-overflow\":\"wrap\",\"max-lines\":3,\"text\":\"");
    plug_doc_write_text(writer, s_panel_doc);   /* an exception's text is the app's own @req SEC-30 */
    plug_doc_write(writer,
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

typedef enum { GRANT_NONE, GRANT_LENT, GRANT_MALFORMED } grant_shape_t;

static int hex_digit(uint8_t character)
{
    return character >= '0' && character <= '9' ? character - '0'
         : character >= 'a' && character <= 'f' ? character - 'a' + 10 : -1;
}

/* The leading `{"hardware":{"network":"<64 lowercase hex>"},` exactly as plugc writes it, into `digest`, `*rest` at
 * the member after it; NONE when the bytes do not lead with `"hardware"`, MALFORMED for any other shape. */
static grant_shape_t lead_grant(const uint8_t *bytes, size_t length, uint8_t digest[32], size_t *rest)
{
    static const char HEAD[] = "{\"hardware\":", NETWORK[] = "{\"network\":\"", TAIL[] = "\"},\"";
    size_t head = sizeof HEAD - 1, network = sizeof NETWORK - 1, tail = sizeof TAIL - 1;
    if (length < head || memcmp(bytes, HEAD, head)) return GRANT_NONE;
    if (length < head + network + 64 + tail || memcmp(bytes + head, NETWORK, network)) return GRANT_MALFORMED;
    const uint8_t *hex = bytes + head + network;
    for (size_t index = 0; index < 32; index++) {
        int high = hex_digit(hex[index * 2]), low = hex_digit(hex[index * 2 + 1]);
        if (high < 0 || low < 0) return GRANT_MALFORMED;
        digest[index] = (uint8_t) (high << 4 | low);
    }
    if (memcmp(hex + 64, TAIL, tail)) return GRANT_MALFORMED;
    *rest = head + network + 64 + tail - 1;   /* at the next member's opening quote */
    return GRANT_LENT;
}

/* Lends a granted app's network on a kept yes, else asks for it; any other app is lent none. @req PLG-150 */
static void settle_grant(bool granted, const uint8_t digest[32])
{
    bool allowed = granted && plug_loan_allowed();
    show_panel(CAN_ASK && granted && !allowed ? PANEL_ASK : PANEL_NONE);
    if (s_panel) memcpy(s_digest, digest, sizeof s_digest);   /* held for the answer */
    lend_network(allowed ? digest : NULL);
}

/* PSRAM where the part is (the python heap needs it on a board); a host's one heap where none is. Zero-ended. */
static char *app_block(size_t bytes)
{
    uint32_t caps = heap_caps_get_total_size(MALLOC_CAP_SPIRAM) ? MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT : MALLOC_CAP_8BIT;
    return heap_caps_calloc(1, bytes + 1, caps);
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

/* The value of the top-level member `script`, and in `cut` the member with the one comma that goes with it; `at` NULL for none.
 * @cost O(length) once an app opens; length <= PYTHON_HOST_DOC_MAX */
static span_t former_script(const uint8_t *bytes, size_t length, span_t *cut)
{
    static const char NAME[] = "\"script\"";
    const uint8_t *end = bytes + length, *before = past_space(bytes, end);   /* at the brace or comma before a member */
    span_t name, value;
    while (before < end && *before != '}' && member_read(before, end, &name, &value)) {
        if (name.end - name.at == sizeof NAME - 1 && !memcmp(name.at, NAME, sizeof NAME - 1)) {
            bool last = value.end == end || *value.end != ',';
            *cut = last && *before == ',' ? (span_t) { before, value.end } : (span_t) { name.at, last ? value.end : value.end + 1 };
            return value;
        }
        before = value.end;
    }
    return (span_t) { NULL, NULL };
}

static void text_taken(void *taken, size_t path, const char *text, size_t length, bool truncated)
{
    (void) text;   /* it stands in the scratch already, zero-ended */
    (void) length;
    *(unsigned *) taken |= truncated ? 0 : 1u << path;
}

/* The string `value`, its escapes read; NULL when it is none or there is no memory. */
static char *text_of(span_t value)
{
    static const char *const PATHS[] = { "/s" };
    size_t room = (size_t) (value.end - value.at);
    unsigned taken = 0;
    char *text = room && *value.at == '"' ? app_block(room) : NULL;
    json_stream_t *stream = text ? json_stream_open(PATHS, 1, text, room, text_taken, &taken) : NULL;
    if (stream && json_stream_feed(stream, "{\"s\":", 5) && json_stream_feed(stream, value.at, room)) json_stream_feed(stream, "}", 1);
    json_stream_close(stream);
    if (taken) return text;
    heap_caps_free(text);
    return NULL;
}

/* The one-file form, an app stored before bundles or written in a browser (PLG-186): a document with the script as a top-level
 * member, which is cut out of it. */
static esp_err_t former_parts(const uint8_t *bytes, size_t length, char **document, char **script)
{
    if (length > PYTHON_HOST_DOC_MAX) return ESP_ERR_INVALID_SIZE;
    span_t cut = { bytes + length, bytes + length }, value = former_script(bytes, length, &cut);
    size_t head = (size_t) (cut.at - bytes), rest = (size_t) (bytes + length - cut.end);
    *document = app_block(head + rest);
    if (!*document) return ESP_ERR_NO_MEM;
    memcpy(*document, bytes, head);
    memcpy(*document + head, cut.end, rest);
    if (value.at && !(*script = text_of(value))) return ESP_ERR_INVALID_ARG;
    return ESP_OK;
}

/* The bundle's entry at `index`, inflated; NULL for one over the bound, a damaged one or no memory. */
static char *entry_text(const lumibundle_t *bundle, int index)
{
    lumibundle_entry_t entry;
    if (index < 0 || !lumibundle_entry(bundle, index, &entry) || entry.raw_len > PYTHON_HOST_DOC_MAX) return NULL;
    char *text = app_block(entry.raw_len);
    if (text && lumibundle_read(bundle, index, text, entry.raw_len, NULL) == LUMIBUNDLE_OK) return text;
    heap_caps_free(text);
    return NULL;
}

typedef struct { const lumibundle_t *bundle; char *text[2]; } named_entries_t;

/* A file name the manifest gives: its entry read, or the log's word on which one is missing. */
static void entry_named(void *context, size_t path, const char *name, size_t length, bool truncated)
{
    named_entries_t *named = context;
    int index = truncated ? -1 : lumibundle_find(named->bundle, name, length);
    if (index < 0) ESP_LOGW(TAG, "entry-missing:%.*s", (int) length, name);
    else if (!named->text[path]) named->text[path] = entry_text(named->bundle, index);
}

/* The manifest's `document` and `script` are the two entries read; no other entry is, whatever its name. @req PLG-130 */
static esp_err_t bundle_parts(const uint8_t *bytes, size_t length, char **document, char **script)
{
    static const char *const PATHS[] = { "/document", "/script" };
    char name[LUMIBUNDLE_MAX_NAME + 1];
    const lumibundle_limits_t limits = { 0 };   /* the format's own: what is not read costs nothing */
    lumibundle_t bundle;
    if (lumibundle_open(&bundle, bytes, length, lumibundle_port_ops(), &limits) != LUMIBUNDLE_OK) return ESP_ERR_INVALID_ARG;
    named_entries_t named = { &bundle, { NULL, NULL } };
    char *manifest = entry_text(&bundle, lumibundle_find(&bundle, "plugin.json", 11));
    json_stream_t *stream = manifest ? json_stream_open(PATHS, 2, name, sizeof name, entry_named, &named) : NULL;
    if (stream) json_stream_feed(stream, manifest, strlen(manifest));
    json_stream_close(stream);
    heap_caps_free(manifest);
    *document = named.text[0];
    *script = named.text[1];
    return *document && *script ? ESP_OK : ESP_ERR_INVALID_ARG;
}

/* The app's two parts out of the stored bytes; NOT_SUPPORTED for bytes that are another host's. @req PLG-130 */
static esp_err_t app_parts(const uint8_t *bytes, size_t length, char **document, char **script)
{
    if (is_python_app(bytes, length)) return former_parts(bytes, length, document, script);
    if (length < 4 || memcmp(bytes, LUMIBUNDLE_MAGIC, 4)) return ESP_ERR_NOT_SUPPORTED;
    return bundle_parts(bytes, length, document, script);
}

static void drop_app(void)
{
    heap_caps_free(s_doc);
    heap_caps_free(s_script);
    s_doc = s_script = NULL;
}

static esp_err_t refused(char *document, char *script, esp_err_t why, const char *said)
{
    ESP_LOGW(TAG, "a Python app is not opened: %s", said);
    heap_caps_free(document);
    heap_caps_free(script);
    return why;
}

/* plug.h's reload(): NULL gives the lent app back; its parts are copied, so the caller keeps its own. */
static esp_err_t reload(const uint8_t *bytes, size_t len)
{
    if (bytes == NULL) {
        lend_network(NULL);
        show_panel(PANEL_NONE);
        drop_app();
        return ESP_OK;
    }
    char *document = NULL, *script = NULL;
    esp_err_t taken = app_parts(bytes, len, &document, &script);
    if (taken == ESP_ERR_NOT_SUPPORTED) return taken;
    if (taken != ESP_OK) return refused(document, script, taken, "its document and script were not read");
    if (!cap_python_ready()) return refused(document, script, ESP_ERR_NOT_SUPPORTED, "this panel has no python heap");
    uint8_t digest[32];
    size_t rest = 0, length = strlen(document);
    grant_shape_t shape = lead_grant((const uint8_t *) document, length, digest, &rest);
    if (shape == GRANT_MALFORMED) return refused(document, script, ESP_ERR_INVALID_ARG, "its hardware grant is not the shape plugc writes");
    if (shape == GRANT_LENT && !cap_python_lend_network)
        return refused(document, script, ESP_ERR_NOT_SUPPORTED, "it was granted the network, and this image runs no such app");
    if (shape == GRANT_LENT) memmove(document + 1, document + rest, length - rest + 1);   /* a grant is cut: "{" and the members after it */
    settle_grant(shape == GRANT_LENT, digest);   /* a question that stood is closed and asked anew for this app */
    drop_app();
    s_doc = document;
    s_script = script;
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
    if (s_panel == PANEL_OVER && verb && !strcmp(verb, "app.again")) {
        show_panel(PANEL_NONE);
        plug_refresh(NULL);   /* the app's document is loaded anew, and its script with it */
        return;
    }
    if (s_panel != PANEL_ASK || verb == NULL) return;   /* only the question takes an answer */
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

extern const plug_api_t python_host_api;

/* @req PLG-130 */
const char *plug_app_script(const plug_entry_t *app)
{
    return app && app->api == &python_host_api && !s_panel ? s_script : NULL;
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
