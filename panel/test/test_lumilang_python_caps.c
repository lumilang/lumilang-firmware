/*
 * The python capability is announced by lumilang_capabilities() once it is up, and not before; and a script's key the
 * renderer refuses is named in no log line.
 * @req PLG-102
 *
 *     python3 panel/test/test_lumilang_python_caps.py
 */
#include <unistd.h>

#include "cap_python.h"
#include "lumilang_records_rig.h"

#define cap_python_up double_up   /* the double's, so the test keeps the host the engine lends */
#include "../../plugin/host/fakes/fake_cap_python.c"   /* the capability's double: ready after cap_python_up() */
#undef cap_python_up

static const cap_python_host_t *s_lent;
static char got[256];

bool cap_python_up(const cap_python_host_t *host)
{
    s_lent = host;
    return double_up(host);
}

static bool announced(void) { return strstr(lumilang_capabilities(), "\"python\"") != NULL; }

static void announced_once_it_is_up(void)
{
    expect("python is not announced before it is up", !announced());
    expect("it comes up", lumilang_python_up());
    expect("and is announced once it is", announced());
}

/* A script's key may be made from what it read, and the log leaves the panel. @req UI-57 */
static void a_scripts_key_is_named_in_no_log_line(void)
{
    static char logged[2048], long_value[1100];
    lumilang_report_t report;
    world();
    rig_load("{\"lumilang\":1,\"id\":\"k\",\"root\":{\"type\":\"label\",\"text\":\"x\"}}", "{}", &report);
    FILE *captured = tmpfile();
    int console = dup(2);
    fflush(stderr);
    dup2(fileno(captured), 2);
    s_lent->set("secret-and-longer-than-thirty-one-bytes", "1");
    memset(long_value, 'v', sizeof long_value - 1);
    long_value[0] = long_value[sizeof long_value - 2] = '"';
    s_lent->set("secret-with-a-long-value", long_value);
    char key[16];
    for (int written = 0; written <= 64; written++) {   /* past the 64 a script may add */
        snprintf(key, sizeof key, "secret-%d", written);
        s_lent->set(key, "1");
    }
    fflush(stderr);
    dup2(console, 2);
    close(console);
    rewind(captured);
    logged[fread(logged, 1, sizeof logged - 1, captured)] = '\0';
    fclose(captured);
    snprintf(got, sizeof got, "%.250s", logged);
    expect("a key too long, a value too long and a key too many are still said",
           strstr(logged, "bytes: not written") && strstr(logged, "value is not written") && strstr(logged, "keys at most"));
    expect("no line names the key", strstr(logged, "secret") == NULL);
}

/* Every key is read by one parse of LUMINODE_MAX_POOL bytes: the write that would pass it is refused, the others stay. @req UI-57 */
static void values_past_the_parsers_pool_blank_no_key(void)
{
    static char value[1025];
    lumilang_report_t report;
    world();
    rig_load("{\"lumilang\":1,\"id\":\"k\",\"root\":{\"type\":\"label\",\"id\":\"kept\",\"text\":\"{first}\"}}", "{}", &report);
    s_lent->set("first", "\"kept\"");
    int taken = 0;
    for (int written = 1; written < 64; written++) {
        char key[32];
        snprintf(key, sizeof key, "long-%02d", written);
        memset(value, 'v', sizeof value - 1);
        value[0] = value[sizeof value - 2] = '"';
        for (size_t at = 1; at < sizeof value - 8; at += 6) snprintf(value + at, 7, "%02d%04d", written, (int) at);   /* alike values share their bytes */
        for (size_t at = 1; at < sizeof value - 2; at++) if (!value[at]) value[at] = 'v';
        taken += s_lent->set(key, value);
    }
    s_lent->redraw();
    rig_run(rig_now() + 5);
    cap_python_value_t read = { 0 };
    bool held = s_lent->get("first", &read);
    bool short_taken = s_lent->set("first", "\"again\"");
    s_lent->redraw();
    rig_run(rig_now() + 5);
    snprintf(got, sizeof got, "%d of 63 taken, first read %d, then '%s'", taken, held, rig_text("kept"));
    expect("long values stop at the parser's pool and every key still reads", taken > 35 && taken < 63 && held);
    expect("a short value is still written", short_taken && !strcmp(rig_text("kept"), "again"));
}

/* A script reads back a string past the 23 bytes python_get lends, decoded, through get_text. @req PLG-173 */
static void a_long_string_reads_back_whole(void)
{
    static char written[1100], read[1100];
    lumilang_report_t report;
    world();
    rig_load("{\"lumilang\":1,\"id\":\"m\",\"root\":{\"type\":\"label\",\"text\":\"x\"}}", "{}", &report);
    snprintf(written, sizeof written, "\"%s\\\"q\\n%s\"", "a", "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb");
    s_lent->set("long", written);
    s_lent->set("number", "7");
    s_lent->redraw();
    size_t bound = s_lent->get_text("long", NULL, 0);
    size_t length = s_lent->get_text("long", read, sizeof read);
    expect("a long string's bound covers it", bound != (size_t) -1 && bound >= length);
    expect("it reads back decoded: a quote and a newline", length == strlen(read) && !strncmp(read, "a\"q\nbbb", 7) && length == 106);
    expect("a number and a missing key are no string", s_lent->get_text("number", NULL, 0) == (size_t) -1 && s_lent->get_text("none", read, sizeof read) == (size_t) -1);
    cap_python_value_t value;
    expect("a string past the inline text reads as unreadable there", s_lent->get("long", &value) && value.kind == CAP_PYTHON_UNREADABLE);
}

RUN_ALL(announced_once_it_is_up, a_scripts_key_is_named_in_no_log_line, a_long_string_reads_back_whole, values_past_the_parsers_pool_blank_no_key)
