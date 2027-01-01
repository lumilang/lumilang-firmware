/* @req PLG-102 @req PLG-136 @req PLG-139 @req PLG-182
 *
 * The `python` capability, real interpreter and all, against a fake renderer's state: set and get,
 * every() and its due time, on_frame(), on(verb), emit, a budget overrun, the nesting bound, text the screen could not read and the bounds
 * that refuse, and sequence repetition with its size check (PLG-139); then a failed MicroPython check, one per process
 * (`--fault <case>`), since the second in a boot aborts. Built and run by test_cap_python.py.
 */
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "cap_python.h"
#include "py/gc.h"
#include "py/runtime.h"
#include "py/scope.h"
#include "python_vm.h"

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

#include "python_fake_state.h"

static int s_redraws, s_emit_count;
static char s_last_emit[64];

static void fake_redraw(void) { s_redraws++; }

static void fake_emit(const char *verb, const double *value)
{
    s_emit_count++;
    if (value) snprintf(s_last_emit, sizeof s_last_emit, "%s=%g", verb, *value);
    else snprintf(s_last_emit, sizeof s_last_emit, "%s", verb);
}

/* The value of `never` is a call into C that does not come back: the --stall cases. */
static bool get_or_stay(const char *key, cap_python_value_t *out)
{
    static volatile bool s_done;
    while (!strcmp(key, "never") && !s_done) {}
    return fake_get(key, out);
}

static const cap_python_host_t HOST = { get_or_stay, fake_set, fake_redraw, fake_emit, fake_now, fake_get_text };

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
    check(start("lumilang.set(listed='emit' in dir(lumilang))\n") && !strcmp(literal_of("listed"), "true"),
          "dir() lists the lumilang module");
}

/* lumilang.set's numbers as LumiLang compares local ones: a whole number whole, a float at "%.6g". @req PLG-120 */
static void test_set_numbers(void)
{
    static const struct { const char *key, *literal; } NUMBERS[] = {
        { "whole", "7" }, { "negative", "-3" }, { "edge", "1073741823" }, { "half", "2.5" }, { "third", "0.333333" },
        { "round", "3" }, { "tiny", "1e-07" }, { "huge", "1.5e+12" }, { "tenth", "-0.1" }, { "million", "1e+06" },
        { "near", "123457" },
    };
    check(start("lumilang.set(whole=7, negative=-3, edge=1073741823, half=2.5, third=1 / 3, round=3.0, tiny=1e-7,\n"
                "          huge=1.5e12, tenth=-0.1, million=1e6, near=123456.7)\n"), "a script that sets numbers runs");
    for (size_t number = 0; number < sizeof NUMBERS / sizeof NUMBERS[0]; number++) {
        char what[96];
        snprintf(what, sizeof what, "set(%s) wrote %s, not %s", NUMBERS[number].key, NUMBERS[number].literal, literal_of(NUMBERS[number].key));
        check(!strcmp(literal_of(NUMBERS[number].key), NUMBERS[number].literal), what);
    }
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
    check(start("lumilang.every(5, lambda: lumilang.set(fast=1))\n"), "every() under its shortest period starts");
    check(strstr(cap_python_report(), "raised to 33 ms") != NULL, "every(5) is raised to 33 ms, and said");
}

/* The renderer sleeps until the earliest every() is due, one registered later included. @req PLG-182 */
static void test_due(void)
{
    uint32_t wait = 0;
    bool frame = true;
    s_now = 1000;
    check(start("lumilang.on('soon', lambda: lumilang.every(40, lambda: lumilang.set(soon=1)))\n") &&
          !cap_python_due(s_now, &wait, &frame) && !frame, "a script with no every() wants no wake");
    check(start("def soon():\n"
                "    lumilang.every(40, lambda: lumilang.set(soon=lumilang.uptime()))\n"
                "lumilang.every(1000, lambda: lumilang.set(slow=lumilang.uptime()))\n"
                "lumilang.on('soon', soon)\n"), "a script with every(1000) starts");
    check(cap_python_due(1250, &wait, &frame) && wait == 750 && !frame, "every(1000) is due in 750 ms at 250 ms");
    s_now = 1300;
    check(cap_python_verb("soon") && cap_python_due(1300, &wait, &frame) && wait == 40, "an every(40) registered later is due first");
    cap_python_tick(s_now = 1340);
    check(!strcmp(literal_of("soon"), "1340") && state_find("slow") < 0, "it ran at its due time, the longer one not yet");
    check(cap_python_due(1340, &wait, &frame) && wait == 40, "and is due again a period on");
    check(cap_python_due(2100, &wait, &frame) && wait == 0, "a due time passed waits 0 ms");
    cap_python_stop();
    check(!cap_python_due(2100, &wait, &frame), "a stopped script wants no wake");
}

/* on_frame(): run once a frame, told the ms since the frame before. @req PLG-182 */
static void test_on_frame(void)
{
    uint32_t wait = 0;
    bool frame = false;
    s_now = 1000;
    check(!cap_python_frame(1000), "no script runs no frame handler");
    check(start("lumilang.set(frames=0)\n") && !cap_python_frame(1000), "a script with no on_frame() runs nothing on a frame");
    check(start("frames = 0\n"
                "def step(ms):\n"
                "    global frames\n"
                "    frames += 1\n"
                "    lumilang.set(frames=frames, since=ms)\n"
                "lumilang.on_frame(step)\n"
                "lumilang.on('off', lambda: lumilang.on_frame(None))\n"), "a script with on_frame() starts");
    check(!cap_python_due(1000, &wait, &frame) && frame, "a new frame handler asks for a frame, with no timer");
    check(cap_python_frame(1016) && !strcmp(literal_of("frames"), "1") && !strcmp(literal_of("since"), "0"),
          "the first frame runs it told 0 ms");
    check(!cap_python_due(1016, &wait, &frame) && !frame, "once run it asks for no frame itself");
    check(cap_python_frame(1049) && !strcmp(literal_of("since"), "33"), "the next frame tells it the 33 ms between them");
    check(cap_python_frame(1149) && !strcmp(literal_of("frames"), "3") && !strcmp(literal_of("since"), "100"),
          "a slower frame tells it so");
    check(cap_python_verb("off") && !cap_python_frame(1200) && !strcmp(literal_of("frames"), "3"), "on_frame(None) removes it");
    check(start("lumilang.on_frame(5)\n") == false && strstr(cap_python_report(), "callable or None") != NULL,
          "a handler that is not callable is refused, and said");
    check(start("lumilang.on_frame(lambda: lumilang.set(none=1))\n") && cap_python_frame(1300) && !cap_python_running(),
          "a handler that takes no argument raises, and the script stops");
}

static void test_on_verb(void)
{
    s_emit_count = 0;
    check(start("import math\n"
                "def jump():\n"
                "    lumilang.set(vy=-62, angle=round(math.sin(0) * 10))\n"
                "    lumilang.emit('jumped', 3)\n"
                "lumilang.on('jump', jump)\n"), "a script with on() starts");
    check(cap_python_verb("jump"), "on('jump') ran");
    check(!strcmp(literal_of("vy"), "-62"), "the handler's set landed");
    check(!strcmp(s_last_emit, "jumped=3"), "the handler's emit went upstream with its value");
    check(!cap_python_verb("other"), "a verb nobody registered runs nothing");
}

/* @req UI-57 */
static void test_no_memory(void)
{
    check(start("def probe():\n"
                "    try:\n"
                "        lumilang.set(probe=1)\n"
                "    except MemoryError as error:\n"
                "        lumilang.set(caught=1 if 'unheld' in str(error) else 2)\n"
                "lumilang.set(unheld=1)\n"
                "lumilang.on('probe', probe)\n"), "a script whose write the renderer cannot hold starts");
    check(cap_python_verb("probe") && !strcmp(literal_of("caught"), "1"), "its next set raises MemoryError naming the key");
    check(cap_python_verb("probe") && !strcmp(literal_of("probe"), "1"), "and the one after it is written");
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

/* The budget holds inside one built-in call too, and what a script compares and hashes stays as it was. @req PLG-197 */
static void test_built_in_calls(void)
{
    check(!start("max(range(10**9))\n") && strstr(cap_python_report(), "200 ms budget"), "a long call at the top level is stopped");
    check(start("lumilang.on('long', lambda: max(range(10**9)))\n") && !cap_python_verb("long") &&
              strstr(cap_python_report(), "20 ms budget"), "and one in a handler");
    check(start("a = [1, [2, (3, 'x')], {'k': [4]}]\n"
                "b = [1, [2, (3, 'x')], {'k': [4]}]\n"
                "lumilang.set(same=a == b, less=[1, 2] < [1, 3], held={(1, (2, 3)): 5}[(1, (2, 3))], most=max(range(3000)))\n"),
          "a script compares and hashes nested values");
    check(!strcmp(literal_of("same"), "true") && !strcmp(literal_of("less"), "true") && !strcmp(literal_of("held"), "5") &&
              !strcmp(literal_of("most"), "2999"), "with the results Python gives");
    check(start("n = [0]\ndef tap():\n    n[0] += 1\n    lumilang.set(n=n[0])\nlumilang.on('tap', tap)\n"), "a script waits for taps");
    usleep(250000);   /* longer than either budget: the time between two calls is nobody's */
    for (int tap = 0; tap < 200 && cap_python_running(); tap++) cap_python_verb("tap");
    check(cap_python_running() && !strcmp(literal_of("n"), "200"), "and hears 200 of them, however long it waited");
}

static bool refused_with(const char *source, const char *message)
{
    return !start(source) && strstr(cap_python_report(), message) != NULL;
}

/* @req PLG-119 */
static void test_json(void)
{
    check(start("import json\nlumilang.set(n=json.loads(' 12 '), s=json.loads('\"a\"'), z=json.loads('-1073741823'))\n")
          && !strcmp(literal_of("n"), "12") && !strcmp(literal_of("s"), "\"a\"") && !strcmp(literal_of("z"), "-1073741823"),
          "a bare scalar is a document; a 31-bit int stays an int");
    check(start("import json\nback = lambda text: json.loads(json.dumps(json.loads(text))) == json.loads(text)\n"
                "lumilang.set(ok=back('[' * 16 + ']' * 16) and back('{\"a\":' * 16 + '1' + '}' * 16))\n")
          && !strcmp(literal_of("ok"), "true"), "16 arrays or objects deep read and write back");
    check(refused_with("import json\njson.loads('[' * 17 + ']' * 17)\n", "json: nested deeper than 16")
          && refused_with("import json\njson.loads('{\"a\":' * 17 + '1' + '}' * 17)\n", "json: nested deeper than 16"),
          "17 deep is refused reading");
    check(refused_with("import json\nv = []\nfor _ in range(16):\n    v = [v]\njson.dumps(v)\n", "json: nested deeper than 16"),
          "17 deep is refused writing");
    check(refused_with("import json\njson.loads('[1], [2]')\n", "json: breaks at byte 5"), "a second root names its offset");
    check(refused_with("import json\njson.loads('[1]]')\n", "json: breaks at byte 3"), "a close past the root names its offset");
    check(refused_with("import json\njson.loads('')\n", "json: breaks at byte 0"), "empty text is refused");
    check(refused_with("import json\njson.loads('{\"a\":1')\n", "json: breaks at byte 6"), "a cut document names its end");
    check(start("import json\nrefused = 0\n"
                "for text in ('tru', 'nul', 'fals', 'truex', 'nulls', 'falsey', 'True', '[tru]'):\n"
                "    try:\n        json.loads(text)\n    except ValueError:\n        refused += 1\n"
                "lumilang.set(refused=refused)\n") && !strcmp(literal_of("refused"), "8"),
          "json_stream refuses a near-literal, so the scalar reader may tell true, false and null by their first byte");
    check(start("import json\nquote, backslash = chr(34), chr(92)\n"
                "text = 'a' + chr(10) + 'b' + chr(1) + chr(9) + chr(13) + quote + backslash\n"
                "escaped = quote + 'a' + backslash + 'nb' + backslash + 'u0001' + backslash + 't' + backslash + 'r'\n"
                "escaped += backslash + quote + backslash + backslash + quote\n"
                "floats = all(json.dumps(number) == repr(number) for number in (2.5, 3.0, 1 / 3, 1e-07, 1.5e12, -0.1))\n"
                "shapes = json.dumps([{}, [], (), {'a': (True, False, None)}]) == '[{}, [], [], {\"a\": [true, false, null]}]'\n"
                "cases = json.dumps(['\xc3\xa9', '\xe2\x86\x91', '\xf0\x9f\x98\x80', 'a\\b\\f']) == '[\"\\\\u00e9\", \"\\\\u2191\", \"\\\\ud83d\\\\ude00\", \"a\\\\b\\\\f\"]'\n"
                "lumilang.set(floats=floats, shapes=shapes, cases=cases, escaped=json.dumps(text) == escaped)\n")
          && !strcmp(literal_of("floats"), "true") && !strcmp(literal_of("shapes"), "true") && !strcmp(literal_of("cases"), "true") && !strcmp(literal_of("escaped"), "true"),
          "json.dumps writes a float as repr does, empty and nested containers, JSON's short escapes and non-ASCII as \\u escapes");
}

/* A flat list as a value. @req PLG-173 */
static void test_lists(void)
{
    check(start("lumilang.set(rows=['a\"b', 1, 2.5, True], pair=(1, 2), none=[])\n") && !strcmp(literal_of("rows"), "[\"a\\\"b\",1,2.5,true]")
          && !strcmp(literal_of("pair"), "[1,2]") && !strcmp(literal_of("none"), "[]"), "a flat list or tuple is set as a JSON array");   /* @req PLG-173 */
    check(start("lumilang.set(rows=['x' * 1020])\n") && !start("lumilang.set(rows=['x' * 1021])\n")
          && strstr(cap_python_report(), "at most 1024 bytes as JSON text") != NULL, "a list has the bound of any value");
    check(refused_with("lumilang.set(rows=[[1]])\n", "flat list") && refused_with("lumilang.set(rows=[{'a': 1}])\n", "flat list")
          && refused_with("lumilang.set(rows=[None])\n", "flat list") && refused_with("lumilang.set(rows={'a': 1})\n", "flat list"), "a list in a list, a dict and None are refused");
    check(refused_with("lumilang.set(rows=['ok', 'a\\0b'])\n", "no NUL") && refused_with("lumilang.set(rows=[float('nan')])\n", "finite"),
          "a list's texts and numbers are held to what a single value is");
    check(refused_with("lumilang.set(rows=[7])\nlumilang.get('rows')\n", "not a number, a boolean or a string"), "a list just set is not read back as a number");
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
    check(start("import json\nlumilang.set(n=json.loads('[7]')[0])\n"), "json is importable in a document's script (PLG-119)");
    check(!start("import os\n"), "os is not importable");
    check(strstr(cap_python_report(), "ImportError") != NULL, "the refused import is reported");
    check(!start("import struct\n") && cap_python_over() && !strcmp(cap_python_over(), "ImportError: no module named 'struct'"),
          "an app that imports a module this panel has not is told its name on the screen");   /* @req PLG-190 */
    check(!start("open('x')\n"), "there is no open()");
    check(refused_with("z = 1j\n", "complex values not supported"), "a complex literal does not compile");
    check(refused_with("complex(1, 2)\n", "NameError"), "there is no complex()");
    check(refused_with("eval('1')\n", "NameError") && refused_with("exec('x = 1')\n", "NameError"),
          "there is no eval() or exec()");
    check(refused_with("list.append(1, 2)\n", "TypeError"), "a builtin method given another type's self raises, it does not stop on an assert");   /* @req PLG-171 */
    check(!start("def broken(:\n"), "a syntax error is refused");
    check(strstr(cap_python_report(), "does not compile") != NULL, "the syntax error is reported");
    check(!start("lumilang.set(s='x' * 1023)\n"), "a value whose JSON text passes 1024 bytes is refused");
    check(strstr(cap_python_report(), "at most 1024 bytes as JSON text") != NULL, "the value bound is named");
    check(start("lumilang.set(s='x' * 1022)\nlumilang.set(n=len(lumilang.get('s')))\n") && !strcmp(literal_of("n"), "1022"),
          "a value whose JSON text is 1024 bytes is set and read whole");   /* @req PLG-173 */
    check(start("t = 'a\\nb\"c\\\\' + chr(1) + 'x' * 30\nlumilang.set(s=t)\nlumilang.set(same=lumilang.get('s') == t)\n") && !strcmp(literal_of("same"), "true"),
          "a long text with a quote, a backslash and a control character reads back as set");   /* @req PLG-173 */
    check(start("for slot in range(64):\n    lumilang.set('k' + str(slot), slot)\n") && !strcmp(literal_of("k63"), "63"), "64 keys are set in one run");
    check(!start("for slot in range(65):\n    lumilang.set('k' + str(slot), slot)\n") && strstr(cap_python_report(), "64 distinct keys") != NULL,
          "the 65th key is refused, naming the bound");
    check(start("for slot in range(64):\n    lumilang.on('v' + str(slot), print)\n"), "64 verbs register");
    check(!start("for slot in range(65):\n    lumilang.on('v' + str(slot), print)\n") && strstr(cap_python_report(), "64 verbs is the bound") != NULL,
          "the 65th verb is refused, naming the bound");
    check(start("lumilang.set(s='a\\nb\"c' + chr(1))\n") && !strcmp(literal_of("s"), "\"a\\nb\\\"c\\u0001\""),
          "a control character and a quote are escaped as json.dumps escapes them, not refused");   /* @req PLG-120 */
    check(!start("lumilang.emit('v', float('nan'))\n"), "a non-finite emit is refused");
    check(strstr(cap_python_report(), "finite number") != NULL, "the non-finite emit is named");
    check(!start("x = [0] * 100000\n"), "a list past the heap is refused");
    check(strstr(cap_python_report(), "MemoryError") != NULL, "the heap bound is reported");
    check(!start("def f():\n    f()\nf()\n"), "unbounded recursion is refused");
    check(strstr(cap_python_report(), "recursion") != NULL, "the stack bound is reported");
}

/* `head`, `open` `times` over, `middle`, `close` `times` over; each `open` and `close` is one level of nesting. */
static const char *nested(const char *head, const char *open, const char *middle, const char *close, int times)
{
    static char source[CAP_PYTHON_SOURCE_MAX + 1];
    size_t used = (size_t) snprintf(source, sizeof source, "%s", head);
    for (int level = 0; level < times; level++) used += (size_t) snprintf(source + used, sizeof source - used, "%s", open);
    used += (size_t) snprintf(source + used, sizeof source - used, "%s", middle);
    for (int level = 0; level < times; level++) used += (size_t) snprintf(source + used, sizeof source - used, "%s", close);
    return source;
}

/* `times` blocks one inside another, each indented one space further. */
static const char *nested_blocks(int times)
{
    static char source[CAP_PYTHON_SOURCE_MAX + 1];
    size_t used = 0;
    for (int level = 0; level < times; level++)
        used += (size_t) snprintf(source + used, sizeof source - used, "%*sif 1:\n", level, "");
    snprintf(source + used, sizeof source - used, "%*spass\n", times, "");
    return source;
}

static void check_refused(const char *source, const char *what)
{
    bool refused = !start(source) && !cap_python_running() && strstr(cap_python_report(), "nests more than 48 levels deep");
    check(refused, what);
    if (!refused) printf("        report: %s\n", cap_python_report());
}

/* The compiler has no stack check of its own: what nests past the bound never reaches it. The counts stay low enough
 * for a 64-bit host's parse to fit the heap. */
static void test_nesting(void)
{
    check_refused(nested("x = ", "[", "", "]", 80), "80 nested brackets are refused");
    check(strstr(cap_python_report(), "does not compile") && strstr(cap_python_report(), "line 1 "), "and the line is named");
    check_refused(nested("x = ", "(1,", "1", ")", 80), "nested tuples are refused");
    check_refused(nested("x = ", "{1:", "1", "}", 80), "nested dicts are refused");
    check_refused(nested("x = ", "len(", "1", ")", 80), "nested calls are refused");
    check_refused(nested("a = [0]\nx = ", "a[", "0", "]", 80), "nested subscripts are refused");
    check_refused(nested("x = ", "-", "1", "", 80), "a unary chain is refused");
    check_refused(nested("x = ", "not ", "1", "", 80), "a not chain is refused");
    check_refused(nested("x = ", "1**", "1", "", 80), "a power chain is refused");
    check_refused(nested("x = ", "1 if 1 else ", "1", "", 80), "a conditional chain is refused");
    check_refused(nested("x = ", "lambda: ", "1", "", 80), "a lambda chain is refused");
    check_refused(nested("x = [a", " for a in []", "]", "", 80), "a comprehension's clauses are refused");
    check_refused(nested("def f(a):\n with a", ", a", ":\n  pass\n", "", 80), "the items of one with are refused");
    check_refused(nested_blocks(60), "nested blocks are refused");

    check(start(nested("x = ", "[", "", "]", 47)), "47 brackets under an assignment, the bound, run");
    check_refused(nested("x = ", "[", "", "]", 48), "and 48 are refused");
    check(start(nested("x = 1", " + 1", "", "", 500)), "a long flat chain is no nesting");
}

/* A key and a verb reach the screen's JSON as written and a string escaped, so only text its parser reads is taken. */
static void test_plain_text(void)
{
    static const char *const REFUSED[] = {
        "lumilang.set('a\"b', 1)\n",
        "lumilang.set('a\\\\b', 1)\n",
        "lumilang.set('a\\nb', 1)\n",
        "lumilang.set('a\\0b', 1)\n",
        "lumilang.set(**{'a\"b': 1})\n",
        "lumilang.set(k='a\\0b')\n",
        "lumilang.set(k=str(b'\\xc0\\xaf', 'utf-8'))\n",         /* a longer spelling than needed */
        "lumilang.set(k=str(b'\\xe0\\x80\\xaf', 'utf-8'))\n",
        "lumilang.set(k=str(b'\\xed\\xa0\\x80', 'utf-8'))\n",    /* a surrogate */
        "lumilang.set(k=str(b'\\xf4\\x90\\x80\\x80', 'utf-8'))\n",   /* past U+10FFFF */
        "lumilang.emit('a\"b')\n",
        "lumilang.emit('a\\nb')\n",
    };
    /* Undecodable bytes stop at str() as a UnicodeError; the cases above reach the document build only past that check. */
    static const char *const UNDECODABLE[] = {
        "lumilang.set(str(b'\\xc8', 'utf-8'), 1)\n",
        "lumilang.set(k=str(b'\\xe2\\x82', 'utf-8'))\n",   /* a sequence cut short */
        "lumilang.set(k=str(b'\\x80', 'utf-8'))\n",
        "lumilang.emit(str(b'\\xc8', 'utf-8'), 1)\n",
    };
    int keys = s_state_count, emits = s_emit_count;
    for (size_t script = 0; script < sizeof UNDECODABLE / sizeof UNDECODABLE[0]; script++)
        check(!start(UNDECODABLE[script]) && strstr(cap_python_report(), "UnicodeError"), UNDECODABLE[script]);
    for (size_t script = 0; script < sizeof REFUSED / sizeof REFUSED[0]; script++)
        check(!start(REFUSED[script]) && strstr(cap_python_report(), "ValueError"), REFUSED[script]);
    check(s_state_count == keys && s_emit_count == emits, "and none of them writes or emits");
    check(start("lumilang.set('t\xc3\xa9', '\xc2\xb0\xe2\x82\xac\xf0\x9f\x98\x80')\n"
                "lumilang.emit('\xc3\xa9')\n"), "whole UTF-8 past ASCII is taken");
    check(!strcmp(literal_of("t\xc3\xa9"), "\"\xc2\xb0\xe2\x82\xac\xf0\x9f\x98\x80\""), "and written as it is");
    check(!strcmp(s_last_emit, "\xc3\xa9"), "and emitted as it is");
}

static void test_replace(void)
{
    check(start("lumilang.on('a', lambda: lumilang.set(first=1))\n"), "a first script starts");
    check(start("lumilang.set(second=1)\n"), "a second replaces it");
    check(!cap_python_verb("a"), "the first script's handlers are gone");
    cap_python_stop();
    check(!cap_python_running(), "stop stops");
}

/* Called from this file, so the link's --wrap redirects it: the size check raises before anything is touched. */
static bool repetition_refused(size_t item_size, size_t length, size_t times)
{
    nlr_buf_t raised;
    if (!nlr_push(&raised)) {
        mp_seq_multiply(NULL, item_size, length, times, NULL);
        nlr_pop();
        return false;
    }
    return mp_obj_exception_match(MP_OBJ_FROM_PTR(raised.ret_val), MP_OBJ_FROM_PTR(&mp_type_MemoryError));
}

/* `sequence * count` (PLG-139): ordinary ones come out as before, one larger than any object raises MemoryError. */
static void test_repetition(void)
{
    check(start("lumilang.set(text='ab' * 3, left=3 * 'ab', raw=len(b'ab' * 3), listed=len([1, 2] * 3), fixed=len(3 * (1, 2)))\n"
                "grown = [7]\n"
                "grown *= 3\n"
                "lumilang.set(grown=grown[2], none=len([1] * -1))\n"
                "lumilang.on('idle', lambda: 0)\n"), "a script that repeats sequences runs");
    check(!strcmp(literal_of("text"), "\"ababab\"") && !strcmp(literal_of("left"), "\"ababab\""), "a string repeats from either side");
    check(!strcmp(literal_of("raw"), "6") && !strcmp(literal_of("listed"), "6") && !strcmp(literal_of("fixed"), "6"),
          "bytes, a list and a tuple repeat");
    check(!strcmp(literal_of("grown"), "7") && !strcmp(literal_of("none"), "0"), "`*=` repeats, and a negative count is empty");
    check(repetition_refused(1, (size_t) PTRDIFF_MAX + 1, 1), "a repetition larger than any object raises MemoryError");
    check(repetition_refused(sizeof(mp_obj_t), PTRDIFF_MAX, 4), "so does one whose size does not fit size_t");
}

/* An error the script cannot catch, found outside every handler: each stops the script, and the panel goes on. */
static void test_stops_outside_handlers(void)
{
    static char verb[CAP_PYTHON_HEAP_BYTES + 1];
    memset(verb, 'v', sizeof verb - 1);
    check(start("lumilang.on('quiet', lambda: 0)\n"), "a script with a handler starts");
    check(!cap_python_verb(verb), "a tap whose verb text does not fit the heap runs nothing");
    check(strstr(cap_python_report(), "MemoryError raised outside a handler: script stopped") != NULL,
          "and stops the script, said");
    check(start("class Odd(Exception):\n"
                "    def __repr__(self):\n"
                "        raise ValueError('no repr')\n"
                "def boom():\n"
                "    raise Odd()\n"
                "lumilang.on('boom', boom)\n"), "a script whose error's __repr__ raises starts");
    check(!cap_python_verb("boom"), "its handler is stopped");
    check(strstr(cap_python_report(), "ValueError raised outside a handler: script stopped") != NULL,
          "the raise while its error is reported stops the script");
    check(start("class Slow(Exception):\n"
                "    def __repr__(self):\n"
                "        while True:\n"
                "            pass\n"
                "def slow():\n"
                "    raise Slow()\n"
                "lumilang.on('slow', slow)\n"), "a script whose error's __repr__ loops starts");
    check(!cap_python_verb("slow"), "its handler is stopped");
    check(strstr(cap_python_report(), "on(\"slow\") raised, script stopped: RuntimeError: an error whose text takes too long") != NULL,
          "the loop while its error is reported is stopped by the budget, and the report names the handler");
    check(start("lumilang.set(after=1)\n") && !strcmp(literal_of("after"), "1"), "the next script runs");
}

/* A budget hit at a run's final return stays pending, as this leaves it: the next run starts clean. */
static void test_pending_abort(void)
{
    check(start("def go():\n"
                "    for _ in range(3):\n"
                "        pass\n"
                "    lumilang.set(went=1)\n"
                "lumilang.on('go', go)\n"), "a script with a looping handler starts");
    mp_sched_vm_abort();
    check(cap_python_verb("go"), "an abort the last run left pending does not stop the next");
}

/* Frees a pointer the heap never gave out, which fails gc.c's own check. */
static void fail_check(void)
{
    int outside_the_heap = 0;
    gc_free(&outside_the_heap);
}

static void fail_check_held(void)
{
    python_run_hold(true);
    fail_check();
}

static void assert_outside_micropython(void) { assert(!"a check of this file's own"); }

static void *fail_check_there(void *unused)
{
    fail_check();
    return unused;
}

static void fail_check_on_another_task(void)
{
    pthread_t other;
    if (!pthread_create(&other, NULL, fail_check_there, NULL)) pthread_join(other, NULL);
}

/* Linked with --wrap=scope_new (test_cap_python.py): the next compile runs `s_on_compile` first, inside the run. */
static void (*s_on_compile)(void);
scope_t *__real_scope_new(scope_kind_t kind, mp_parse_node_t node, mp_uint_t emit_options);
scope_t *__wrap_scope_new(scope_kind_t kind, mp_parse_node_t node, mp_uint_t emit_options)
{
    void (*armed)(void) = s_on_compile;
    s_on_compile = NULL;
    if (armed) armed();
    return __real_scope_new(kind, node, emit_options);
}

/* One MicroPython check failed in `phase` stops that script, said with file and line; the next script runs. */
static void fail_one_check(const char *phase)
{
    const char *where = "py/objtype.c:1358";   /* super() over a tuple of classes reaches it (MicroPython v1.29) */
    if (!strcmp(phase, "compile")) {
        s_on_compile = fail_check;
        check(!start("lumilang.set(compiled=1)\n"), "a script whose compile fails a check does not start");
        where = "py/gc.c:";
    } else if (!strcmp(phase, "top")) {
        check(!start("lumilang.set(before=1)\nsuper((object,), 1).x\n"), "a top level that fails a check is stopped");
        check(state_find("before") < 0, "the stopped top level's writes are dropped");
    } else {
        check(start("lumilang.on('boom', lambda: super((object,), 1).x)\n"), "a script with a faulty handler starts");
        check(!cap_python_verb("boom"), "the handler that fails a check is stopped");
    }
    char said[CAP_PYTHON_REPORT_BYTES + 64];
    snprintf(said, sizeof said, "MicroPython failed its check at %s", where);
    check(strstr(cap_python_report(), said) != NULL && strstr(cap_python_report(), ": script stopped") != NULL,
          "the stop names MicroPython's file and line");
    printf("  %s: %s\n", phase, cap_python_report());
    check(!cap_python_running(), "the script is stopped");
    s_now = 1000;
    check(start("def tick():\n    lumilang.set(ticks=1)\nlumilang.every(100, tick)\n"), "the next script starts");
    cap_python_tick(1100);
    check(!strcmp(literal_of("ticks"), "1"), "and runs its every()");
}

/* The cases that abort while a script compiles. */
static const struct { const char *name; void (*on_compile)(void); const char *what; } ABORTS[] = {
    {"held", fail_check_held, "a failed check while C code holds a region"},
    {"other-file", assert_outside_micropython, "a failed assert outside MicroPython's files"},
    {"other-task", fail_check_on_another_task, "a failed check on a task that is not the interpreter's"},
};

static void say_aborting(const char *what)
{
    printf("aborting: %s (%d checks, %d failed)\n", what, checks, failures);
    fflush(stdout);
}

/* `--fault <case>`: compile, top or handler stop; second, outside (no run) and ABORTS abort. An aborting case prints
 * its line first; test_cap_python.py expects SIGABRT after it. */
static int run_fault_case(const char *name)
{
    check(cap_python_up(&HOST), "up");
    for (size_t index = 0; index < sizeof ABORTS / sizeof ABORTS[0]; index++) {
        if (strcmp(name, ABORTS[index].name)) continue;
        say_aborting(ABORTS[index].what);
        s_on_compile = ABORTS[index].on_compile;
        start("lumilang.set(armed=1)\n");
        printf("test_cap_python --fault %s: it did not abort\n", name);
        return 1;
    }
    if (!strcmp(name, "outside")) {
        say_aborting("a failed check with no run");
        fail_check();
    } else if (!strcmp(name, "second")) {
        fail_one_check("handler");
        say_aborting("a second failed check in this boot");
        start("super((object,), 1).x\n");
    } else {
        fail_one_check(name);
    }
    printf("test_cap_python --fault %s: %d checks, %d failed\n", name, checks, failures);
    return failures != 0;
}

/* One call into C that never returns (the host's get), from the top level, a timer or a tap (`--stall <where>`, one per process: the
 * interpreter is still inside it when the case ends). The caller must be back within 2 s of the process's CPU time, the
 * clock the wait is timed on, and the script off. */
static int64_t clock_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &now);
    return (int64_t) now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static int s_stalls_told;
static bool s_script_barred;
bool doc_guard_script_allowed(void) { return !s_script_barred; }   /* the panel's doc_guard.c, as the capability meets it */
void doc_guard_script_stalled(void) { s_stalls_told++; }

static int run_stall_case(const char *where)
{
    check(cap_python_up(&HOST), "up");
    bool stopped;
    int64_t began = clock_ms();
    if (!strcmp(where, "start")) {
        stopped = !start("lumilang.get('never')\n");
    } else {
        bool timer = !strcmp(where, "tick");
        check(start(timer ? "def long():\n    lumilang.get('never')\nlumilang.every(100, long)\n"
                          : "def long():\n    lumilang.get('never')\nlumilang.on('long', long)\n"), "the script starts");
        began = clock_ms();
        stopped = timer ? !cap_python_tick(s_now += 200) : !cap_python_verb("long");
    }
    int64_t waited = clock_ms() - began;
    printf("  the caller waited %lld ms of CPU time\n", (long long) waited);
    check(stopped, "the call that never ends is reported as stopped");
    check(waited < 2000, "the caller is back within 2 s");
    check(!cap_python_running(), "the script is off");
    check(s_stalls_told == 1, "the restart-loop guard was told once");
    check(strstr(cap_python_report(), "stalled") != NULL, "the report says the interpreter stalled");
    int64_t again = clock_ms();
    check(!start("lumilang.set(a=1)\n") && !cap_python_verb("long") && clock_ms() - again < 100,
          "no script runs until restart, and nothing waits");
    printf("test_cap_python --stall %s: %d checks, %d failed\n", where, checks, failures);
    fflush(stdout);
    _exit(failures != 0);
}

/* A whole script from a file (Scarf Hare's), played for `frames` frames with a tap at frame 50: it never stops. */
static void test_play(const char *path, int frames)
{
    FILE *file = fopen(path, "rb");
    static char source[CAP_PYTHON_SOURCE_MAX + 1];
    size_t length = file ? fread(source, 1, CAP_PYTHON_SOURCE_MAX, file) : 0;
    if (file) fclose(file);
    s_now = 5000;
    check(cap_python_start(source, length), "the played script starts");
    char first[CAP_PYTHON_LITERAL_BYTES];
    snprintf(first, sizeof first, "%s", literal_of("jy"));
    int moved = 0;
    for (int frame = 0; frame < frames && cap_python_running(); frame++) {
        s_now += CAP_PYTHON_EVERY_MIN_MS;
        cap_python_tick(s_now);
        if (frame == 50) cap_python_verb("jump");
        moved += strcmp(first, literal_of("jy")) != 0;
    }
    check(cap_python_running(), "the played script is still running");
    check(moved > 0, "the played script moved `jy`");
    cap_python_stop();
    printf("  played %d frames: %s\n", frames, cap_python_report());
}

int main(int count, char **arguments)
{
    if (count == 3 && !strcmp(arguments[1], "--fault")) return run_fault_case(arguments[2]);
    if (count == 3 && !strcmp(arguments[1], "--stall")) return run_stall_case(arguments[2]);
    if (count == 2) {
        check(cap_python_up(&HOST), "up");
        test_play(arguments[1], 600);
        printf("test_cap_python %s: %d checks, %d failed\n", arguments[1], checks, failures);
        return failures != 0;
    }
    check(!cap_python_ready(), "not ready before up");
    check(cap_python_up(&HOST), "up");
    s_script_barred = true;
    check(!start("lumilang.set(a=1)\n") && !cap_python_running(), "a script the restart-loop guard bars is not started");
    s_script_barred = false;
    test_set_and_get();
    test_set_numbers();
    test_every();
    test_due();
    test_on_frame();
    test_on_verb();
    test_budget();
    test_lists();
    test_refusals();
    test_no_memory();
    test_json();
    test_plain_text();
    test_nesting();
    test_repetition();
    test_built_in_calls();
    test_replace();
    test_stops_outside_handlers();
    test_pending_abort();
    printf("test_cap_python: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
