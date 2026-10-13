/* @req PLG-102
 *
 * The `python` capability, real interpreter and all, against a fake renderer's state: set and get,
 * every(), on(verb), emit, a budget overrun and the bounds that refuse. Built and run by
 * test_cap_python.py.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_python.h"

static int failures, checks;
static void check(int condition, const char *what)
{
    checks++;
    if (!condition) {
        failures++;
        printf("  FAIL  %s\n", what);
    }
}

/* ------------------------------------------------------------ the fake renderer -- */

#define STATE_KEYS 32
static struct { char key[CAP_PYTHON_KEY_BYTES], literal[CAP_PYTHON_LITERAL_BYTES]; } s_state[STATE_KEYS];
static int s_state_count, s_redraws, s_emit_count;
static char s_last_emit[64];
static uint32_t s_now;

static int state_find(const char *key)
{
    for (int slot = 0; slot < s_state_count; slot++)
        if (!strcmp(s_state[slot].key, key)) return slot;
    return -1;
}

static bool fake_get(const char *key, cap_python_value_t *out)
{
    int slot = state_find(key);
    if (slot < 0) return false;
    const char *literal = s_state[slot].literal;
    size_t length = strlen(literal);
    memset(out, 0, sizeof *out);
    out->kind = literal[0] == '"' ? CAP_PYTHON_TEXT : CAP_PYTHON_NUMBER;   /* the fake holds no booleans */
    if (out->kind == CAP_PYTHON_TEXT) memcpy(out->text, literal + 1, length - 2);
    else out->number = atof(literal);
    return true;
}

static bool fake_set(const char *key, const char *literal)
{
    int slot = state_find(key);
    if (slot < 0) {
        if (s_state_count == STATE_KEYS) return false;
        slot = s_state_count++;
    }
    snprintf(s_state[slot].key, sizeof s_state[slot].key, "%s", key);
    snprintf(s_state[slot].literal, sizeof s_state[slot].literal, "%s", literal);
    return true;
}

static void fake_redraw(void) { s_redraws++; }

static void fake_emit(const char *verb, const double *value)
{
    s_emit_count++;
    if (value) snprintf(s_last_emit, sizeof s_last_emit, "%s=%g", verb, *value);
    else snprintf(s_last_emit, sizeof s_last_emit, "%s", verb);
}

static uint32_t fake_now(void) { return s_now; }

static const cap_python_host_t HOST = { fake_get, fake_set, fake_redraw, fake_emit, fake_now };

static const char *literal_of(const char *key)
{
    int slot = state_find(key);
    return slot < 0 ? "" : s_state[slot].literal;
}

static bool start(const char *source) { return cap_python_start(source, strlen(source)); }

/* ------------------------------------------------------------------- the cases -- */

static void test_set_and_get(void)
{
    fake_set("server", "41");
    check(start("lumilang.set(a=1, word='hi', flag=True)\n"
                "lumilang.set('dotted.key', lumilang.get('server') + 1)\n"
                "lumilang.set(b=lumilang.get('a') + 1.5)\n"), "a script that sets and gets runs");
    check(!strcmp(literal_of("a"), "1"), "set(a=1) wrote 1");
    check(!strcmp(literal_of("word"), "\"hi\""), "a string is written as JSON text");
    check(!strcmp(literal_of("flag"), "true"), "a boolean is written as JSON text");
    check(!strcmp(literal_of("dotted.key"), "42"), "get() reads the renderer's state");
    check(!strcmp(literal_of("b"), "2.5"), "get() reads a key this handler set before the renderer has it");
    check(s_redraws == 1, "one redraw after a handler's sets");
}

static void test_every(void)
{
    s_now = 1000;
    check(start("n = 0\n"
                "def tick():\n"
                "    global n\n"
                "    n += 1\n"
                "    lumilang.set(ticks=n)\n"
                "lumilang.every(100, tick)\n"), "a script with every() starts");
    check(cap_python_tick(1050), "a timer not yet due keeps the script ticking");
    check(state_find("ticks") < 0, "every(100) has not run at 50 ms");
    cap_python_tick(1100);
    check(!strcmp(literal_of("ticks"), "1"), "every(100) ran at 100 ms");
    cap_python_tick(1200);
    check(!strcmp(literal_of("ticks"), "2"), "and again at 200 ms");
    check(start("lumilang.every(5, lambda: lumilang.set(fast=1))\n"), "every() under the frame floor starts");
    check(strstr(cap_python_report(), "floored to 33 ms") != NULL, "every(5) is floored to the frame, and said");
}

static void test_on_verb(void)
{
    s_emit_count = 0;
    check(start("import math\n"
                "def flap():\n"
                "    lumilang.set(vy=-62, angle=round(math.sin(0) * 10))\n"
                "    lumilang.emit('flapped', 3)\n"
                "lumilang.on('flap', flap)\n"), "a script with on() starts");
    check(cap_python_verb("flap"), "on('flap') ran");
    check(!strcmp(literal_of("vy"), "-62"), "the handler's set landed");
    check(!strcmp(s_last_emit, "flapped=3"), "the handler's emit went upstream with its value");
    check(!cap_python_verb("other"), "a verb nobody registered runs nothing");
}

static void test_budget(void)
{
    check(start("def spin():\n"
                "    while True:\n"
                "        try:\n"
                "            pass\n"
                "        except BaseException:\n"
                "            pass\n"
                "lumilang.on('spin', spin)\n"
                "lumilang.on('ok', lambda: lumilang.set(alive=1))\n"), "a script with a runaway handler starts");
    check(!cap_python_verb("spin"), "the runaway handler is stopped");
    check(strstr(cap_python_report(), "past its 20 ms budget") != NULL, "the overrun is reported with its bound");
    check(!cap_python_running(), "the script is stopped after an overrun");
    check(!cap_python_verb("ok"), "a stopped script runs no handler");
    check(!start("while True:\n    pass\n"), "a runaway top level is refused");
    check(strstr(cap_python_report(), "200 ms") != NULL, "the top level's budget is named");
}

static void test_refusals(void)
{
    size_t length = CAP_PYTHON_SOURCE_MAX + 1;
    char *big = malloc(length + 1);
    memset(big, '#', length);
    big[length] = '\0';
    check(!cap_python_start(big, length), "a script over the bound is refused");
    check(strstr(cap_python_report(), "16384 is the bound") != NULL, "the oversized script is reported with its bound");
    big[0] = '\n';
    check(cap_python_start(big, CAP_PYTHON_SOURCE_MAX), "a script at the bound runs");
    free(big);
    check(!start("import os\n"), "os is not importable");
    check(strstr(cap_python_report(), "ImportError") != NULL, "the refused import is reported");
    check(!start("open('x')\n"), "there is no open()");
    check(!start("def broken(:\n"), "a syntax error is refused");
    check(strstr(cap_python_report(), "does not compile") != NULL, "the syntax error is reported");
    check(!start("lumilang.set(s='a long string past the literal bound')\n"), "an oversized value is refused");
    check(strstr(cap_python_report(), "at most 21 bytes") != NULL, "the value bound is named");
    check(!start("lumilang.set(s='a\\nb')\n"), "a string with a control character is refused");
    check(!start("lumilang.emit('v', float('nan'))\n"), "a non-finite emit is refused");
    check(strstr(cap_python_report(), "finite number") != NULL, "the non-finite emit is named");
    check(!start("x = [0] * 100000\n"), "a list past the heap is refused");
    check(strstr(cap_python_report(), "MemoryError") != NULL, "the heap bound is reported");
    check(!start("def f():\n    f()\nf()\n"), "unbounded recursion is refused");
    check(strstr(cap_python_report(), "recursion") != NULL, "the stack bound is reported");
}

static void test_replace(void)
{
    check(start("lumilang.on('a', lambda: lumilang.set(first=1))\n"), "a first script starts");
    check(start("lumilang.set(second=1)\n"), "a second replaces it");
    check(!cap_python_verb("a"), "the first script's handlers are gone");
    cap_python_stop();
    check(!cap_python_running(), "stop stops");
}

/* A whole script from a file (flappy.py's), played for `frames` frames with a tap at frame 50: it never stops. */
static void test_play(const char *path, int frames)
{
    FILE *file = fopen(path, "rb");
    static char source[CAP_PYTHON_SOURCE_MAX + 1];
    size_t length = file ? fread(source, 1, CAP_PYTHON_SOURCE_MAX, file) : 0;
    if (file) fclose(file);
    s_now = 5000;
    check(cap_python_start(source, length), "the played script starts");
    char first[CAP_PYTHON_LITERAL_BYTES];
    snprintf(first, sizeof first, "%s", literal_of("by"));
    int moved = 0;
    for (int frame = 0; frame < frames && cap_python_running(); frame++) {
        s_now += CAP_PYTHON_FRAME_MS;
        cap_python_tick(s_now);
        if (frame == 50) cap_python_verb("flap");
        moved += strcmp(first, literal_of("by")) != 0;
    }
    check(cap_python_running(), "the played script is still running");
    check(moved > 0, "the played script moved `by`");
    cap_python_stop();
    printf("  played %d frames: %s\n", frames, cap_python_report());
}

int main(int count, char **arguments)
{
    if (count == 2) {
        check(cap_python_up(&HOST), "up");
        test_play(arguments[1], 600);
        printf("test_cap_python %s: %d checks, %d failed\n", arguments[1], checks, failures);
        return failures != 0;
    }
    check(!cap_python_ready(), "not ready before up");
    check(cap_python_up(&HOST), "up");
    test_set_and_get();
    test_every();
    test_on_verb();
    test_budget();
    test_refusals();
    test_replace();
    printf("test_cap_python: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
