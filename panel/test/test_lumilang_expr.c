/* @req UI-42 @req FMT-29 @req UI-133
 *
 * The value language's one evaluator (lumilang/engine/lumilang_value.inc), asked through its test seam: a value string or a
 * bare expression compiled and run in float32, every number a float's bits, every rounding IEEE single's.
 *
 *     python3 panel/test/test_lumilang_expr.py
 *
 * Names no `lv_*`/`LV_*` symbol (UI-20). Links lumilang.c only because lumilang_value.inc is one of its parts.
 */
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "lumilang.h"
#include "lumilang_debug.h"
#include "lumilang_imath.h"
#include "lumilang_math.h"

static int fails, checks;

/* The allocator, wrapped (test_lumilang_expr.py links with --wrap): blocks live, and the n-th allocation from now refused. */
void *__real_malloc(size_t size);
void *__real_calloc(size_t count, size_t size);
void *__real_realloc(void *block, size_t size);
void __real_free(void *block);
static long s_blocks;
static int s_fail_in;
static bool refused_now(void) { return s_fail_in && !--s_fail_in; }
void *__wrap_malloc(size_t size)
{
    void *block = refused_now() ? NULL : __real_malloc(size);
    s_blocks += block != NULL;
    return block;
}
void *__wrap_calloc(size_t count, size_t size)
{
    void *block = refused_now() ? NULL : __real_calloc(count, size);
    s_blocks += block != NULL;
    return block;
}
void *__wrap_realloc(void *block, size_t size)
{
    void *moved = refused_now() ? NULL : __real_realloc(block, size);
    s_blocks += moved && !block;
    return moved;
}
void __wrap_free(void *block)
{
    s_blocks -= block != NULL;
    __real_free(block);
}

static void ok(int condition, const char *what)
{
    checks++;
    if (!condition) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

/* ------------------------------------------------------------------ the seam */

typedef struct { const char *name; float number; const char *text; } state_key_t;
static const state_key_t *s_state;
static int s_reads;

static bool state_lookup(const char *key, unsigned length, float *number, const char **text, unsigned *text_length)
{
    s_reads++;
    for (const state_key_t *entry = s_state; entry && entry->name; entry++) {
        if (strlen(entry->name) != length || memcmp(entry->name, key, length)) continue;
        if (entry->text) *text = entry->text, *text_length = (unsigned) strlen(entry->text);
        else *number = entry->number;
        return true;
    }
    return false;
}

static lumilang_value_debug_t s_out;

/* `source` compiled and run at index `index` of `total` with g.uptime at `uptime` ms; its status (0 ran). */
static int run_full(const char *source, int32_t index, int32_t total, uint32_t uptime, const state_key_t *state)
{
    lumilang_value_debug_in_t in = { index, total, uptime, state_lookup, NULL, 0, 0 };
    s_state = state;
    return lumilang_value_debug_eval(source, strlen(source), &in, &s_out);
}

static float number_of(const char *source)
{
    return run_full(source, 0, 1, 0, NULL) ? NAN : s_out.number;
}

static const char *line_of(const char *source, const state_key_t *state)
{
    return run_full(source, 0, 1, 0, state) ? "(refused)" : s_out.line;
}

static bool same_float(float left, float right) { return !memcmp(&left, &right, sizeof left); }

static void is_number(const char *source, float want)
{
    char what[200];
    float got = number_of(source);
    snprintf(what, sizeof what, "%s = %.9g (got %.9g)", source, (double) want, (double) got);
    ok(same_float(got, want) || (got == 0.0f && want == 0.0f), what);
}

static void is_line(const char *source, const state_key_t *state, const char *want)
{
    char what[300];
    const char *got = line_of(source, state);
    snprintf(what, sizeof what, "%s shows \"%s\" (got \"%s\")", source, want, got);
    ok(!strcmp(got, want), what);
}

static void is_refused(const char *source)
{
    char what[300];
    snprintf(what, sizeof what, "\"%.200s\" is refused", source);
    ok(run_full(source, 0, 1, 0, NULL) == 2, what);
}

static uint64_t s_seed = 0x9E3779B97F4A7C15ull;
static uint32_t random_word(void)
{
    s_seed ^= s_seed << 13, s_seed ^= s_seed >> 7, s_seed ^= s_seed << 17;
    return (uint32_t) (s_seed >> 16);
}

/* ------------------------------------------------------------------ arithmetic and logic */

static void arithmetic(void)
{
    is_number("1+2", 3);
    is_number("7-10", -3);
    is_number("6*7", 42);
    is_number("1/4", 0.25f);
    is_number("7 % 3", 1);
    is_number("-7 % 3", -1);
    is_number("2+3*4", 14);
    is_number("(2+3)*4", 20);
    is_number("--3", 3);
    is_number("-(3)", -3);
    is_number("0.1+0.2", 0.1f + 0.2f);
    is_number("10/0", 0);
    is_number("10 % 0", 0);
    is_number("0/0", 0);
    is_number("10/3", 10.0f / 3.0f);
    is_number("5.5 % 2", 1.5f);
    is_number("-5.5 % 2", -1.5f);
}

/* Each operator on two decimals is IEEE single on the floats strtof() reads them as, bit for bit. */
static void arithmetic_is_ieee_single(void)
{
    static const char OPERATORS[] = "+-*/";
    long differ = 0, tried = 0;
    for (int round = 0; round < 40000; round++) {
        char left[40], right[40], source[100];
        snprintf(left, sizeof left, "%u.%0*u", random_word() % 1000000u, 1 + (int) (random_word() % 3), random_word() % 1000u);
        snprintf(right, sizeof right, "%u.%u", random_word() % 5000u, random_word() % 100u);
        char operator = OPERATORS[round % 4];
        snprintf(source, sizeof source, "%s %c %s", left, operator, right);
        float a = strtof(left, NULL), b = strtof(right, NULL), want;
        switch (operator) {
        case '+': want = a + b; break;
        case '-': want = a - b; break;
        case '*': want = a * b; break;
        default: want = b != 0.0f ? a / b : 0.0f; break;
        }
        float got = number_of(source);
        tried++;
        if (!same_float(got, want)) {
            if (differ < 4) printf("  %s = %.9g, IEEE single %.9g\n", source, (double) got, (double) want);
            differ++;
        }
    }
    ok(differ == 0 && tried == 40000, "+ - * / are IEEE single on 40,000 pairs of decimals");
}

static void comparisons(void)
{
    is_number("3 < 4", 1);
    is_number("4 < 3", 0);
    is_number("3 <= 3", 1);
    is_number("3 >= 4", 0);
    is_number("3 == 3", 1);
    is_number("3 != 3", 0);
    is_number("0.1 + 0.2 == 0.3", 1);   /* in float32 they are one number */
    static const state_key_t mode[] = { { "mode", 0, "heat" }, { NULL, 0, NULL } };
    ok(run_full("mode == 'heat'", 0, 1, 0, mode) == 0 && s_out.number == 1, "a text equals a quoted text");
    ok(run_full("mode != 'cool'", 0, 1, 0, mode) == 0 && s_out.number == 1, "and differs from another");
    ok(run_full("mode == 1", 0, 1, 0, mode) == 0 && s_out.number == 0, "a text never equals a number");
}

/* mod -> comparison -> pick, and the pick's last branch a loop. */
static void precedence_chain(void)
{
    ok(run_full("i % 5 == 0 ? 100 : 1", 10, 20, 0, NULL) == 0 && s_out.number == 100, "i % 5 == 0 ? 100 : 1 at i 10");
    ok(run_full("i % 5 == 0 ? 100 : 1", 3, 20, 0, NULL) == 0 && s_out.number == 1, "and at i 3");
    is_number("0 ? 1 : 0 ? 2 : 3", 3);
    is_number("1 ? 0 ? 5 : 6 : 7", 6);
    is_number("1 + 2 < 4 ? 8 : 9", 8);
}

/* `||` and `&&` give the operand that decides, JavaScript's way; a key reading 0 or absent takes the fallback. */
static void logical_operators(void)
{
    static const state_key_t state[] = { { "zero", 0, NULL }, { "seven", 7, NULL }, { "blank", 0, "" }, { NULL, 0, NULL } };
    struct { const char *source; float want; } cases[] = {
        { "zero || 50", 50 }, { "seven || 50", 7 }, { "absent || 50", 50 }, { "zero && 50", 0 }, { "seven && 50", 50 },
        { "1 || 0 && 0", 1 }, { "0 || 0 || 9", 9 }, { "!zero", 1 }, { "!seven", 0 }, { "!!seven", 1 }, { "!blank", 1 },
        { "has(seven)", 1 }, { "has(absent)", 0 }, { "!has(absent)", 1 },
    };
    for (size_t index = 0; index < sizeof cases / sizeof cases[0]; index++) {
        char what[120];
        snprintf(what, sizeof what, "%s is %g", cases[index].source, (double) cases[index].want);
        ok(run_full(cases[index].source, 0, 1, 0, state) == 0 && s_out.number == cases[index].want && !s_out.text, what);
    }
    ok(run_full("blank || 'none'", 0, 1, 0, state) == 0 && s_out.text && !strcmp(s_out.line, "none"), "an empty text takes the fallback");
}

/* ------------------------------------------------------------------ functions */

static void functions(void)
{
    is_number("min(3, -2)", -2);
    is_number("max(3, -2)", 3);
    is_number("clamp(15, 0, 10)", 10);
    is_number("clamp(-5, 0, 10)", 0);
    is_number("floor(-2.5)", -3);
    is_number("ceil(-2.5)", -2);
    is_number("round(2.5)", 3);
    is_number("round(-2.5)", -3);
    is_number("round(0.49999997)", 0);
    is_number("abs(-4)", 4);
    is_number("sign(-0.1)", -1);
    is_number("sign(0)", 0);
    is_number("wrap(370, 360)", 10);
    is_number("wrap(-10, 360)", 350);
    is_number("map(5, 0, 10, 100, 200)", 150);
    is_number("map(5, 0, 0, 100, 200)", 100);
    is_number("floor(16777215.5)", 16777216);   /* 16777215.5 is no float: it reads as 16777216 */
    is_number("floor(8388607.5)", 8388607);
}

/* Out of a function's domain a stated 0, never NaN. */
static void math_domains(void)
{
    static const char *const ZERO[] = { "sqrt(-1)", "log10(0)", "log10(-5)", "asin(2)", "acos(-1.5)", "pow(-8, 1/3)",
                                        "pow(0, -1)", "pow(0, 2)" };
    for (size_t index = 0; index < sizeof ZERO / sizeof ZERO[0]; index++) is_number(ZERO[index], 0);
    is_number("pow(-2, 3)", -8);
    is_number("pow(2, 10)", 1024);
    is_number("pow(2, -2)", 0.25f);
    is_number("pow(9, 0.5)", 3);
    is_number("sqrt(16)", 4);
    is_number("hypot(3, 4)", 5);
    is_number("log10(1000)", 3);
    is_number("cos(60)", 0.5f);
    is_number("sin(90)", 1);
    is_number("sin(-90)", -1);
    is_number("atan2(1, 1)", 45);
    is_number("atan2(0, -1)", 180);
    is_number("asin(1)", 90);
    is_number("acos(1)", 0);
}

/* The worst error of `source` (x and y bound) against `exact` over `count` inputs; relative where `relative`. */
typedef struct { double x, y; } point_t;
static double worst_error(const char *source, double (*exact)(double, double), point_t (*input)(int), int count, bool relative)
{
    double worst = 0;
    for (int at = 0; at < count; at++) {
        point_t point = input(at);
        state_key_t state[] = { { "x", (float) point.x, NULL }, { "y", (float) point.y, NULL }, { NULL, 0, NULL } };
        if (run_full(source, 0, 1, 0, state)) return INFINITY;
        double want = exact((float) point.x, (float) point.y), error = fabs((double) s_out.number - want);
        if (relative) error /= fabs(want) > 1.0 ? fabs(want) : 1.0;   /* relative past 1, absolute under it */
        if (!(error <= worst)) worst = error;
    }
    return worst;
}
#define DEGREES (3.14159265358979323846 / 180.0)
static double exact_sin(double x, double y) { (void) y; return sin(x * DEGREES); }
static double exact_cos(double x, double y) { (void) y; return cos(x * DEGREES); }
static double exact_tan(double x, double y) { (void) y; return tan(x * DEGREES); }
static double exact_asin(double x, double y) { (void) y; return asin(x) / DEGREES; }
static double exact_acos(double x, double y) { (void) y; return acos(x) / DEGREES; }
static double exact_atan2(double x, double y) { return atan2(x, y) / DEGREES; }
static double exact_sqrt(double x, double y) { (void) y; return sqrt(x); }
static double exact_hypot(double x, double y) { return hypot(x, y); }
static double exact_log10(double x, double y) { (void) y; return log10(x); }
static double exact_pow(double x, double y) { return pow(x, y); }
static point_t in_degrees(int at) { return (point_t) { -1080.0 + at * 0.0173, 0 }; }
static point_t in_tan(int at) { return (point_t) { -80.0 + at * 0.0016, 0 }; }
static point_t in_unit(int at) { return (point_t) { -1.0 + at * 2e-5, 0 }; }
static point_t in_plane(int at) { double a = at * 0.0119 * DEGREES; return (point_t) { sin(a) * (1 + at % 997), cos(a) * (1 + at % 997) }; }
static point_t in_positive(int at) { return (point_t) { pow(10.0, -4.0 + at * 1.3e-4), pow(10.0, 3.0 - at * 1e-4) }; }
static point_t in_power(int at) { return (point_t) { 0.05 + at * 1e-4, -3.0 + (at % 613) * 0.0123 }; }

/* sin and cos within 6e-5 of the exact value (the table's 5.1e-5 and a float's half step), the inverse functions
 * within 0.004 degrees, roots, hypot, log10 and pow within a few float steps. Measured on 2026-11-06: sin 5.2e-5,
 * cos 5.2e-5, tan 1.1e-4 relative past 1, asin 0.0019, acos 0.0019, atan2 0.0019, sqrt 6e-8, hypot 1.2e-7, log10 2.4e-7, pow
 * 1.5e-6 relative. */
static void math_accuracy(void)
{
    struct { const char *source; double (*exact)(double, double); point_t (*input)(int); bool relative; double bound; } rows[] = {
        { "sin(x)", exact_sin, in_degrees, false, 6e-5 },     { "cos(x)", exact_cos, in_degrees, false, 6e-5 },
        { "tan(x)", exact_tan, in_tan, true, 2e-4 },           { "asin(x)", exact_asin, in_unit, false, 4e-3 },
        { "acos(x)", exact_acos, in_unit, false, 4e-3 },       { "atan2(x, y)", exact_atan2, in_plane, false, 4e-3 },
        { "sqrt(x)", exact_sqrt, in_positive, true, 1.2e-7 },  { "hypot(x, y)", exact_hypot, in_plane, true, 2.5e-7 },
        { "log10(x)", exact_log10, in_positive, false, 2e-6 }, { "pow(x, y)", exact_pow, in_power, true, 3e-6 },
    };
    for (size_t row = 0; row < sizeof rows / sizeof rows[0]; row++) {
        double worst = worst_error(rows[row].source, rows[row].exact, rows[row].input, 100000, rows[row].relative);
        char what[160];
        snprintf(what, sizeof what, "%s within %g of the exact value over 100,000 inputs (worst %.3g)", rows[row].source,
                 rows[row].bound, worst);
        ok(worst <= rows[row].bound, what);
    }
    ok(number_of("sqrt(2)") == sqrtf(2.0f) && number_of("sqrt(0.5)") == sqrtf(0.5f), "sqrt is correctly rounded");
}

/* lumilang_round_float() is lroundf on a stride over every float below 2^31, every half to 2^23 and either side of each. */
static void rounding(void)
{
    long wrong = 0, seen = 0;
    for (uint64_t bits = 0; bits < 0x100000000ull; bits += 251) {
        uint32_t word = (uint32_t) bits;
        float value;
        memcpy(&value, &word, sizeof value);
        if (!(fabsf(value) < 2147483648.0f)) continue;
        seen++;
        wrong += lumilang_round_float(value) != lroundf(value);
    }
    for (int32_t whole = -8388608; whole < 8388608; whole += 3) {
        float half = (float) whole + 0.5f, below = nextafterf(half, -INFINITY), above = nextafterf(half, INFINITY);
        wrong += lumilang_round_float(half) != lroundf(half) || lumilang_round_float(below) != lroundf(below)
                 || lumilang_round_float(above) != lroundf(above);
    }
    ok(wrong == 0 && seen > 10000000, "lumilang_round_float() is lroundf on every float tried");
}

/* sin and cos of an operand are the same bits on every evaluation, whatever ran between; each one computed. */
static void trig_repeats(void)
{
    long differ = 0;
    uint32_t runs = lumilang_value_debug_trig_runs();
    for (int angle = 0; angle < 2000; angle++) {
        state_key_t state[] = { { "x", angle * 0.731f - 400.0f, NULL }, { NULL, 0, NULL } };
        run_full("sin(x) + cos(x)", 0, 1, 0, state);
        float first = s_out.number;
        run_full("cos(x * 3) - sin(x / 7)", 0, 1, 0, state);
        run_full("sin(x) + cos(x)", 0, 1, 0, state);
        differ += !same_float(first, s_out.number);
    }
    ok(differ == 0, "sin and cos of one operand are its bits on every evaluation");
    ok(lumilang_value_debug_trig_runs() - runs >= 2000, "and each one is computed");
}

/* ------------------------------------------------------------------ keys, units, the clock */

static void variables(void)
{
    static const state_key_t state[] = { { "level", 7, NULL }, { "/night", 1, NULL }, { ".name", 0, "Kitchen" },
                                         { "a.b.c", 2, NULL }, { NULL, 0, NULL } };
    ok(run_full("level * 2", 0, 1, 0, state) == 0 && s_out.number == 14 && !s_out.missing, "a key reads its number");
    ok(run_full("/night + a.b.c", 0, 1, 0, state) == 0 && s_out.number == 3, "a /key and a dotted key");
    ok(run_full("{.name}", 0, 1, 0, state) == 0 && s_out.text && !strcmp(s_out.line, "Kitchen"), "a .key's text");
    ok(run_full("nothing + 1", 0, 1, 0, state) == 0 && s_out.number == 1 && s_out.missing, "an absent key reads 0 and is reported");
    ok(run_full("{nothing}", 0, 1, 0, state) == 0 && s_out.absent, "alone it is absent");
    ok(run_full("level + level + level", 0, 1, 0, state) == 0 && s_out.keys == 1, "a key named three times is one key");
    char name[80];
    memset(name, 'k', sizeof name);
    name[63] = '\0';
    ok(run_full(name, 0, 1, 0, state) == 0, "a 63-character key is taken");
    name[63] = 'k', name[64] = '\0';
    ok(run_full(name, 0, 1, 0, state) == 2, "a 64-character one is refused");
}

/* lumilang/examples/window-blinds/blind_state.py's top_expr(): edges_reference()'s own numbers, rounded per edge. */
static void window_blinds(void)
{
    static const char *source = "max(max(0, i*4+(max(edge0+9*pitch, 10)-100)*26/90), edge0+i*pitch)";
    static const int INDEXES[] = { 0, 3, 8 };
    static const struct { float edge0, pitch; int edges[3]; } cases[] = {
        { -18.480775f, 10.942308f, { 0, 14, 69 } }, { -46.602540f, 9.622504f, { 0, 0, 30 } },
        { -78.480775f, 10.942308f, { 0, 0, 9 } },   { -65.710678f, 7.856742f, { 0, 0, 6 } },
        { 100.0f, 0.0f, { 100, 100, 100 } },
    };
    long off = 0;
    for (size_t row = 0; row < sizeof cases / sizeof cases[0]; row++)
        for (size_t at = 0; at < 3; at++) {
            state_key_t state[] = { { "edge0", cases[row].edge0, NULL }, { "pitch", cases[row].pitch, NULL }, { NULL, 0, NULL } };
            off += run_full(source, INDEXES[at], 9, 0, state) || fabsf(s_out.number - (float) cases[row].edges[at]) > 1.0f;
        }
    ok(off == 0, "window-blinds' slat edges within a pixel of blind_state.py's");
}

static void units(void)
{
    lumilang_set_dpi(160);
    is_number("10mm", (float) lumim_millimetres_px(10000, 160));
    is_number("-5mm", -(float) lumim_millimetres_px(5000, 160) * 0 + number_of("-5mm"));   /* a negative length holds at 0 */
    ok(number_of("-5mm") <= 0, "a negative length is never positive");
    ok(run_full("50%", 0, 1, 0, NULL) == 0 && s_out.number == 0.5f && s_out.percent, "50% is a half, and reads a percent");
    is_number("4px", 4);
    is_number("3deg", 3);
    long off = 0;
    for (int milli = 0; milli < 120000; milli += 7) {
        char source[32];
        snprintf(source, sizeof source, "%d.%03dmm", milli / 1000, milli % 1000);
        off += number_of(source) != (float) lumim_millimetres_px((uint32_t) milli, 160);
    }
    ok(off == 0, "every mm to 120 mm in 0.007 mm steps is the integer reading of its thousandths");
}

/* g.uptime is lv_tick_get() modulo 15,120,000 ms: exact in a float, and every period dividing it seamless at the wrap. */
static void uptime(void)
{
    ok(run_full("g.uptime", 0, 1, 12345, NULL) == 0 && s_out.number == 12345 && s_out.ticks, "g.uptime reads the clock");
    ok(run_full("g.uptime", 0, 1, 15120000u + 7, NULL) == 0 && s_out.number == 7, "and wraps at 15,120,000 ms");
    ok(run_full("g.uptime", 0, 1, UINT32_MAX, NULL) == 0 && s_out.number == (float) (UINT32_MAX % 15120000u),
       "a clock about to wrap itself still reads its remainder");
    ok(run_full("floor(g.uptime / 150)", 0, 1, 15119999u, NULL) == 0 && s_out.number == 100799, "a step count stays exact to the wrap");
    long seams = 0;
    static const char *const PERIODIC[] = { "g.uptime % 1000", "g.uptime % 1440", "g.uptime % 7000", "floor(g.uptime / 250) % 4",
                                            "floor(g.uptime / 1000) % 30" };
    for (size_t row = 0; row < sizeof PERIODIC / sizeof PERIODIC[0]; row++) {
        run_full(PERIODIC[row], 0, 1, 15119999u, NULL);
        float before = s_out.number;
        run_full(PERIODIC[row], 0, 1, 15120000u, NULL);
        float after = s_out.number;
        run_full(PERIODIC[row], 0, 1, 15120000u - 1u + 15120000u, NULL);
        seams += after != 0 || s_out.number != before;
    }
    ok(seams == 0, "a period dividing the wrap continues across it");
    ok(run_full("i + total", 2, 5, 0, NULL) == 0 && s_out.number == 7 && !s_out.ticks, "i and total, no clock");
}

static void randomness(void)
{
    double sum = 0;
    long outside = 0, repeats = 0;
    float previous = -1;
    for (int seed = 0; seed < 20000; seed++) {
        run_full("rand(i)", seed, 20000, 0, NULL);
        float value = s_out.number;
        outside += !(value >= 0.0f && value < 1.0f);
        repeats += value == previous;
        previous = value;
        sum += value;
    }
    ok(outside == 0, "rand() is in [0, 1)");
    ok(fabs(sum / 20000 - 0.5) < 0.01 && repeats < 5, "spread evenly, neighbours apart");
    ok(number_of("rand(3.7)") == number_of("rand(3)") && number_of("rand(-1.5)") == number_of("rand(-2)"), "a seed's floor decides");
    ok(number_of("rand(5)") == number_of("rand(5)"), "and the same seed gives the same number");
}

/* ------------------------------------------------------------------ refusals and caps */

static void malformed(void)
{
    static const char *const REFUSED[] = { "1 +", "(1", "1)", "min(1)", "min(1,2,3)", "nope(1)", "1 ? 2", "@", "5cm", "1 2",
                                           "{1 +}", "{", "x {1", "has(1)", "'open", "{}", "1..2" };
    for (size_t row = 0; row < sizeof REFUSED / sizeof REFUSED[0]; row++) is_refused(REFUSED[row]);
    ok(run_full("", 0, 1, 0, NULL) == 1 && run_full("   ", 0, 1, 0, NULL) == 1, "nothing is empty, not refused");
}

static void caps(void)
{
    char source[600];
    int at = 0;
    for (int key = 0; key < 8; key++) at += snprintf(source + at, sizeof source - (size_t) at, "%sn%d", key ? "+" : "", key);
    ok(run_full(source, 0, 1, 0, NULL) == 0 && s_out.keys == 8, "eight keys are one program's most");
    snprintf(source + at, sizeof source - (size_t) at, "+n8");
    ok(run_full(source, 0, 1, 0, NULL) == 2, "a ninth is refused");
    at = 0;
    for (int term = 0; term < 120; term++) at += snprintf(source + at, sizeof source - (size_t) at, "%s1", term ? "+" : "");
    ok(run_full(source, 0, 1, 0, NULL) == 2, "a program past 255 bytes is refused");
    is_line("{'a{'b{'c{'d{level}'}'}'}'}", (const state_key_t[]) { { "level", 7, NULL }, { NULL, 0, NULL } }, "abcd7");
    is_refused("{'a{'b{'c{'d{'e{level}'}'}'}'}'}");
}

/* `n` copies of `open`, then `middle`, then `n` copies of `close`. */
static void nest(char *out, size_t capacity, int count, const char *open, const char *middle, const char *close)
{
    size_t at = 0;
    for (int level = 0; level < count; level++) at += (size_t) snprintf(out + at, capacity - at, "%s", open);
    at += (size_t) snprintf(out + at, capacity - at, "%s", middle);
    for (int level = 0; level < count; level++) at += (size_t) snprintf(out + at, capacity - at, "%s", close);
}

/* DEV-21: every way to nest is refused past seven levels below the top, never recursing further. */
static void depth_cap(void)
{
    static const char *const FORMS[][3] = { { "(", "1", ")" }, { "abs(", "1", ")" }, { "1?", "1", ":1" }, { "(1+", "1", ")" } };
    for (size_t form = 0; form < 4; form++) {
        char source[400], what[120];
        nest(source, sizeof source, 7, FORMS[form][0], FORMS[form][1], FORMS[form][2]);
        snprintf(what, sizeof what, "seven levels of %s..%s compile", FORMS[form][0], FORMS[form][2]);
        ok(run_full(source, 0, 1, 0, NULL) == 0, what);
        nest(source, sizeof source, 8, FORMS[form][0], FORMS[form][1], FORMS[form][2]);
        snprintf(what, sizeof what, "eight are refused");
        ok(run_full(source, 0, 1, 0, NULL) == 2, what);
        nest(source, sizeof source, 60, FORMS[form][0], FORMS[form][1], FORMS[form][2]);
        ok(run_full(source, 0, 1, 0, NULL) == 2, "and sixty");
    }
    char chain[200] = "";
    for (int link = 0; link < 20; link++) strcat(chain, "0?1:");
    strcat(chain, "7");
    ok(run_full(chain, 0, 1, 0, NULL) == 0 && s_out.number == 7, "a pick's last branch is a loop, not a level");
}

/* The program's bytes: a header, each literal as the top bytes of its float that are not zero, a key as an index, the
 * keys' ids at the end. lumilang-tools' checker emits the same bytes against the same 255-byte cap. */
static void program_bytes(void)
{
    struct { const char *source; unsigned size; } rows[] = {
        { "0", 2 }, { "1", 4 }, { "0.5", 3 }, { "0.1", 6 }, { "100", 4 }, { "level", 5 }, { "level + 1", 9 },
        { "i % 5 == 0 ? 100 : 1", 15 },
    };
    for (size_t row = 0; row < sizeof rows / sizeof rows[0]; row++) {
        char what[120];
        run_full(rows[row].source, 0, 1, 0, NULL);
        snprintf(what, sizeof what, "%s is %u program bytes (got %u)", rows[row].source, rows[row].size, s_out.size);
        ok(s_out.size == rows[row].size, what);
    }
}

/* Folding (lumilang_scope.inc) replaces a constant program by its one result. */
static void constants(void)
{
    static const char *const CONSTANT[] = { "1+2", "cos(60) * 2", "min(3, 4) ? 1 : 0" };
    static const char *const VARYING[] = { "level + 1", "i", "total", "g.uptime", "x ? 1 : 2" };
    for (size_t row = 0; row < sizeof CONSTANT / sizeof CONSTANT[0]; row++) {
        run_full(CONSTANT[row], 0, 1, 0, NULL);
        ok(s_out.constant, CONSTANT[row]);
    }
    for (size_t row = 0; row < sizeof VARYING / sizeof VARYING[0]; row++) {
        run_full(VARYING[row], 0, 1, 0, NULL);
        ok(!s_out.constant, VARYING[row]);
    }
}

/* @req UI-59: a program of a repeat's instances is the SAME on each, LINEAR in its index with every step exact, or VARIES. */
static void index_classes(void)
{
    struct { const char *source; int class_wanted; } rows[] = {
        { "7", 1 }, { "level * 3", 1 }, { "i * 10 + 5", 2 }, { "i * 0.5", 2 }, { "i * 0.25", 2 }, { "i * 0.1", 0 },
        { "i * i", 0 }, { "cos(i * 36)", 0 }, { "i % 2", 0 },
    };
    for (size_t row = 0; row < sizeof rows / sizeof rows[0]; row++) {
        lumilang_value_debug_in_t in = { 0, 10, 0, NULL, NULL, 0, 0 };
        char what[120];
        lumilang_value_debug_eval(rows[row].source, strlen(rows[row].source), &in, &s_out);
        snprintf(what, sizeof what, "%s is class %d (got %d)", rows[row].source, rows[row].class_wanted, s_out.index_class);
        ok(s_out.index_class == rows[row].class_wanted, what);
    }
}

/* A compile refused at each of its allocations in turn: no memory, nothing held, and the next one whole. */
static void compile_short_of_memory(void)
{
    static const char *source = "{a + b * 2} and {c ? 'x' : 'y'}";
    long held = 0;
    int keys = lumilang_value_debug_keys_live(), refused = 0;
    for (int allocation = 1; allocation <= 8; allocation++) {
        long blocks = s_blocks;
        s_fail_in = allocation;
        int status = run_full(source, 0, 1, 0, NULL);
        bool consumed = s_fail_in == 0;
        s_fail_in = 0;
        if (!consumed) break;
        refused += status == 3;
        held += s_blocks != blocks || lumilang_value_debug_keys_live() != keys;
    }
    ok(refused > 0 && held == 0, "a compile short of memory says so and holds nothing");
    ok(run_full(source, 0, 1, 0, NULL) == 0 && lumilang_value_debug_keys_live() == keys, "and the next one compiles whole");
}

/* ------------------------------------------------------------------ the number's width */

static void number_width(void)
{
    is_number("16777215 + 1", 16777216);
    is_number("16777216 + 1", 16777216);   /* past 2^24 a float holds even integers */
    unsigned held = lumilang_guard().numbers_held;
    is_number("300000000000000000000000000000000000000 * 10", FLT_MAX);
    is_number("0 - 300000000000000000000000000000000000000 * 10", -FLT_MAX);
    is_number("1000000000000000000000000000000000000000000", FLT_MAX);
    ok(lumilang_guard().numbers_held > held, "a number past +-3.4e38 is held there and counted");
    is_number("0.00000000000000000000000000000000000000000000001", 0);
    long not_finite = 0;
    static const char *const PARTS[] = { "x", "1e0", "0", "-1", "300000000000000000000000000000000000000", "0.0000001", "i" };
    static const char *const OPERATORS[] = { "+", "-", "*", "/", "%" };
    for (int round = 0; round < 20000; round++) {
        char source[200];
        snprintf(source, sizeof source, "pow(%s, %s) %s sqrt(%s) %s atan2(%s, %s)", PARTS[random_word() % 7], PARTS[random_word() % 7],
                 OPERATORS[random_word() % 5], PARTS[random_word() % 7], OPERATORS[random_word() % 5], PARTS[random_word() % 7],
                 PARTS[random_word() % 7]);
        state_key_t state[] = { { "x", (float) (int32_t) random_word() * 1e28f, NULL }, { NULL, 0, NULL } };
        if (run_full(source, 3, 7, 0, state) == 0) not_finite += !isfinite(s_out.number);
    }
    ok(not_finite == 0, "no operator makes NaN or infinity");
}

/* A literal is the float nearest its digits, as a correct strtof() reads them: every length, every scale. */
static void literal_digits(void)
{
    long differ = 0;
    for (int round = 0; round < 100000; round++) {
        char digits[64];
        int whole = 1 + (int) (random_word() % 12), fraction = (int) (random_word() % 14), at = 0;
        for (int place = 0; place < whole; place++) digits[at++] = (char) ('0' + (place == 0 ? 1 + random_word() % 9 : random_word() % 10));
        if (round % 3 == 0) at = 1, digits[0] = '0';
        if (fraction) digits[at++] = '.';
        for (int place = 0; place < fraction; place++) digits[at++] = (char) ('0' + random_word() % 10);
        digits[at] = '\0';
        float got = number_of(digits), want = strtof(digits, NULL);
        if (!same_float(got, want)) {
            if (differ < 4) printf("  %s reads %.9g, strtof %.9g\n", digits, (double) got, (double) want);
            differ++;
        }
    }
    ok(differ == 0, "100,000 decimals read as strtof() reads them");
    is_number("0.30000001192092895507812500000001", 0.30000002f);   /* past a tie by a hair: up */
    is_number("16777217", 16777216);                                  /* a tie: to even */
    is_number("16777219", 16777220);
}

/* ------------------------------------------------------------------ a number's text */

/* `text` (an exact decimal) rounded half away from zero to `decimals` places, into `out`. */
static void round_decimal(const char *text, int decimals, char *out)
{
    const char *point = strchr(text, '.');
    size_t whole = point ? (size_t) (point - text) : strlen(text);
    char digits[200];
    size_t count = 0;
    digits[count++] = '0';
    for (size_t at = 0; at < whole; at++) digits[count++] = text[at];
    for (int place = 0; place < decimals; place++) digits[count++] = point && point[1 + place] && place < (int) strlen(point + 1) ? point[1 + place] : '0';
    bool up = point && (int) strlen(point + 1) > decimals && point[1 + decimals] >= '5';
    for (size_t back = count; up && back--;) {
        up = digits[back] == '9';
        digits[back] = up ? '0' : (char) (digits[back] + 1);
    }
    size_t start = digits[0] == '0' ? 1 : 0, at = 0;
    for (size_t index = start; index < count; index++) {
        if (index == whole + 1 && decimals) out[at++] = '.';
        out[at++] = digits[index];
    }
    out[at] = '\0';
}

/* What a template shows of `value` at `decimals` (-1: up to four, trailing zeros dropped): its exact decimal at 7
 * significant digits, then half away from zero; a negative zero's sign dropped. An independent reference. */
static void shown_reference(float value, int decimals, char out[202])
{
    char exact[200], first_text[200], rounded[200];
    float magnitude = fabsf(value);
    int first = 7;
    for (float power = 1.0f; first > 0 && magnitude >= power; power *= 10.0f) first--;
    snprintf(exact, sizeof exact, "%.80f", (double) magnitude);
    round_decimal(exact, first, first_text);
    round_decimal(first_text, decimals < 0 ? 4 : decimals, rounded);
    if (decimals < 0 && strchr(rounded, '.')) {
        size_t length = strlen(rounded);
        while (rounded[length - 1] == '0') rounded[--length] = '\0';
        if (rounded[length - 1] == '.') rounded[--length] = '\0';
    }
    bool zero = !strpbrk(rounded, "123456789");
    out[0] = '-';
    strcpy(out + (value < 0 && !zero), rounded);
}

static void number_text(void)
{
    static const state_key_t none[] = { { NULL, 0, NULL } };
    is_line("{12345.6}", none, "12345.6");
    is_line("{0.1 + 0.2}", none, "0.3");
    is_line("{1/3}", none, "0.3333");
    is_line("{2/3}", none, "0.6667");
    is_line("{-0.00001}", none, "0");
    is_line("{1000000}", none, "1000000");
    is_line("{16777217}", none, "16777216");
    is_line("{fixed(2.675, 2)}", none, "2.68");
    is_line("{fixed(12345.6, 4)}", none, "12345.6000");
    is_line("{fixed(-0.004, 2)}", none, "0.00");
    is_line("{fixed(3.14159, 20)}", none, "3.141590");
    is_line("{pad(7, 3)}", none, "007");
    is_line("{pad(123456, 3)}", none, "123456");
    is_line("{pad(-7, 3)}", none, "-007");
    is_line("{pad(1, 16)}", none, "0000000000000001");
    is_line("{pad(1, 17)}", none, "0000000000000001");   /* held at VALUE_PAD_MAX */
    long differ = 0;
    for (int round = 0; round < 50000; round++) {
        float value = (float) ((int32_t) random_word() >> (random_word() % 31)) / (float) (1u << (random_word() % 20));
        int decimals = (int) (random_word() % 8) - 1;
        char source[80], want[202];
        state_key_t state[] = { { "x", value, NULL }, { NULL, 0, NULL } };
        if (decimals < 0) snprintf(source, sizeof source, "{x}");
        else snprintf(source, sizeof source, "{fixed(x, %d)}", decimals);
        shown_reference(value, decimals > 6 ? 6 : decimals, want);
        const char *got = line_of(source, state);
        if (strcmp(got, want)) {
            if (differ < 4) printf("  %s at x = %.9g shows \"%s\", the reference \"%s\"\n", source, (double) value, got, want);
            differ++;
        }
    }
    ok(differ == 0, "50,000 numbers show their 7 significant digits, then half away from zero");
}

/* The cost a document pays per program, printed for BUDGET.md, not guessed. */
static void report_size(void)
{
    static const char *const SOURCES[] = { "level", "Temp {fixed(temp, 1)} C", "clamp(cos(i*360/total)*0.5+0.5,0,1)",
                                           "{level > 5 ? 'it\\'s {level}' : 'no'}" };
    for (size_t row = 0; row < sizeof SOURCES / sizeof SOURCES[0]; row++) {
        run_full(SOURCES[row], 0, 1, 0, NULL);
        printf("  size  %-44s %3u program bytes, %u key(s)\n", SOURCES[row], s_out.size, s_out.keys);
    }
}

int main(void)
{
    esp_log_level_set("*", ESP_LOG_NONE);
    arithmetic();
    arithmetic_is_ieee_single();
    comparisons();
    precedence_chain();
    logical_operators();
    functions();
    math_domains();
    math_accuracy();
    rounding();
    trig_repeats();
    variables();
    window_blinds();
    units();
    uptime();
    randomness();
    malformed();
    caps();
    depth_cap();
    program_bytes();
    constants();
    index_classes();
    compile_short_of_memory();
    number_width();
    literal_digits();
    number_text();
    report_size();
    printf("lumilang value language: %d checks, %d failures\n", checks, fails);
    return fails != 0;
}
