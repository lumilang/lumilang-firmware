/* libFuzzer: the input is a document's script, compiled and run by the python capability, then its handlers.
 * What it writes and emits must read as JSON in the screen's own parser. Built by fuzz_python.py.
 * @req PLG-102 @req SEC-2 */
#include "../caps/cap_python/cap_python.c"   /* for s_run: each input gets a boot's one stopped check anew */

#include "luminode.h"

static uint32_t s_now;

/* A key's first letter picks what it holds, so a script reaches every kind of value. */
static bool fuzz_get(const char *key, cap_python_value_t *out)
{
    memset(out, 0, sizeof *out);
    switch (key[0]) {
    case 'x': return false;
    case 't': out->kind = CAP_PYTHON_TRUTH; out->truth = key[1] != '\0'; break;
    case 's': out->kind = CAP_PYTHON_TEXT; snprintf(out->text, sizeof out->text, "%s", key); break;
    case 'u': out->kind = CAP_PYTHON_UNREADABLE; break;
    case 'h': out->kind = CAP_PYTHON_NUMBER; out->number = 1e300; break;
    case 'q': out->kind = CAP_PYTHON_NUMBER; out->number = 0.0 / 0.0; break;
    default:  out->kind = CAP_PYTHON_NUMBER; out->number = (double) strlen(key) - 3.5; break;
    }
    return true;
}

static void parses_or_dies(const char *format, const char *first, const char *second)
{
    char text[160];
    int length = snprintf(text, sizeof text, format, first, second);
    luminode_doc_t *tree = luminode_parse(text, (size_t) length, NULL);
    if (!tree) {
        fprintf(stderr, "ERROR: the screen cannot read what the script handed it: %s\n", text);
        abort();
    }
    luminode_free(tree);
}

static bool fuzz_set(const char *key, const char *literal)
{
    parses_or_dies("{\"%s\":%s}", key, literal);
    return true;
}

static void fuzz_redraw(void) {}

static void fuzz_emit(const char *verb, const double *value)
{
    (void) value;
    parses_or_dies("{\"verb\":\"%s\"%s}", verb, "");
}

static uint32_t fuzz_now(void) { return s_now; }

static const cap_python_host_t FUZZ_HOST = { fuzz_get, fuzz_set, fuzz_redraw, fuzz_emit, fuzz_now, NULL };

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)   // namecheck: ok libFuzzer's name
{
    static bool up;
    if (!up) up = cap_python_up(&FUZZ_HOST);
    s_run.stopped = false;
    s_now = 1000;
    if (!cap_python_start((const char *) data, size)) return 0;
    static const char *const VERBS[] = { "a", "tap", "go" };
    for (size_t verb = 0; verb < sizeof VERBS / sizeof VERBS[0]; verb++) cap_python_verb(VERBS[verb]);
    for (int frame = 0; frame < 4 && cap_python_running(); frame++) {
        s_now += 100;
        cap_python_tick(s_now);
        cap_python_frame(s_now);   /* on_frame() too @req PLG-182 */
    }
    cap_python_stop();
    return 0;
}
