/* @req SEC-29. mcp-app on a host with everything around it a line: what mcp-link says, whose press it was, what a tap emits. It prints
 * each state the app draws, each act it passes on and each input it reports. */
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_control.h"
#include "cap_mcp.h"
#include "esp_timer.h"
#include "plug.h"

extern const plug_api_t mcp_app_api;
__asm__(".section .rodata\n.global _binary_mcp_app_lumi_json_start\n_binary_mcp_app_lumi_json_start:\n.incbin \"" MCP_APP_DOCUMENT "\"\n.byte 0\n.text\n");

static cap_mcp_view_t s_view = {.known = true};
static int64_t s_now_us = 100000000, s_press_us;
static bool s_by_hand, s_active, s_held, s_front_free = true, s_draws = true, s_on_glass;
static const char *s_language = "en";
static cap_mcp_mail_t s_mail;
static uint32_t s_request;
static int s_documents;   /* the ones alive, so a leak is seen at the end */
static void (*s_watch)(void);

struct plug_doc { int state; };
const char plug_view_keep[] = "keep", plug_view_doc[] = "parsed";
static plug_doc_t *s_view_document;

static plug_doc_t *document_new(void)
{
    s_documents++;
    return calloc(1, sizeof(plug_doc_t));
}
void plug_doc_free(plug_doc_t *doc)
{
    s_documents -= doc != NULL;
    free(doc);
}
plug_doc_t *plug_doc_merge(const plug_doc_t *base, const plug_doc_t *over, bool keep_nulls, plug_doc_err_t *error)
{
    (void) base; (void) over; (void) keep_nulls; (void) error;
    return document_new();
}
bool plug_doc_state_fits(const plug_doc_t *doc) { return doc != NULL; }
const char *plug_view_parsed(plug_doc_t *doc) { s_view_document = doc; return plug_view_doc; }
/* The writer keeps the text, which the test reads as the document. */
struct plug_doc_writer { char text[20000]; size_t used; };
plug_doc_writer_t *plug_view_write_begin(void) { return calloc(1, sizeof(plug_doc_writer_t)); }
bool plug_doc_writef(plug_doc_writer_t *writer, const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    char *at = writer->text + writer->used;
    int size = vsnprintf(at, sizeof writer->text - writer->used, format, arguments);
    if (writer->used && at[-1] == ',' && (*at == ']' || *at == '}')) {
        memmove(at - 1, at, (size_t) size-- + 1);
    }
    writer->used += (size_t) size;
    va_end(arguments);
    return true;
}
bool plug_doc_write(plug_doc_writer_t *writer, const char *text)
{
    return plug_doc_writef(writer, "%s", text);
}
const char *plug_view_written(plug_doc_writer_t *writer)
{
    for (char *at = writer->text; (at = strchr(at, '\n')) != NULL; ) {
        *at = ' ';
    }
    printf("document\t%s\n", writer->text);
    free(writer);
    return plug_view_parsed(document_new());
}
bool plug_view_on_glass(void) { return s_on_glass; }
static void draw(void)
{
    const char *view = mcp_app_api.view();
    s_on_glass = true;
    printf("view\t%s\n", view == plug_view_doc || view == plug_view_keep ? view : "file");
    if (view == plug_view_doc) {
        plug_doc_free(s_view_document);
    }
}
void plug_refresh(const char *state_json) { draw(); printf("state\t%s\n", state_json); }
void plug_refresh_doc(plug_doc_t *state) { draw(); plug_doc_free(state); }
void plug_patch_doc(plug_doc_t *state) { printf("patched\n"); plug_doc_free(state); }
esp_err_t plug_render_result(const char **report) { *report = ""; return s_draws ? ESP_OK : ESP_FAIL; }
bool plug_watch(void (*watch)(void)) { s_watch = watch; return true; }
void plug_every(uint32_t ms) { (void) ms; }
void plug_hold_front(bool hold) { s_held = hold; }
void plug_back_consumed(void) { printf("back-consumed\n"); }
bool plug_front(const char **held_by)
{
    (void) held_by;
    if (s_front_free && !s_active) {
        s_active = true;
        printf("opened\n");
        draw();
    }
    return s_active;
}
const char *plug_language(void) { return s_language; }
int64_t esp_timer_get_time(void) { return s_now_us; }
bool cap_control_hand_press(uint32_t *age_ms) { *age_ms = (uint32_t) ((s_now_us - s_press_us) / 1000); return s_by_hand; }

void cap_mcp_read(cap_mcp_view_t *view) { *view = s_view; }
bool cap_mcp_act(cap_mcp_act_t act, int permission) 
{
    if (act == CAP_MCP_PAIR) {
        s_view.page = CAP_MCP_REACHING;   /* as mcp-link's view_expect() */
    }
    printf("act\t%d\t%d\n", act, permission);
    return true;
}
const char *cap_mcp_permission(int permission) { (void) permission; return ""; }
cap_mcp_mail_t cap_mcp_mail(plug_doc_t **document, uint32_t *request)
{
    cap_mcp_mail_t kind = s_mail;
    s_mail = CAP_MCP_NOTHING;
    *document = kind == CAP_MCP_SCREEN || kind == CAP_MCP_STATE ? document_new() : NULL;
    *request = s_request;
    return kind;
}
void cap_mcp_shown(uint32_t request, const char *why) { printf("shown\t%" PRIu32 "\t%s\n", request, why ? why : ""); }
void cap_mcp_on_glass(bool shown) { printf("glass\t%d\n", shown); }
void cap_mcp_input(const char *id, const char *value) { printf("input\t%s\t%s\n", id, value ? value : ""); }

static void tick(void)
{
    if (s_active) {
        mcp_app_api.tick();
    } else {
        s_watch();
    }
}

static char s_code[9] = "7K2QX9MD";

/* page live replaced renew permissions account asking refused ended unsaved */
static void view_read(const char *fields)
{
    if (!strcmp(fields, "unread")) {   /* the panel just started: mcp-link has not read its record */
        s_view = (cap_mcp_view_t) {0};
        return;
    }
    static char account[CAP_MCP_LABEL_MAX], asking[CAP_MCP_LABEL_MAX], refused[32];
    int page, live, replaced, renew, ended, unsaved;
    unsigned permissions;
    sscanf(fields, "%d %d %d %d %u %64s %64s %31s %d %d", &page, &live, &replaced, &renew, &permissions, account, asking, refused, &ended, &unsaved);
    s_view = (cap_mcp_view_t) {.known = true, .page = (cap_mcp_page_t) page, .live = live, .replaced = replaced, .renew = renew, .permissions = permissions, .ended = ended, .unsaved = unsaved,
                               .until = 1798904800, .valid_s = 598, .next_s = 251, .refused = refused[0] == '-' ? NULL : refused};
    strcpy(s_view.account, account);
    strcpy(s_view.asking, asking);
    strcpy(s_view.number, page == CAP_MCP_CHECKING ? "93aa 34dc" : "");
    strcpy(s_view.code, s_code);
}

int main(void)
{
    static char line[1000];
    setenv("TZ", "CET-1CEST,M3.5.0,M10.5.0/3", 1);
    setvbuf(stdout, NULL, _IOFBF, 65536);
    mcp_app_api.init();
    while (fgets(line, sizeof line, stdin)) {
        line[strcspn(line, "\n")] = '\0';
        const char *rest = line + strcspn(line, " ");
        rest += *rest == ' ';
        if (!strncmp(line, "view ", 5)) {
            view_read(rest);
            tick();
        } else if (!strncmp(line, "code ", 5)) {
            snprintf(s_code, sizeof s_code, "%s", rest);
        } else if (!strncmp(line, "pass ", 5)) {
            s_now_us += atoll(rest) * 1000;
            tick();
        } else if (!strncmp(line, "press ", 6)) {   /* hand or verb: a press begins now */
            s_by_hand = !strcmp(rest, "hand");
            s_press_us = s_now_us;
        } else if (!strncmp(line, "emit ", 5)) {
            mcp_app_api.event(rest);
        } else if (!strncmp(line, "value ", 6)) {
            mcp_app_api.event_value("moved", rest, 21.5);
        } else if (!strcmp(line, "open")) {
            s_active = true;
            draw();
            tick();
        } else if (!strcmp(line, "close")) {
            s_active = s_on_glass = false;
            mcp_app_api.stop();
        } else if (!strncmp(line, "mail ", 5)) {    /* 1 screen, 2 state, 3 removal; the request */
            int kind;
            sscanf(rest, "%d %" SCNu32, &kind, &s_request);
            s_mail = (cap_mcp_mail_t) kind;
            tick();
        } else if (!strncmp(line, "set ", 4)) {
            *(!strncmp(rest, "front", 5) ? &s_front_free : &s_draws) = atoi(strchr(rest, ' ') + 1);
        } else if (!strncmp(line, "language ", 9)) {
            s_language = !strcmp(rest, "de") ? "de-AT" : NULL;
        } else {
            printf("unknown\n");
        }
        printf("held\t%d\t%d\n.\n", s_held, s_documents);
        fflush(stdout);
    }
    return 0;
}
