/* LAB-13: the control channel's SCROLL and SCROLLTO on the records build, cut out of panel/main/ctrl_channel.c by
 * test_ctrl_scroll.py: a line handled as handle_line() handles it, then run_scroll() as ctrl_service() runs it, which
 * finds the node by its id through lumilang_node_reveal(). @req LAB-13 @req LAB-1 */
#include <stdarg.h>

#include "lumilang_records_rig.h"

static char got[320];
static char s_said[1024];

/* What the cut prints and replies, kept for the checks. */
static int said(const char *format, ...)
{
    size_t used = strlen(s_said);
    va_list arguments;
    va_start(arguments, format);
    int length = vsnprintf(s_said + used, sizeof s_said - used, format, arguments);
    va_end(arguments);
    return length;
}

enum { CTRL_PLUG_NONE };
static void defer(volatile bool *flag, int op) { *flag = op == CTRL_PLUG_NONE; }
#define printf said
#define reply(...) said(__VA_ARGS__)
#include "ctrl_scroll_cut.inc"
#undef printf

#define ROWS 20
#define ROW_HEIGHT 40

/* A 200 px scroller over ROWS rows 100 px wide and ROW_HEIGHT px tall, and a box under it. */
static void boot_list(void)
{
    static char document[4096];
    int used = snprintf(document, sizeof document, "{\"lumilang\":1,\"id\":\"scroll\",\"root\":{\"type\":\"col\",\"children\":["
                        "{\"type\":\"col\",\"id\":\"list\",\"height\":200,\"scroll\":\"y\",\"children\":[");
    for (int row = 1; row <= ROWS; row++)
        used += snprintf(document + used, sizeof document - (size_t) used, "%s{\"type\":\"box\",\"id\":\"row-%d\",\"width\":100,\"height\":%d}",
                         row > 1 ? "," : "", row, ROW_HEIGHT);
    snprintf(document + used, sizeof document - (size_t) used, "]},{\"type\":\"box\",\"id\":\"under\",\"height\":20}]}}");
    world();
    lumilang_report_t report;
    rig_load(document, "{}", &report);
    lumilang_dump_record_t row;
    check("setup: the document built", rig_record("list", &row) && rig_record("row-20", &row), "no list or row-20 is shown");
}

/* `line` handled, then the deferred scroll run; what both printed. */
static const char *send(const char *line)
{
    char copy[96];
    snprintf(copy, sizeof copy, "%s", line);
    s_said[0] = 0;
    scroll_line(copy);
    if (s_scroll_pending) {
        s_scroll_pending = false;   /* as deferred_take() does */
        run_scroll();
    }
    rig_run(rig_now() + 20);
    return s_said;
}

static lumilang_dump_record_t list_row(void)
{
    lumilang_dump_record_t row = { 0 };
    rig_record("list", &row);
    return row;
}

static void scroll_puts_offset(void)
{
    boot_list();
    const char *reply_text = send("SCROLL list 120");
    lumilang_dump_record_t list = list_row();
    snprintf(got, sizeof got, "said '%s', the list at %d of %d", reply_text, list.scroll_at, list.scroll_max);
    expect("SCROLL list 120 is acknowledged and puts the list at 120 px", !strcmp(reply_text, "@@OK SCROLL list 120\n") &&
           list.scroll_at == 120 && list.scroll_max > 120);
}

static void scroll_held_to_content(void)
{
    boot_list();
    send("SCROLL list 99999");
    lumilang_dump_record_t list = list_row();
    snprintf(got, sizeof got, "the list at %d of %d", list.scroll_at, list.scroll_max);
    expect("an offset past the end is held at the farthest the content goes", list.scroll_max > 0 && list.scroll_at == list.scroll_max);
    send("SCROLL list -50");
    list = list_row();
    snprintf(got, sizeof got, "the list at %d", list.scroll_at);
    expect("and one before the start at 0", list.scroll_at == 0);
}

static void scroll_to_brings_into_view(void)
{
    boot_list();
    const char *reply_text = send("SCROLLTO row-18");
    lumilang_dump_record_t list = list_row(), row = { 0 };
    rig_record("row-18", &row);
    char want[160];
    snprintf(want, sizeof want, "\"x\":%d,\"y\":%d,\"w\":%d,\"h\":%d,", (int) row.area.x1, (int) row.area.y1,
             (int) (row.area.x2 - row.area.x1 + 1), (int) (row.area.y2 - row.area.y1 + 1));
    snprintf(got, sizeof got, "said '%s', the list at %d, row-18 at y %d..%d in %d..%d", reply_text, list.scroll_at,
             (int) row.area.y1, (int) row.area.y2, (int) list.area.y1, (int) list.area.y2);
    expect("SCROLLTO row-18 scrolls the list until the row shows whole, and says where it landed",
           !strncmp(reply_text, "@@OK SCROLLTO row-18\n@@SCROLLTO {\"id\":\"row-18\",", 47) && strstr(reply_text, want) &&
           strstr(reply_text, "\"visible\":true}") && list.scroll_at > 0 && row.area.y1 >= list.area.y1 && row.area.y2 <= list.area.y2);
}

static void unknown_id_refused(void)
{
    boot_list();
    const char *reply_text = send("SCROLLTO nothing");
    snprintf(got, sizeof got, "said '%s'", reply_text);
    expect("SCROLLTO of an id no node has is refused naming it",
           !strcmp(reply_text, "@@OK SCROLLTO nothing\n@@ERR no node with id nothing\n"));
    reply_text = send("SCROLL nothing 40");
    snprintf(got, sizeof got, "said '%s', the list at %d", reply_text, list_row().scroll_at);
    expect("and so is SCROLL, leaving the list where it was",
           !strcmp(reply_text, "@@OK SCROLL nothing 40\n@@ERR no node with id nothing\n") && list_row().scroll_at == 0);
}

RUN_ALL(scroll_puts_offset, scroll_held_to_content, scroll_to_brings_into_view, unknown_id_refused)
