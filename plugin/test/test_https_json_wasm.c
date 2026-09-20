/* @req PLG-62
 * @req PLG-64
 *
 * https_json_wasm.h's four entries, held up against a fake `https`.
 *
 *     cc -Wall -Wextra -Werror -o test_https_json_wasm test_https_json_wasm.c \
 *        ../plugins/https-json/https_json.c \
 *        ../plugins/json-stream/json_stream.c \
 *        ../plugins/json-stream/third_party/jsonsl/jsonsl.c \
 *        ../caps/cap_wasm/cap_wasm_async.c \
 *        ../host/fakes/fake_cap_wasm.c ../host/fakes/fake_cap_https.c \
 *        ../host/fakes/fake_cap_tcp.c ../host/fakes/fake_reset.c \
 *        -I../plugins/https-json/include -I../plugins/json-stream/include \
 *        -I../plugins/json-stream/third_party/jsonsl \
 *        -I../caps/cap_https/include -I../caps/cap_wasm/include \
 *        -I../caps/cap_tcp/include -I../host/shim -I../host/fakes -lpthread
 *     ./test_https_json_wasm
 *
 * What this proves, and the one thing it cannot. The work function is called
 * directly rather than through cap_https_json_wasm_get(), the public entry
 * that suspends the module, for the reason test_cap_https_wasm.c's own header
 * gives: fake_cap_wasm.c's cap_wasm_suspend always answers false, modelling
 * no interpreter to unwind. The suspend/resume dance is generic machinery
 * already proven elsewhere; what is local to THIS bridge is the argument
 * split, the found-count, the select/value read-out, and that a reply far
 * larger than any buffer in the chain still yields its fields - which is the
 * whole reason this bridge exists rather than cap_https's.
 */
#include <stdio.h>
#include <string.h>

#include "fakes.h"
#include "https_json_wasm.h"

static int fails, checks;

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

/* The public entry's argument parsing, then its job, run synchronously. The
 * split is exactly where cap_wasm_suspend() would have been. */
static int32_t run_get(const char *args)
{
    const char *p = cap_https_json_wasm_field(args,
                                              cap_https_json_wasm_s_req.url,
                                              sizeof cap_https_json_wasm_s_req.url);
    size_t n = 0;
    while (*p && n < CAP_HTTPS_JSON_WASM_PATHS) {
        p = cap_https_json_wasm_field(p, cap_https_json_wasm_s_req.path[n],
                                      CAP_HTTPS_JSON_WASM_PATH_MAX);
        cap_https_json_wasm_s_req.pathv[n] = cap_https_json_wasm_s_req.path[n];
        n++;
    }
    cap_https_json_wasm_s_req.n = n;
    cap_https_json_wasm_s_sel = -1;
    memset(cap_https_json_wasm_s_out, 0, sizeof cap_https_json_wasm_s_out);
    cap_https_json_wasm_work(NULL, (void *) (uintptr_t) cap_https_json_wasm_s_gen);
    return cap_https_json_wasm_s_answer;
}

static const char *value_of(int idx)
{
    static char buf[HTTPS_JSON_VALUE_MAX];
    char sel[16];
    snprintf(sel, sizeof sel, "%d", idx);
    if (cap_https_json_wasm_select(sel) < 0) {
        return NULL;
    }
    cap_https_json_wasm_value(buf, sizeof buf);
    return buf;
}

/* A device-info reply the size a real Samsung set actually sends. 1276 bytes
 * is the measurement in PLG-19/#459 that made cap_https refuse one whole and
 * put "no TVs found" on the panel; this pads past it deliberately, because a
 * bridge that only ever saw short replies would prove nothing about the gap
 * it was built to close. */
static void reply_like_a_real_tv(void)
{
    static char body[2048];
    int w = snprintf(body, sizeof body,
                     "{\"device\":{\"modelName\":\"UE55RU7099\","
                     "\"name\":\"[TV] Living room\","
                     "\"wifiMac\":\"a4:30:7a:11:22:33\","
                     "\"PowerState\":\"on\",\"filler\":\"");
    while (w < 1500) {
        body[w++] = 'x';
    }
    snprintf(body + w, sizeof body - (size_t) w, "\"}}");
    fake_https_reply("api/v2", body);
}

int main(void)
{
    /* The call this bridge exists for: four paths out of a reply no fixed
     * buffer in cap_https's own bridge could have held. */
    fake_reset_all();
    reply_like_a_real_tv();
    int32_t found = run_get("http://10.0.2.2:8001/api/v2/"
                            "|/device/modelName|/device/name"
                            "|/device/wifiMac|/device/PowerState");
    ok(found == 4, "all four device-info paths resolve out of a 1500+ byte "
                   "reply - the case cap_https refuses whole");
    const char *v = value_of(2);
    ok(v && !strcmp(v, "a4:30:7a:11:22:33"),
       "the wifiMac reads back through select+value, which is the field "
       "Wake-on-LAN has no other producer for");
    v = value_of(3);
    ok(v && !strcmp(v, "on"), "and PowerState, which is the \"is it on\" test");

    /* A path the document does not carry is not a fetch failure, and select
     * says so distinctly from a bad index - both answer -1 because a caller
     * does the same thing about either. */
    fake_reset_all();
    fake_https_reply("api/v2", "{\"device\":{\"modelName\":\"X\"}}");
    found = run_get("http://tv/api/v2/|/device/modelName|/device/wifiMac");
    ok(found == 1, "a path the document lacks lowers the count and does not "
                   "fail the fetch");
    ok(value_of(0) && !strcmp(value_of(0), "X"), "the one that matched reads");
    ok(cap_https_json_wasm_select("1") == -1, "the one that did not selects -1");
    ok(cap_https_json_wasm_select("9") == -1, "and so does an index nobody asked for");
    {
        char buf[8] = "dirty";
        ok(cap_https_json_wasm_value(buf, sizeof buf) == 0 && !buf[0],
           "with no selection, value() is empty rather than stale");
    }

    /* A transport failure comes back strictly negative, so it can never be
     * read as a count - ESP_FAIL is -1 and would survive a naive negation. */
    fake_reset_all();
    fake_https_fail_why("api/v2", ESP_FAIL, "the TV is not answering");
    found = run_get("http://tv/api/v2/|/device/modelName");
    ok(found < 0, "a refused fetch is negative, never a count");
    {
        char why[64];
        cap_https_json_wasm_why(why, sizeof why);
        ok(strstr(why, "not answering") != NULL,
           "and why() carries the transport's own sentence, not a guess");
    }

    /* No paths at all is refused here rather than by starting a job that
     * https_json_get() would only answer ESP_ERR_INVALID_ARG to. */
    ok(cap_https_json_wasm_get("http://tv/api/v2/")
       == -(int32_t) ESP_ERR_INVALID_ARG,
       "a call naming no path is refused without reaching the network");

    printf("https_json_wasm: %d check(s), %d failure(s)\n", checks, fails);
    return fails ? 1 : 0;
}
