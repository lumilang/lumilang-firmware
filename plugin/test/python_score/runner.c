/* The python capability as a chip's firmware runs it, for tools/python_score.py. @req PLG-172
 *   runner SCRIPT                          a probe: stdout is the script's; exit 0 only if it ran to its end
 *   runner SCRIPT VERBS FRAMES [KEY=LITERAL ...]
 *                                          an app: KEYs preset, started at 5000 ms, FRAMES of 33 ms, each of the
 *                                          comma-separated VERBS fired at frames 10 and 100; then its state and emits */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_python.h"
#include "python_fake_state.h"

#define VERB_LIST_BYTES 1024
#define FRAME_MS 33u   /* a 30 Hz screen: every() checked and on_frame() run once a frame */

static void fake_redraw(void) {}

static void print_emit(const char *verb, const double *value)
{
    if (value) printf("EMIT %s %.6g\n", verb, *value);
    else printf("EMIT %s\n", verb);
}

/* The fake state holds no booleans; a chip's renderer does. */
static bool get_with_truth(const char *key, cap_python_value_t *out)
{
    const char *literal = literal_of(key);
    if (strcmp(literal, "true") && strcmp(literal, "false")) return fake_get(key, out);
    memset(out, 0, sizeof *out);
    out->kind = CAP_PYTHON_TRUTH;
    out->truth = literal[0] == 't';
    return true;
}

static const cap_python_host_t HOST = { get_with_truth, fake_set, fake_redraw, print_emit, fake_now, fake_get_text };

static size_t read_script(const char *path, char *source)
{
    FILE *file = fopen(path, "rb");
    size_t length = file ? fread(source, 1, CAP_PYTHON_SOURCE_MAX, file) : 0;
    if (file) fclose(file);
    return length;
}

static void run_app(const char *verb_list, int frames)
{
    char verbs[VERB_LIST_BYTES];
    for (int frame = 0; frame < frames && cap_python_running(); frame++) {
        s_now += FRAME_MS;
        cap_python_tick(s_now);
        cap_python_frame(s_now);
        if (frame != 10 && frame != 100) continue;
        snprintf(verbs, sizeof verbs, "%s", verb_list);
        for (char *verb = strtok(verbs, ","); verb && cap_python_running(); verb = strtok(NULL, ",")) cap_python_verb(verb);
    }
}

int main(int count, char **arguments)
{
    static char source[CAP_PYTHON_SOURCE_MAX + 1];
    bool app = count >= 4;
    if (count != 2 && !app) return 2;
    size_t length = read_script(arguments[1], source);
    if (!length || !cap_python_up(&HOST)) return 2;
    for (int argument = 4; argument < count; argument++) {
        char *literal = strchr(arguments[argument], '=');
        if (!literal) return 2;
        *literal = 0;
        fake_set(arguments[argument], literal + 1);
    }
    s_now = 5000;
    bool started = cap_python_start(source, length);
    if (app) {
        printf("STARTED %d\n", started);
        if (started) run_app(arguments[2], atoi(arguments[3]));
        printf("RUNNING %d\n", cap_python_running());
        for (int slot = 0; slot < s_state_count; slot++) printf("STATE %s=%s\n", s_state[slot].key, s_state[slot].literal);
        printf("REPORT %s\n", cap_python_report());
    } else if (!started) {
        fflush(stdout);
        fprintf(stderr, "%s\n", cap_python_report());
    }
    fflush(stdout);
    return app || started ? 0 : 1;
}
