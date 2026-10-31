/* @req UI-42
 *
 * lumilang/engine/lumilang_expr.inc's compiler and evaluator, asked directly:
 *
 *     python3 panel/test/test_lumilang_expr.py
 *
 * Names no `lv_*`/`LV_*` symbol (UI-20): lumiexpr_compile()/lumiexpr_eval() need
 * no document, state or LVGL object. Links lumilang.c only because
 * lumilang_expr.inc is one of its amalgamation parts; lumilang.c itself pulls in
 * lvmock/lvgl.h through lumilang_cc.py's include path.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "lumilang.h"
#include "lumilang_expr.h"
#include "lumilang_debug.h"
#include "lumilang_math.h"

static int fails, checks;

/* The allocator, wrapped (test_lumilang_expr.py links with --wrap): blocks live, and the n-th allocation from now refused. */
void *__real_malloc(size_t n);
void *__real_calloc(size_t n, size_t m);
void *__real_realloc(void *p, size_t n);
void __real_free(void *p);
static long s_blocks;
static int s_fail_in;
static bool refused_now(void) { return s_fail_in && !--s_fail_in; }
void *__wrap_malloc(size_t n)
{
    void *p = refused_now() ? NULL : __real_malloc(n);
    s_blocks += p != NULL;
    return p;
}
void *__wrap_calloc(size_t n, size_t m)
{
    void *p = refused_now() ? NULL : __real_calloc(n, m);
    s_blocks += p != NULL;
    return p;
}
void *__wrap_realloc(void *p, size_t n)
{
    void *q = refused_now() ? NULL : __real_realloc(p, n);
    s_blocks += q && !p;
    return q;
}
void __wrap_free(void *p)
{
    s_blocks -= p != NULL;
    __real_free(p);
}

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

static void ok_near(double got, double want, double tol, const char *what)
{
    checks++;
    if (got < want - tol || got > want + tol) {
        fails++;
        printf("  FAIL  %s (got %.6f, want %.6f +/- %.6f)\n", what, got, want, tol);
    }
}

/* No named bindings needed for most cases; this one supplies a tiny table
 * so the "named binding" and "unresolved name" paths both get exercised. */
#define FX_PI 3.14159265358979323846

typedef struct { const char *name; double value; } fixture_var_t;

#define Q16_HELD (70368744177664.0 - 1.0 / 65536)   /* 2^46 less a step: where a number is held */

/* `value` on the Q16 grid, as the evaluator reads a name: to nearest, ties to even. */
static double on_grid(double value) { return nearbyint(value * 65536.0) / 65536.0; }

static double lookup_fixture(void *user, const char *name, unsigned len, bool *found)
{
    const fixture_var_t *vars = (const fixture_var_t *) user;
    for (int i = 0; vars[i].name; i++) {
        if (strlen(vars[i].name) == len && !strncmp(vars[i].name, name, len)) {
            *found = true;
            return vars[i].value;
        }
    }
    *found = false;
    return 0.0;
}

/* mm_to_px() (lumilang_display.inc) is `static` - internal linkage, invisible
 * across the translation-unit boundary this test file has from lumilang.c,
 * even though both link into one binary. The same black-box shape
 * test_lumilang_algo.c's own header describes ("nothing is #included that
 * lumilang.c did not choose to publish"): rather than expose an internal
 * helper just for a test, restate its OWN documented rounding rule
 * ("rounded UP past a slack, so a stated floor is never under it",
 * lumilang_display.inc) and check the evaluator agrees with it. */
static int32_t expected_mm_to_px(double mm, int dpi)
{
    double px = mm * dpi / 25.4;
    int32_t down = (int32_t) px;
    return (px - down <= 0.05) ? down : down + 1;
}

/* The compile-or-explain preamble eval_str_tick() and report_alloc() (below)
 * both need - kept once rather than copy-pasted twice. */
static bool try_compile(const char *src, lumiexpr_t *out)
{
    lumiexpr_err_t err = lumiexpr_compile(src, strlen(src), out);
    if (err != LUMIEXPR_OK) {
        printf("  compile of \"%s\" failed unexpectedly: %s\n", src, lumiexpr_strerror(err));
        return false;
    }
    return true;
}

static double eval_str_tick(const char *src, int32_t i, int32_t total, uint32_t tick,
                            lumiexpr_lookup_fn lookup, void *user)
{
    lumiexpr_t e;
    if (!try_compile(src, &e)) {
        fails++;
        checks++;
        return 0.0;
    }
    double v = lumiexpr_eval(&e, i, total, tick, lookup, user);
    lumiexpr_free(&e);
    return v;
}

/* Every other test in this file has nothing to do with the render clock;
 * this wrapper keeps them all reading as they did before `tick` existed. */
static double eval_str(const char *src, int32_t i, int32_t total,
                       lumiexpr_lookup_fn lookup, void *user)
{
    return eval_str_tick(src, i, total, 0, lookup, user);
}

/* --------------------------------------------------------- arithmetic --- */

static void arithmetic(void)
{
    ok_near(eval_str("2 + 3 * 4", 0, 0, NULL, NULL), 14.0, 1e-9, "precedence: + binds looser than *");
    ok_near(eval_str("(2 + 3) * 4", 0, 0, NULL, NULL), 20.0, 1e-9, "parens override precedence");
    ok_near(eval_str("7 % 3", 0, 0, NULL, NULL), 1.0, 1e-9, "mod");
    ok_near(eval_str("-5 + 2", 0, 0, NULL, NULL), -3.0, 1e-9, "unary minus");
    ok_near(eval_str("10 / 4", 0, 0, NULL, NULL), 2.5, 1e-9, "division is real, not integer");
    ok_near(eval_str("10 / 0", 0, 0, NULL, NULL), 0.0, 1e-9, "division by zero is defined: 0.0, not a crash");
    ok_near(eval_str("10 % 0", 0, 0, NULL, NULL), 0.0, 1e-9, "modulo by zero is defined: 0.0");
}

/* ------------------------------------------------------- comparisons ---- */

static void comparisons(void)
{
    ok_near(eval_str("3 == 3", 0, 0, NULL, NULL), 1.0, 1e-9, "==");
    ok_near(eval_str("3 == 4", 0, 0, NULL, NULL), 0.0, 1e-9, "== false");
    ok_near(eval_str("3 != 4", 0, 0, NULL, NULL), 1.0, 1e-9, "!=");
    ok_near(eval_str("3 < 4", 0, 0, NULL, NULL), 1.0, 1e-9, "<");
    ok_near(eval_str("4 > 3", 0, 0, NULL, NULL), 1.0, 1e-9, ">");
    ok_near(eval_str("3 <= 3", 0, 0, NULL, NULL), 1.0, 1e-9, "<=");
    ok_near(eval_str("3 >= 4", 0, 0, NULL, NULL), 0.0, 1e-9, ">=");
}

/* The chain the brief names directly: mod -> comparison -> ternary. */
static void precedence_chain(void)
{
    for (int idx = 0; idx < 10; idx++) {
        double want = (idx % 5 == 0) ? 100.0 : 1.0;
        double got = eval_str("i % 5 == 0 ? 100 : 1", idx, 0, NULL, NULL);
        char what[64];
        snprintf(what, sizeof(what), "i%%5==0?100:1 at i=%d", idx);
        ok_near(got, want, 1e-9, what);
    }
    /* Right-associativity: a?b:c?d:e groups as a?b:(c?d:e). */
    ok_near(eval_str("0 ? 1 : 0 ? 2 : 3", 0, 0, NULL, NULL), 3.0, 1e-9,
           "nested ternary is right-associative");
    ok_near(eval_str("1 ? (0 ? 2 : 3) : 4", 0, 0, NULL, NULL), 3.0, 1e-9,
           "explicit grouping of the false-branch ternary");
}

/* `||` and `&&` give the operand that decides, JavaScript's way; both sides always run. @req UI-133 */
static void logical_operators(void)
{
    static const struct { const char *src; double want; } golden[] = {
        { "5 || 7", 5 }, { "0 || 7", 7 }, { "0 || 0", 0 }, { "-3 || 7", -3 }, { "0.5 || 7", 0.5 },
        { "5 && 7", 7 }, { "0 && 7", 0 }, { "5 && 0", 0 }, { "0 && 0", 0 },
        { "1 == 1 || 1 == 2", 1 }, { "1 == 2 || 2 == 2", 1 }, { "1 == 2 || 2 == 3", 0 },
        { "1 < 2 && 2 < 3", 1 }, { "1 < 2 && 3 < 2", 0 },
        { "0 || 0 || 9", 9 }, { "4 || 0 || 9", 4 }, { "2 && 3 && 4", 4 }, { "2 && 0 && 4", 0 },
        { "0 || 2 && 3", 3 }, { "5 || 2 && 3", 5 }, { "0 && 2 || 3", 3 }, { "2 && 3 || 4", 3 },
        { "1 + 1 || 9", 2 }, { "0 + 0 || 2 * 3", 6 }, { "10 % 5 || 4", 4 },
        { "1 < 2 == 1 || 7", 1 }, { "0 == 1 || 7", 7 },
        { "1 ? 0 || 4 : 9", 4 }, { "0 || 0 ? 1 : 2", 2 }, { "0 || 3 ? 1 : 2", 1 }, { "1 ? 2 : 0 || 5", 2 }, { "0 ? 2 : 0 || 5", 5 },
        { "max(0 || 2, 1)", 2 }, { "-0 || 8", 8 }, { "-(0 || 3)", -3 },
    };
    for (size_t case_index = 0; case_index < sizeof golden / sizeof golden[0]; case_index++)
        ok_near(eval_str(golden[case_index].src, 0, 0, NULL, NULL), golden[case_index].want, 0, golden[case_index].src);
    fixture_var_t keys[] = { { "level", 0 }, { "set", 30 }, { "huge", 1e308 }, { NULL, 0 } };
    ok_near(eval_str("level || 50", 0, 0, lookup_fixture, keys), 50, 0, "a key reading 0 takes the fallback");
    ok_near(eval_str("absent || 50", 0, 0, lookup_fixture, keys), 50, 0, "a name the lookup cannot find reads 0 and takes the fallback");
    ok_near(eval_str("set || 50", 0, 0, lookup_fixture, keys), 30, 0, "a key with a reading keeps it");
    ok_near(eval_str("absent && set", 0, 0, lookup_fixture, keys), 0, 0, "a name the lookup cannot find reads 0 and stops an and");
    ok_near(eval_str("huge * 10 || 7", 0, 0, lookup_fixture, keys), 70368744177664.0, 1e-4, "a number past 2^46 is held there, and true");
    ok(!signbit(eval_str("0 || 0", 0, 0, NULL, NULL)), "0 || 0 is +0");
    ok(signbit(eval_str("-0 && 4", 0, 0, NULL, NULL)) == signbit(eval_str("-0 ? 4 : -0", 0, 0, NULL, NULL)), "a -0 that stops an and stays -0, as a ternary leaves it");
    lumiexpr_t compiled;
    ok(lumiexpr_compile("a || b || c", 11, &compiled) == LUMIEXPR_OK && compiled.n_instr == 5, "a || b || c is three reads and two operators");
    lumiexpr_free(&compiled);
    ok(lumiexpr_compile("a == 1 || b", 11, &compiled) == LUMIEXPR_OK && compiled.n_instr == 5, "a == 1 || b: the comparison binds first");
    lumiexpr_free(&compiled);
    static const char *const refused[] = { "1 |", "1 | 2", "1 & 2", "|| 1", "1 ||", "1 && ", "1 ||| 2", "1 ?? 2", "!1" };
    for (size_t case_index = 0; case_index < sizeof refused / sizeof refused[0]; case_index++)
        ok(lumiexpr_compile(refused[case_index], strlen(refused[case_index]), &compiled) == LUMIEXPR_E_SYNTAX, refused[case_index]);
}

/* ------------------------------------------------------------ functions - */

static void functions(void)
{
    ok_near(eval_str("cos(0)", 0, 0, NULL, NULL), 1.0, 1e-6, "cos(0 deg) == 1");
    ok_near(eval_str("sin(90)", 0, 0, NULL, NULL), 1.0, 1e-6, "sin(90 deg) == 1 - degrees, not radians");
    ok_near(eval_str("cos(180)", 0, 0, NULL, NULL), -1.0, 1e-6, "cos(180 deg) == -1");
    ok_near(eval_str("min(3, 7)", 0, 0, NULL, NULL), 3.0, 1e-9, "min");
    ok_near(eval_str("max(3, 7)", 0, 0, NULL, NULL), 7.0, 1e-9, "max");
    ok_near(eval_str("clamp(5, 0, 10)", 0, 0, NULL, NULL), 5.0, 1e-9, "clamp inside range");
    ok_near(eval_str("clamp(-5, 0, 10)", 0, 0, NULL, NULL), 0.0, 1e-9, "clamp below range");
    ok_near(eval_str("clamp(50, 0, 10)", 0, 0, NULL, NULL), 10.0, 1e-9, "clamp above range");
    ok_near(eval_str("clamp(5, 10, 0)", 0, 0, NULL, NULL), 0.0, 1e-9,
           "clamp with lo > hi: defined as hi (clamp-to-lo then clamp-to-hi lands there)");
    ok_near(eval_str("floor(2.7)", 0, 0, NULL, NULL), 2.0, 1e-9, "floor");
    ok_near(eval_str("ceil(2.1)", 0, 0, NULL, NULL), 3.0, 1e-9, "ceil");
    ok_near(eval_str("round(2.5)", 0, 0, NULL, NULL), 3.0, 1e-9, "round half up");
    ok_near(eval_str("round(2.4)", 0, 0, NULL, NULL), 2.0, 1e-9, "round down");
    ok_near(eval_str("floor(-2.7)", 0, 0, NULL, NULL), -3.0, 1e-9, "floor of a negative goes down");
    ok_near(eval_str("ceil(-2.1)", 0, 0, NULL, NULL), -2.0, 1e-9, "ceil of a negative goes up");
    ok_near(eval_str("round(-2.5)", 0, 0, NULL, NULL), -2.0, 1e-9, "round half up, below zero too");
    ok_near(eval_str("round(-2.6)", 0, 0, NULL, NULL), -3.0, 1e-9, "round of a negative to the nearest");
    ok_near(eval_str("abs(-3)", 0, 0, NULL, NULL), 3.0, 1e-9, "abs negative");
    ok_near(eval_str("abs(3)", 0, 0, NULL, NULL), 3.0, 1e-9, "abs positive");
    ok_near(eval_str("pow(2, 10)", 0, 0, NULL, NULL), 1024.0, 1e-6, "pow");
}

/* The functions added for bearings and remaps, each with its domain edge: out of a function's domain the result
 * is a stated finite number, never NaN or infinity reaching layout. lumiexpr.js's test_lumiexpr_funcs.mjs compiles the
 * same strings. @req UI-42 */
static void math_functions(void)
{
    /* Within the fast math's own bounds (fast_math_error()); through atan2, sin and cos's add up. */
    static const struct { const char *src; double want, tol; } near[] = {
        { "atan2(1, 1)", 45, 1e-5 }, { "atan2(sin(30), cos(30))", 30, 1e-4 }, { "sin(1073741824)", 0.8987940463, 5.1e-5 },
    };
    for (size_t k = 0; k < sizeof near / sizeof near[0]; k++)
        ok_near(eval_str(near[k].src, 0, 0, NULL, NULL), near[k].want, near[k].tol, near[k].src);
    static const struct { const char *src; double want; } golden[] = {
        { "atan2(1, 0)", 90 }, { "atan2(0, -1)", 180 }, { "atan2(-0, -1)", 180 },
        { "atan2(-1, 0)", -90 }, { "atan2(0, 0)", 0 }, { "atan2(-0, -0)", 0 },
        { "cos(60)", 0.5 }, { "sin(-90)", -1 }, { "cos(90)", 0 }, { "tan(90)", 0 }, { "tan(45)", 1 },
        { "asin(1)", 90 }, { "asin(-1)", -90 }, { "acos(-1)", 180 }, { "acos(1)", 0 }, { "asin(0)", 0 },
        { "asin(2)", 0 }, { "acos(-2)", 0 },
        { "hypot(3, 4)", 5 }, { "hypot(-3, 0)", 3 },
        { "sqrt(16)", 4 }, { "sqrt(0)", 0 }, { "sqrt(-4)", 0 },
        { "sign(-2.5)", -1 }, { "sign(0)", 0 }, { "sign(-0)", 0 }, { "sign(7)", 1 },
        { "wrap(370, 360)", 10 }, { "wrap(-30, 360)", 330 }, { "wrap(-360, 360)", 0 }, { "wrap(2.5, 1)", 0.5 },
        { "wrap(5, 0)", 0 }, { "wrap(5, -3)", 0 },
        { "map(5, 0, 10, 100, 200)", 150 }, { "map(15, 0, 10, 100, 200)", 250 }, { "map(5, 10, 0, 0, 1)", 0.5 },
        { "map(5, 3, 3, 7, 9)", 7 },
        { "log10(1000)", 3 }, { "log10(1)", 0 }, { "log10(0)", 0 }, { "log10(-1)", 0 },
        { "pow(-2, 2)", 4 }, { "pow(-2, 3)", -8 }, { "pow(4, 0.5)", 2 }, { "pow(0, 0)", 1 },
        { "pow(-8, 1/3)", 0 }, { "pow(0, -1)", 0 }, { "pow(0, -1) > 5", 0 }, { "pow(10, -400)", 0 },
        { "pow(10, 400)", Q16_HELD }, { "-pow(10, 400)", -Q16_HELD }, { "pow(-10, 401)", -Q16_HELD },
        { "pow(10, 300) * pow(10, 300)", Q16_HELD }, { "pow(2, 45.5) * 2", Q16_HELD },
    };
    for (size_t k = 0; k < sizeof golden / sizeof golden[0]; k++) {
        double got = eval_str(golden[k].src, 0, 0, NULL, NULL);
        ok(isfinite(got), golden[k].src);
        ok_near(got, golden[k].want, 1e-9, golden[k].src);
    }
    ok(!signbit(eval_str("atan2(-0, -1)", 0, 0, NULL, NULL)), "the half-turn is +180, never -180");
    /* A number past 2^46 is held there and counted, never wrapped: a state value, a product, a sum. */
    fixture_var_t huge[] = { { "big", 1e308 }, { "nan", NAN }, { "minus", -INFINITY }, { NULL, 0 } };
    unsigned held = lumilang_guard().numbers_held;
    ok_near(eval_str("big", 0, 0, lookup_fixture, huge), Q16_HELD, 0.0, "a name past 2^46 is held at 2^46");
    ok_near(eval_str("minus * 2", 0, 0, lookup_fixture, huge), -Q16_HELD, 0.0, "and -infinity at -2^46");
    ok_near(eval_str("nan + 1", 0, 0, lookup_fixture, huge), 1.0, 0.0, "a NaN state value reads as 0");
    ok_near(eval_str("big * 10 > 5", 0, 0, lookup_fixture, huge), 1.0, 0.0, "a held number still compares");
    ok_near(eval_str("70000000000000 + 70000000000000", 0, 0, NULL, NULL), Q16_HELD, 0.0, "a sum is held, never wrapped");
    ok(lumilang_guard().numbers_held >= held + 5, "each hold is counted in lumilang_guard().numbers_held");
    held = lumilang_guard().numbers_held;
    ok_near(eval_str("99999999999999999999", 0, 0, NULL, NULL), Q16_HELD, 0.0, "a literal past 2^46 is held at 2^46");
    ok_near(eval_str("-99999999999999999999", 0, 0, NULL, NULL), -Q16_HELD, 0.0, "and its negative at -2^46");
    ok_near(eval_str("70368744177663", 0, 0, NULL, NULL), 70368744177663.0, 0.0, "2^46 - 1 is not held");
    ok(lumilang_guard().numbers_held == held + 2, "a held literal is counted once, a literal inside the range not at all");
}

/* The worst error of `src` against `exact` over `n` inputs `in(k)` bound to `x` and `y`; relative where `rel`. */
typedef struct { double x, y; } xy_t;
static double s_fx_x, s_fx_y;

static double fx_lookup(void *user, const char *name, unsigned len, bool *found)
{
    (void) user;
    *found = len == 1 && (*name == 'x' || *name == 'y');
    return *name == 'x' ? s_fx_x : s_fx_y;
}

static double worst(const char *src, double (*exact)(double, double), xy_t (*in)(int), int n, bool rel)
{
    lumiexpr_t e;
    if (!try_compile(src, &e)) return INFINITY;
    double w = 0;
    for (int k = 0; k < n; k++) {
        xy_t v = in(k);
        s_fx_x = v.x;
        s_fx_y = v.y;
        /* The evaluator reads a name onto the Q16 grid: the exact value is of that input, less the result's own
         * rounding to the grid (half a step). */
        double want = exact(on_grid(v.x), on_grid(v.y)), got = lumiexpr_eval(&e, 0, 0, 0, fx_lookup, NULL);
        double off = fabs(got - want) - 0.5 / 65536;
        double err = (off > 0 ? off : 0) / (rel && want != 0 ? fabs(want) : 1.0);
        if (!isfinite(got)) err = INFINITY;
        if (err > w) w = err;
    }
    lumiexpr_free(&e);
    return w;
}

static double ex_sin(double x, double y) { (void) y; return sin(x * (FX_PI / 180.0)); }
static double ex_cos(double x, double y) { (void) y; return cos(x * (FX_PI / 180.0)); }
static double ex_atan2(double x, double y) { return atan2(y + 0.0, x) * (180.0 / FX_PI); }
static double ex_sqrt(double x, double y) { (void) y; return sqrt(x); }
static double ex_hypot(double x, double y) { return hypot(x, y); }
static double ex_tan(double x, double y) { (void) y; return tan(x * (FX_PI / 180.0)); }
static double ex_asin(double x, double y) { (void) y; return asin(x) * (180.0 / FX_PI); }
static double ex_acos(double x, double y) { (void) y; return acos(x) * (180.0 / FX_PI); }
static xy_t in_tan(int k) { return (xy_t) { -80.0 + k * 0.0016, 0 }; }
static xy_t in_unit(int k) { return (xy_t) { -1.0 + k * 2e-5, 0 }; }
static xy_t in_deg(int k) { return (xy_t) { -1080.0 + k * 0.0173, 0 }; }                          /* 3 turns, both ways */
static xy_t in_dir(int k) { double a = k * 0.0119 * (FX_PI / 180.0); return (xy_t) { cos(a) * (1 + k % 997), sin(a) * (1 + k % 997) }; }
static xy_t in_pos(int k) { return (xy_t) { pow(10.0, -4.0 + k * 1.3e-4), pow(10.0, 3.0 - k * 1e-4) }; }   /* 1e-4 .. 1e9 */
static double ex_log10(double x, double y) { (void) y; return log10(x); }
static double ex_pow(double x, double y) { return pow(x, y); }
static xy_t in_pow(int k) { return (xy_t) { 0.05 + k * 1e-4, -3.0 + (k % 613) * 0.0123 }; }

/* @req UI-42: beyond the Q16 result's own half step, sin and cos within 5.1e-5 of the exact value, atan2, asin and
 * acos within 2e-5 degrees, tan within 5e-4 short of 80 degrees, sqrt and hypot within 1e-9 relative, log10 within
 * 1e-7 and pow within 1e-6 relative, against libm at the same Q16 input; the worst error is printed. */
/* lumilang_round_float() is lroundf on a stride over every float below 2^31, every half to 2^23 and either side of
 * each, and the ones a naive (int) (v + 0.5f) gets wrong. */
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
    ok(lumilang_round_float(0.49999997f) == 0 && lumilang_round_float(-0.49999997f) == 0 && lumilang_round_float(2.5f) == 3
       && lumilang_round_float(-2.5f) == -3 && lumilang_round_float(8388609.0f) == 8388609, "halves away from zero, never up");
}

static void fast_math_error(void)
{
    static const struct { const char *src; double (*exact)(double, double); xy_t (*in)(int); bool rel; double bound; } rows[] = {
        { "sin(x)", ex_sin, in_deg, false, 5.1e-5 }, { "cos(x)", ex_cos, in_deg, false, 5.1e-5 },
        { "atan2(y, x)", ex_atan2, in_dir, false, 2e-5 }, { "sqrt(x)", ex_sqrt, in_pos, true, 1e-9 },
        { "hypot(x, y)", ex_hypot, in_pos, true, 1e-9 }, { "log10(x)", ex_log10, in_pos, false, 1e-7 },
        { "pow(x, y)", ex_pow, in_pow, true, 1e-6 },
        { "tan(x)", ex_tan, in_tan, false, 5e-4 }, { "asin(x)", ex_asin, in_unit, false, 2e-5 },
        { "acos(x)", ex_acos, in_unit, false, 2e-5 },
    };
    int off = 0;   /* a whole degree reads its table entry exactly: round(sin * 32768), as LVGL's lv_trigo_sin() */
    for (int d = -720; d <= 720; d++) {
        s_fx_x = d;
        double got = eval_str("sin(x)", 0, 0, fx_lookup, NULL), want = round(sin(d * (FX_PI / 180.0)) * 32768.0) / 32768.0;
        off += got != want;
    }
    ok(!off, "sin of a whole degree is round(sin * 32768) / 32768, LVGL's table");
    for (size_t k = 0; k < sizeof rows / sizeof rows[0]; k++) {
        double w = worst(rows[k].src, rows[k].exact, rows[k].in, 100000, rows[k].rel);
        printf("  %-12s worst error %.3g%s, bound %.3g\n", rows[k].src, w, rows[k].rel ? " (relative)" : "", rows[k].bound);
        ok(w <= rows[k].bound, rows[k].src);
    }
}

/* @req UI-42: sin and cos of an operand are its bits on every evaluation, whatever came between: 2,000 angles that
 * repeat, each within the bound. */
static void trig_repeats(void)
{
    lumiexpr_t s, c;
    double first[2][720];
    int wrong = 0;
    if (!try_compile("sin(x)", &s) || !try_compile("cos(x)", &c)) { ok(0, "sin(x), cos(x) compile"); return; }
    for (int k = 0; k < 2000; k++) {
        int d = k * 37 % 720;
        s_fx_x = d / 2.0 - 180;
        double sv = lumiexpr_eval(&s, 0, 0, 0, fx_lookup, NULL), cv = lumiexpr_eval(&c, 0, 0, 0, fx_lookup, NULL);
        if (k < 720) first[0][d] = sv, first[1][d] = cv;
        else wrong += memcmp(&sv, &first[0][d], sizeof sv) || memcmp(&cv, &first[1][d], sizeof cv);
        wrong += fabs(sv - ex_sin(s_fx_x, 0)) > 5.9e-5 || fabs(cv - ex_cos(s_fx_x, 0)) > 5.9e-5;
    }
    ok(!wrong, "a sin or cos is the bits computed for its own operand, every time");
    lumiexpr_free(&s);
    lumiexpr_free(&c);
}

/* ------------------------------------------------------------ variables - */

static void variables(void)
{
    ok_near(eval_str("i", 3, 8, NULL, NULL), 3.0, 1e-9, "i binds the loop index");
    ok_near(eval_str("total", 3, 8, NULL, NULL), 8.0, 1e-9, "total binds the loop count");
    ok_near(eval_str("i / total", 3, 8, NULL, NULL), 3.0 / 8.0, 1e-9, "i and total together");

    fixture_var_t vars[] = { { "gap", 4.5 }, { NULL, 0 } };
    ok_near(eval_str("gap * 2", 0, 0, lookup_fixture, vars), 9.0, 1e-9,
           "a named binding resolves through the lookup callback");
    ok_near(eval_str("nope + 1", 0, 0, lookup_fixture, vars), 1.0, 1e-9,
           "an unresolved name defaults to 0.0, the same shape bound()'s absent case has");
}

/* ---------------------------------------------- window-blinds' h-expr --- */

/* lumilang/examples/window-blinds/blind_state.py's top_expr(): the real
 * caller UI-47's `repeat` and UI-41's expr-bound `h` were both built for
 * (issue #787), run through the ACTUAL compiler/evaluator rather than
 * trusted from the node-count arithmetic in blind_state.py's docstring.
 * Expected edges are blind_state.edges_reference()'s own numbers (the same
 * formula, rounded per edge) at a spread of (pos, tilt) - ungathered,
 * gathered, squeezed and at the 10% floor; tol 1.0 covers that rounding. */
static void window_blinds_expr(void)
{
    static const char *src =
        "max(max(0, i*4+(max(edge0+9*pitch, 10)-100)*26/90), edge0+i*pitch)";

    lumiexpr_t e;
    if (!try_compile(src, &e)) {
        fails++; checks++;
        return;
    }
    ok((int) e.n_instr <= LUMIEXPR_MAX_INSTR,
      "window-blinds' h-expr compiles within LUMIEXPR_MAX_INSTR");
    ok((int) e.n_instr == 25, "window-blinds' h-expr is 25 instructions "
      "(re-check lumiexpr.js's exprNodeCount() if this moves)");
    lumiexpr_free(&e);

    /* (pos, tilt) -> (edge0, pitch), blind_state.derived()'s own numbers;
     * edges are edges_reference()'s y(i) at i = 0, 3, 8 - a spread across
     * the 9-slat range, not every index. Re-derived, not retyped. */
    static const int checked_i[] = { 0, 3, 8 };
    static const struct {
        double edge0, pitch;
        int edges[3];            /* one per checked_i[], same order */
    } cases[] = {
        { -18.480775, 10.942308, { 0, 14, 69 } },    /* pos=20 tilt=10 */
        { -46.602540,  9.622504, { 0,  0, 30 } },    /* pos=60 tilt=30 */
        { -78.480775, 10.942308, { 0,  0,  9 } },    /* pos=80: squeezed */
        { -65.710678,  7.856742, { 0,  0,  6 } },    /* pos=95 tilt=45: floor */
        { 100.0,       0.0,      { 100, 100, 100 } }, /* pos=0 tilt=90 */
    };

    for (size_t c = 0; c < sizeof(cases) / sizeof(cases[0]); c++) {
        fixture_var_t vars[] = { { "edge0", cases[c].edge0 },
                                 { "pitch", cases[c].pitch }, { NULL, 0 } };
        for (size_t k = 0; k < sizeof(checked_i) / sizeof(checked_i[0]); k++) {
            int i = checked_i[k];
            char what[96];
            snprintf(what, sizeof(what),
                    "window-blinds h-expr at edge0=%.3f pitch=%.3f i=%d",
                    cases[c].edge0, cases[c].pitch, i);
            ok_near(eval_str(src, i, 9, lookup_fixture, vars),
                   (double) cases[c].edges[k], 1.0, what);
        }
    }
}

/* ------------------------------------------------------- unit literals -- */

static void units(void)
{
    lumilang_set_dpi(150);
    int32_t want_5mm = expected_mm_to_px(5.0, lumilang_dpi());
    ok_near(eval_str("5mm", 0, 0, NULL, NULL), (double) want_5mm, 1e-9,
           "an mm literal resolves through lumilang.c's own mm_to_px()");
    ok_near(eval_str("10mm", 0, 0, NULL, NULL), 60.0, 1e-9,
           "10 mm at 150 dpi is 59.06 px, a hair over a whole pixel, which rounds up past the slack");

    lumilang_set_dpi(320);
    int32_t want_5mm_hidpi = expected_mm_to_px(5.0, lumilang_dpi());
    ok(want_5mm_hidpi != want_5mm, "sanity: mm_to_px actually depends on dpi in this fixture");
    ok_near(eval_str("5mm", 0, 0, NULL, NULL), (double) want_5mm_hidpi, 1e-9,
           "mm resolves at EVAL time against the CURRENT dpi, not baked in at compile time");
    lumilang_set_dpi(150);

    ok_near(eval_str("50%", 0, 0, NULL, NULL), 0.5, 1e-9,
           "a percent literal is a plain fraction (n/100), not resolved against any box");
    ok_near(eval_str("100%", 0, 0, NULL, NULL), 1.0, 1e-9, "100%% == 1.0");

    /* The adjacency rule: "50 % 3" (space before %) is the mod operator, not
     * a percent literal on 50 followed by a syntax error on "3". */
    ok_near(eval_str("50 % 3", 0, 0, NULL, NULL), 2.0, 1e-9,
           "a space before %% makes it the mod operator, not a percent literal");

    /* A ternary whose two branches carry different units - both compile and
     * evaluate; this project's stance on unifying them is a schema-
     * integration question, not this file's (lumilang_expr.h says so). */
    double five_mm_px = (double) expected_mm_to_px(5.0, lumilang_dpi());
    ok_near(eval_str("1 ? 5mm : 50%", 0, 0, NULL, NULL), five_mm_px, 1e-9,
           "ternary: mm branch taken resolves to pixels");
    ok_near(eval_str("0 ? 5mm : 50%", 0, 0, NULL, NULL), 0.5, 1e-9,
           "ternary: percent branch taken resolves to a fraction - the two are not unified");
}

/* ------------------------------------------------------------ tick() ---- */

/* Every name reads 99: a clock that went through the lookup would show it. */
static double always_99(void *user, const char *name, unsigned len, bool *found)
{
    (void) user; (void) name; (void) len;
    *found = true;
    return 99.0;
}

/* `tick` is exactly `lv_tick_get()` (lumilang.c) - a uint32_t, wrapping to 0
 * after about 49.7 days. lumilang_expr.h's own note names the hazard: feeding
 * it raw into a periodic function crosses a discontinuity at the wrap.
 * This is the worked example that note promises - issue #774's tank gauge
 * (`level - amplitude*sin(tick/period + i*spread)`) is the real future
 * caller this guards. */
static void tick_binding(void)
{
    ok_near(eval_str_tick("tick", 0, 0, 12345, NULL, NULL), 12345.0, 1e-9,
           "tick binds the render clock");
    ok_near(eval_str_tick("tick", 0, 0, 0, NULL, NULL), 0.0, 1e-9, "tick at zero");
    /* `g.uptime` is the same clock, read per frame and never through a lookup; `tick` stays its alias. @req UI-89 */
    lumiexpr_t up;
    ok(try_compile("g.uptime % 1000 + tick", &up) && up.uses_tick && up.n_names == 0,
       "g.uptime and tick mark the expression per-frame and add no named binding");
    ok_near(lumiexpr_eval(&up, 0, 0, 4294967295u, always_99, NULL), 295.0 + 4294967295.0, 1e-3,
            "g.uptime reads the uint32 clock and never asks the lookup");
    lumiexpr_free(&up);
    ok_near(eval_str_tick("g.uptimes + g.uptime", 0, 0, 5, always_99, NULL), 104.0, 1e-9,
            "only the whole name g.uptime is the clock; g.uptimes is a named binding");
    /* Exact double conversion of UINT32_MAX - the wrap boundary itself,
     * confirming no precision is lost right up to it. */
    ok_near(eval_str_tick("tick", 0, 0, 4294967295u, NULL, NULL), 4294967295.0, 1e-9,
           "tick converts a uint32_t to double with no rounding, even at UINT32_MAX");

    /* THE HAZARD: raw tick fed straight into a periodic function has no
     * bound, so `sin(tick / period * 360)`'s ARGUMENT one ms before the
     * wrap and one ms after it differs by about 1.43 million periods -
     * arithmetically continuous, but a `sin`/`cos` caller has no way to
     * reason about "where in the cycle" that argument even is. */
    double raw_arg_before_wrap = 4294967295.0 / 3000.0 * 360.0;
    double raw_arg_after_wrap  = 0.0 / 3000.0 * 360.0;
    ok(raw_arg_before_wrap - raw_arg_after_wrap > 1e6,
      "unbounded raw tick divided by a period grows without bound across the wrap");

    /* THE FIX, matching lumilang_style.inc's own convention exactly (reduce
     * with `%` BEFORE any periodic math - `ld->flow_phase_ms = loop_ms ?
     * phase % loop_ms : 0`): every ordinary frame's argument to `sin` stays
     * inside one period, which is the property a periodic expression
     * actually needs - not continuity across the counter's own wrap
     * instant, which nothing can manufacture, but a BOUNDED, well-defined
     * phase on every other frame. */
    double reduced_before_wrap = eval_str_tick("(tick % 3000) / 3000 * 360", 0, 0, 4294967295u, NULL, NULL);
    double reduced_after_wrap  = eval_str_tick("(tick % 3000) / 3000 * 360", 0, 0, 0, NULL, NULL);
    ok(reduced_before_wrap >= 0.0 && reduced_before_wrap < 360.0,
      "tick %% period keeps a periodic expression's own argument bounded to one period");
    ok(reduced_after_wrap >= 0.0 && reduced_after_wrap < 360.0,
      "...on both sides of the wrap, not just before it");
    ok_near(eval_str_tick("sin((tick % 3000) / 3000 * 360)", 0, 0, 0, NULL, NULL), 0.0, 1e-6,
           "the reduced form is well-defined right at the wrap instant too");
}

/* -------------------------------------------- g.uptime in Q16 --------- */

/* g.uptime is an integer on the grid: `%`, floor of a division and a comparison stay exact at any uptime; a fraction
 * literal is its Q16 value, so a product runs at that rate (0.09 is 5898 / 65536). @req UI-89 */
static void uptime_q16(void)
{
    static const uint32_t ticks[] = { 0, 123456, 90061000u, 2147483648u, 4294967295u };
    for (size_t k = 0; k < sizeof ticks / sizeof *ticks; k++) {
        double t = ticks[k];
        ok(eval_str_tick("g.uptime % 3000", 0, 0, ticks[k], NULL, NULL) == fmod(t, 3000), "g.uptime % 3000 is exact");
        ok(eval_str_tick("floor(g.uptime / 150)", 0, 0, ticks[k], NULL, NULL) == floor(t / 150), "floor(g.uptime / 150) too");
        ok(eval_str_tick("g.uptime * 0.09", 0, 0, ticks[k], NULL, NULL) == t * 5898 / 65536, "g.uptime * 0.09 at 0.09's step");
        ok(eval_str_tick("g.uptime / 1000 * 360", 0, 0, ticks[k], NULL, NULL) == on_grid(t / 1000) * 360,
           "dividing by a whole number first rounds once, at any uptime");
    }
    fixture_var_t x11090[] = { { "x", 11090.0 }, { NULL, 0 } };
    ok(eval_str_tick("wrap(g.uptime * 0.09 - x, 360) < 30", 0, 0, 123456, lookup_fixture, x11090) == 1.0,
       "a wrapped phase compares");
}

/* -------------------------------------------------------- rand() -------- */

static void randomness(void)
{
    double a = eval_str("rand(42)", 0, 0, NULL, NULL);
    double b = eval_str("rand(42)", 0, 0, NULL, NULL);
    ok(a == b, "rand(seed) is deterministic: repeated evaluation, same seed, same output");

    /* A FRESH compile of the same source, not a reused lumiexpr_t - proves the
     * determinism is in the seed alone, not any hidden state in the
     * compiled value or a static counter in the evaluator. */
    lumiexpr_t e1, e2;
    lumiexpr_compile("rand(7)", 7, &e1);
    lumiexpr_compile("rand(7)", 7, &e2);
    double c = lumiexpr_eval(&e1, 0, 0, 0, NULL, NULL);
    double d = lumiexpr_eval(&e2, 0, 0, 0, NULL, NULL);
    ok(c == d, "rand(seed) is deterministic across a fresh compile of the same source");
    lumiexpr_free(&e1);
    lumiexpr_free(&e2);

    double x = eval_str("rand(1)", 0, 0, NULL, NULL);
    double y = eval_str("rand(2)", 0, 0, NULL, NULL);
    ok(x != y, "different seeds usually hash to different outputs");
    ok(x == 26761.0 / 65536 && y == 53523.0 / 65536 && eval_str("rand(0)", 0, 0, NULL, NULL) == 0.0
       && eval_str("rand(42)", 0, 0, NULL, NULL) == 5927.0 / 65536, "rand(0), (1), (2) and (42) are these steps of 2^-16, the same on every chip");
    ok(x >= 0.0 && x < 1.0, "rand() stays in [0, 1)");
    ok(y >= 0.0 && y < 1.0, "rand() stays in [0, 1)");

    /* A seed far outside int64_t/uint32_t range (no exponent literal in
     * this grammar, so built by multiplication - about 1e35) must not
     * crash or invoke undefined behaviour on the double-to-integer cast;
     * lumiexpr_rand01() reduces with fmod() first for exactly this. */
    double huge = eval_str("rand(999999999 * 999999999 * 999999999 * 999999999)",
                          0, 0, NULL, NULL);
    ok(huge >= 0.0 && huge < 1.0, "rand() with a huge seed stays in [0, 1), no UB");
    double neg_huge = eval_str("rand(-999999999 * 999999999 * 999999999 * 999999999)",
                               0, 0, NULL, NULL);
    ok(neg_huge >= 0.0 && neg_huge < 1.0, "rand() with a huge negative seed stays in [0, 1)");

    /* i itself is a legitimate seed - the loop-index use case from the
     * brief. Confirm the spread isn't degenerate (e.g. all zero) over a
     * small run, without asserting a specific distribution shape. */
    double seen_low = 0, seen_high = 0;
    for (int k = 0; k < 20; k++) {
        double v = eval_str("rand(i)", k, 20, NULL, NULL);
        if (v < 0.5) seen_low++; else seen_high++;
    }
    ok(seen_low > 0 && seen_high > 0, "rand(i) over 20 indices lands on both sides of 0.5");
    ok(eval_str("rand(2.75)", 0, 0, NULL, NULL) == eval_str("rand(2)", 0, 0, NULL, NULL)
       && eval_str("rand(-0.5)", 0, 0, NULL, NULL) == eval_str("rand(-1)", 0, 0, NULL, NULL), "rand() hashes the seed's floor");
}

/* ------------------------------------------------------- malformed input */

static void malformed(void)
{
    lumiexpr_t e;
    ok(lumiexpr_compile("", 0, &e) == LUMIEXPR_E_EMPTY, "empty source is refused, named EMPTY");
    ok(lumiexpr_compile("1 +", 3, &e) == LUMIEXPR_E_SYNTAX, "trailing operator is refused, named SYNTAX");
    ok(lumiexpr_compile("(1 + 2", 6, &e) == LUMIEXPR_E_SYNTAX, "unbalanced paren is refused");
    ok(lumiexpr_compile("1 + 2)", 6, &e) == LUMIEXPR_E_SYNTAX, "trailing garbage is refused");
    ok(lumiexpr_compile("1 ? 2", 5, &e) == LUMIEXPR_E_SYNTAX, "ternary missing ':' is refused");
    ok(lumiexpr_compile("min(1)", 6, &e) == LUMIEXPR_E_SYNTAX, "wrong arity is refused");
    ok(lumiexpr_compile("min(1,2,3)", 10, &e) == LUMIEXPR_E_SYNTAX, "wrong arity (too many) is refused");
    ok(lumiexpr_compile("nope(1)", 7, &e) == LUMIEXPR_E_SYNTAX, "an unknown function name is refused");
    ok(lumiexpr_compile("5cm", 3, &e) == LUMIEXPR_E_SYNTAX, "an unknown unit suffix is refused");
    ok(lumiexpr_compile("5px", 3, &e) == LUMIEXPR_E_SYNTAX,
      "px is refused, not silently accepted - this schema has no px suffix");
    ok(lumiexpr_compile("@", 1, &e) == LUMIEXPR_E_SYNTAX, "an unrecognised character is refused");
    ok(!e.valid, "a refused compile leaves lumiexpr_t.valid == false");
    ok(lumiexpr_eval(&e, 0, 0, 0, NULL, NULL) == 0.0, "evaluating an invalid lumiexpr_t is defined as 0.0, not a crash");
}

/* --------------------------------------------------------- the cap ------ */

/* "n0+n1+...+n(count-1)" - cap_enforcement()'s own fixture, a function so
 * "one more than the cap" and "exactly the cap" build from the identical
 * shape rather than two near-copies of the same loop. */
static void n_names_sum(char *buf, size_t buf_len, int count)
{
    int n = 0;
    for (int k = 0; k < count; k++)
        n += snprintf(buf + n, buf_len - (size_t) n, k == 0 ? "n%d" : "+n%d", k);
}

static void cap_enforcement(void)
{
    lumiexpr_t e;
    /* A single flat sum with LUMIEXPR_MAX_INSTR+2 numeric terms needs
     * (terms) + (terms-1) instructions - comfortably over the cap. */
    char src[512];
    int n = 0, terms = LUMIEXPR_MAX_INSTR + 4;
    n += snprintf(src + n, sizeof(src) - n, "1");
    for (int k = 1; k < terms; k++) n += snprintf(src + n, sizeof(src) - n, "+1");
    ok(lumiexpr_compile(src, (size_t) n, &e) == LUMIEXPR_E_TOO_BIG,
      "an expression past LUMIEXPR_MAX_INSTR is refused, named TOO_BIG");

    /* Right at the cap: LUMIEXPR_MAX_INSTR literals summed needs
     * LUMIEXPR_MAX_INSTR + (LUMIEXPR_MAX_INSTR - 1) instructions, so build the
     * largest flat sum that still fits: (cap+1)/2 terms. */
    int fit_terms = (LUMIEXPR_MAX_INSTR + 1) / 2;
    n = snprintf(src, sizeof(src), "1");
    for (int k = 1; k < fit_terms; k++) n += snprintf(src + n, sizeof(src) - n, "+1");
    lumiexpr_err_t err = lumiexpr_compile(src, (size_t) n, &e);
    ok(err == LUMIEXPR_OK && e.valid, "an expression exactly at the instruction cap compiles");
    ok_near(lumiexpr_eval(&e, 0, 0, 0, NULL, NULL), (double) fit_terms, 1e-9,
           "and evaluates correctly");
    lumiexpr_free(&e);

    /* Too many distinct named bindings - built from LUMIEXPR_MAX_NAMES itself
     * so this stays correct whatever the cap is, rather than a hardcoded
     * letter count tied to one specific value of it. */
    {
        char names_src[LUMIEXPR_MAX_INSTR * 4];
        n_names_sum(names_src, sizeof(names_src), LUMIEXPR_MAX_NAMES + 1);
        ok(lumiexpr_compile(names_src, strlen(names_src), &e) == LUMIEXPR_E_TOO_MANY_NAMES,
          "one more than LUMIEXPR_MAX_NAMES distinct named bindings is refused");
        char names_ok_src[LUMIEXPR_MAX_INSTR * 4];
        n_names_sum(names_ok_src, sizeof(names_ok_src), LUMIEXPR_MAX_NAMES);
        ok(lumiexpr_compile(names_ok_src, strlen(names_ok_src), &e) == LUMIEXPR_OK,
          "exactly LUMIEXPR_MAX_NAMES names compiles");
        lumiexpr_free(&e);
    }

    /* A name at exactly LUMIEXPR_NAME_LEN-1 fits; one longer is refused. */
    char name_fit[LUMIEXPR_NAME_LEN];
    memset(name_fit, 'x', LUMIEXPR_NAME_LEN - 1);
    name_fit[LUMIEXPR_NAME_LEN - 1] = '\0';
    ok(lumiexpr_compile(name_fit, strlen(name_fit), &e) == LUMIEXPR_OK, "a name at the length cap compiles");
    lumiexpr_free(&e);
    char name_long[LUMIEXPR_NAME_LEN + 1];
    memset(name_long, 'x', LUMIEXPR_NAME_LEN);
    name_long[LUMIEXPR_NAME_LEN] = '\0';
    ok(lumiexpr_compile(name_long, strlen(name_long), &e) == LUMIEXPR_E_NAME_TOO_LONG,
      "a name one longer than the cap is refused, named NAME_TOO_LONG");
}

/* `n` copies of `open`, then `mid`, then `n` copies of `close`, into `buf`. */
static size_t nest(char *buf, size_t cap, int n, const char *open, const char *mid, const char *close)
{
    size_t at = 0;
    for (int k = 0; k < n; k++) at += (size_t) snprintf(buf + at, cap - at, "%s", open);
    at += (size_t) snprintf(buf + at, cap - at, "%s", mid);
    for (int k = 0; k < n; k++) at += (size_t) snprintf(buf + at, cap - at, "%s", close);
    return at;
}

/* DEV-21: every way to nest, as deep as a 200-character expression reaches, is refused without recursing past
 * LUMIEXPR_MAX_DEPTH; at the cap it still compiles. Before the cap each of these recursed once a level. */
static void depth_cap(void)
{
    lumiexpr_t e;
    char src[256];
    static const struct { const char *open, *mid, *close; } WAYS[] = {
        { "(", "1", ")" }, { "abs(", "1", ")" }, { "1?", "1", ":1" }, { "(1+", "1", ")" },
    };
    for (unsigned w = 0; w < sizeof WAYS / sizeof WAYS[0]; w++) {
        size_t olen = strlen(WAYS[w].open) + strlen(WAYS[w].close);
        int most = (int) ((200 - strlen(WAYS[w].mid)) / olen);
        char what[96];
        size_t n = nest(src, sizeof src, most, WAYS[w].open, WAYS[w].mid, WAYS[w].close);
        snprintf(what, sizeof what, "%d levels of %s...%s in 200 characters are refused, TOO_DEEP", most,
                 WAYS[w].open, WAYS[w].close);
        ok(lumiexpr_compile(src, n, &e) == LUMIEXPR_E_TOO_DEEP && !e.valid, what);
        n = nest(src, sizeof src, LUMIEXPR_MAX_DEPTH, WAYS[w].open, WAYS[w].mid, WAYS[w].close);
        snprintf(what, sizeof what, "%d levels of %s...%s (one past the cap) are refused", LUMIEXPR_MAX_DEPTH,
                 WAYS[w].open, WAYS[w].close);
        ok(lumiexpr_compile(src, n, &e) == LUMIEXPR_E_TOO_DEEP, what);
        n = nest(src, sizeof src, LUMIEXPR_MAX_DEPTH - 1, WAYS[w].open, WAYS[w].mid, WAYS[w].close);
        snprintf(what, sizeof what, "%d levels of %s...%s (the cap) compile", LUMIEXPR_MAX_DEPTH - 1,
                 WAYS[w].open, WAYS[w].close);
        ok(lumiexpr_compile(src, n, &e) == LUMIEXPR_OK, what);
        lumiexpr_free(&e);
    }
    /* A sign and a ternary's last branch are loops, not levels: only the node cap bounds them. */
    size_t n = nest(src, sizeof src, 199, "-", "x", "");
    ok(lumiexpr_compile(src, n, &e) == LUMIEXPR_E_TOO_BIG, "199 signs are refused by the node cap, not the stack");
    n = nest(src, sizeof src, 21, "-", "2", "");
    ok(lumiexpr_compile(src, n, &e) == LUMIEXPR_OK, "21 signs compile");
    ok_near(lumiexpr_eval(&e, 0, 0, 0, NULL, NULL), -2.0, 1e-9, "and evaluate to -2");
    lumiexpr_free(&e);
    n = nest(src, sizeof src, 20, "0?1:", "7", "");
    ok(lumiexpr_compile(src, n, &e) == LUMIEXPR_OK, "a 20-way ternary chain compiles");
    ok_near(lumiexpr_eval(&e, 0, 0, 0, NULL, NULL), 7.0, 1e-9, "and takes its last branch");
    lumiexpr_free(&e);
    ok_near(eval_str("1?2:0?3:4", 0, 0, NULL, NULL), 2.0, 1e-9, "the chain is right-associative, a?b:(c?d:e)");
}

/* ------------------------------------------------------- JS cross-check - */

/* @lumilang/check's lumiexpr.js counts the same way from scratch; lumilang/test_lumiexpr.mjs
 * restates this list, so a drift is one side accepting what the other refuses. */
static void fixture_parity(void)
{
    static const struct { const char *src; int nodes; } fixtures[] = {
        { "1", 1 },
        { "1+2", 3 },
        { "1+2*3", 5 },
        { "i % 5 == 0 ? 100 : 1", 8 },
        { "clamp(cos(i*360/total)*0.5+0.5,0,1)", 13 },
        { "rand(i)", 2 },
        { "-5mm", 2 },
        { "a+b+c+d", 7 },
        /* The worked example LUMIEXPR_MAX_INSTR (24) is sized against: a full
         * clamp+ternary+trig+mod expression, the shape the design
         * conversation this evaluator comes from actually wants to write. */
        { "i % 5 == 0 ? clamp(cos(i * 360 / total) * 0.5 + 0.5, 0, 1) : 0", 20 },
        { "clamp(map(level, 0, 100, 0, 1), 0, 1)", 9 },
        { "wrap(atan2(ty, tx) - beam, 360)", 7 },
        { "level || 50", 3 }, { "a || b && c == d", 7 }, { "a ? b || c : d && e", 8 },
    };
    for (size_t k = 0; k < sizeof(fixtures) / sizeof(fixtures[0]); k++) {
        lumiexpr_t e;
        lumiexpr_err_t err = lumiexpr_compile(fixtures[k].src, strlen(fixtures[k].src), &e);
        char what[96];
        snprintf(what, sizeof(what), "node count of \"%s\"", fixtures[k].src);
        checks++;
        if (err != LUMIEXPR_OK) {
            fails++;
            printf("  FAIL  %s: compile failed: %s\n", what, lumiexpr_strerror(err));
        } else if (e.n_instr != fixtures[k].nodes) {
            fails++;
            printf("  FAIL  %s (got %d, want %d) - lumiexpr.js's exprNodeCount() "
                  "must be re-checked against this\n", what, e.n_instr, fixtures[k].nodes);
        }
        if (err == LUMIEXPR_OK) lumiexpr_free(&e);
    }
    ok(fixtures[8].nodes <= LUMIEXPR_MAX_INSTR,
      "the full worked example (20 nodes) fits under the cap (24) with headroom");
}

/* Real per-instance cost, printed not guessed (BUDGET.md): the struct is
 * now just the header, so what a compile actually pays is header + these
 * two allocations. @req UI-44 */
static void report_alloc(const char *src)
{
    lumiexpr_t e;
    if (!try_compile(src, &e)) return;
    size_t instr_bytes = (size_t) e.n_instr * sizeof(lumiexpr_instr_t);
    size_t names_bytes = (size_t) e.n_names * sizeof(uint16_t);   /* ids into the shared name table */
    printf("  \"%s\": %d instr, %d names -> %zu + %zu = %zu B allocated "
          "(vs %zu B fixed pre-UI-44)\n",
          src, e.n_instr, e.n_names, instr_bytes, names_bytes,
          instr_bytes + names_bytes,
          (size_t) LUMIEXPR_MAX_INSTR * sizeof(lumiexpr_instr_t)
              + (size_t) LUMIEXPR_MAX_NAMES * LUMIEXPR_NAME_LEN);
    lumiexpr_free(&e);
}

static void report_size(void)
{
    printf("  sizeof(lumiexpr_t) = %zu bytes (header only; code and name ids a shared template, literals its own;"
          " cap: %d instructions, %d names x %d chars)\n",
          sizeof(lumiexpr_t), LUMIEXPR_MAX_INSTR, LUMIEXPR_MAX_NAMES, LUMIEXPR_NAME_LEN);
    ok(sizeof(lumiexpr_t) < 64, "lumiexpr_t's header is now small - the struct no "
      "longer pays for the schema worst case regardless of use");
    /* A tiny expression, the 20-node worked example fixture_parity() already
     * pins, and the shipped tank-fill wave's real y-formula (lumilang/examples/
     * tank-fill/tank-fill.lumi.json - near the old 24-instruction cap). */
    report_alloc("i+1");
    report_alloc("i % 5 == 0 ? clamp(cos(i * 360 / total) * 0.5 + 0.5, 0, 1) : 0");
    report_alloc("vh*(100 - ((tank_l/1.0)*100) - 4*sin((tick%3000)/3000*360 + i*51))");
    report_alloc("max(max(0, i*4+(max(edge0+9*pitch, 10)-100)*26/90), edge0+i*pitch)");
}

/* Folding (lumilang_scope.inc) replaces a constant expression by one lumiexpr_eval() of it: which sources count, and
 * that nothing a read can vary changes the number. @req UI-42 */
static void constant_folding(void)
{
    static const char *const constant[] = { "45.52", "2*3+1", "100/3", "(1+2)*(3-1)/4", "-(5-20)", "min(80, 3*30)",
        "clamp(150-100, 0, 40)", "pow(2, 3)*5", "floor(37.9)+round(0.5)", "abs(0-12.5)", "10 ? 60 : 20", "7 % 4", "sin(30)*50",
        "1/0", "0/0 + 1", "3 > 2" };
    static const char *const live[] = { "i", "total", "tick", "x", "x*0", "2*i", "7mm", "3 * 1mm", "50%", "100% - 4", "rand(3)",
        "(1 + 2) * tick", "1 + vw", "10 ? i : 20" };
    for (size_t k = 0; k < sizeof constant / sizeof *constant; k++) {
        lumiexpr_t e;
        ok(lumiexpr_compile(constant[k], strlen(constant[k]), &e) == LUMIEXPR_OK && lumiexpr_is_const(&e), constant[k]);
        double a = lumiexpr_eval(&e, 0, 0, 0, NULL, NULL), b = lumiexpr_eval(&e, 7, 12, 99999, NULL, NULL), c = 0;
        ok(!memcmp(&a, &b, sizeof a) || (a != a && b != b), "a constant reads the same on every read");
        long blocks = s_blocks;
        ok(lumiexpr_constant(constant[k], strlen(constant[k]), &c) && (!memcmp(&a, &c, sizeof a) || (a != a && c != c))
           && s_blocks == blocks, "lumiexpr_constant() reads it alike, allocating nothing (any task may call it)");
        lumiexpr_free(&e);
    }
    for (size_t k = 0; k < sizeof live / sizeof *live; k++) {
        lumiexpr_t e;
        double c;
        ok(lumiexpr_compile(live[k], strlen(live[k]), &e) == LUMIEXPR_OK && !lumiexpr_is_const(&e)
           && !lumiexpr_constant(live[k], strlen(live[k]), &c), live[k]);
        lumiexpr_free(&e);
    }
    /* random sums, products and quotients of random literals: the fold is the evaluator's own double, bit for bit */
    unsigned seed = 12345;
    for (int n = 0; n < 500; n++) {
        char src[96];
        double lit[3];
        for (int j = 0; j < 3; j++) {
            seed = seed * 1103515245u + 12345u;
            lit[j] = (double) ((seed >> 8) % 100000) / 100.0;
        }
        snprintf(src, sizeof src, "%.2f * (%.2f / %.2f) + %.2f - %.2f", lit[0], lit[1], lit[2] + 1.0, lit[1], lit[2]);
        lumiexpr_t e;
        ok(lumiexpr_compile(src, strlen(src), &e) == LUMIEXPR_OK && lumiexpr_is_const(&e), src);
        double once = lumiexpr_eval(&e, 0, 0, 0, NULL, NULL), again = lumiexpr_eval(&e, 3, 9, 4000, lookup_fixture, NULL);
        ok(!memcmp(&once, &again, sizeof once), "a folded random constant is bit-identical to its evaluation");
        lumiexpr_free(&e);
    }
}

/* The instance's own index `k` (an outer one) as a name, for index_classes(). */
static double outer_lookup(void *user, const char *name, unsigned length, bool *found)
{
    *found = length == 1 && name[0] == 'k';
    return *found ? (double) *(const int *) user : 0.0;
}

/* The class of `src` over names `k` (the outer index) and `n` (its count), and the float it reads at `k`, `i`. */
static int class_of(const char *src, lumiexpr_t *code)
{
    uint8_t index = 0, total = 0;
    if (lumiexpr_compile(src, strlen(src), code) != LUMIEXPR_OK) return -1;
    for (uint8_t name_at = 0; name_at < code->n_names; name_at++) {
        unsigned length;
        const char *name = lumiexpr_name(code, name_at, &length);
        if (length == 1 && name[0] == 'k') index |= (uint8_t) (1u << name_at);
        if (length == 1 && name[0] == 'n') total |= (uint8_t) (1u << name_at);
    }
    return lumiexpr_index_class(code, index, total);
}

/* @req UI-59: an expression of a repeat's instances is SAME on each, LINEAR in their index with every step exact, or
 * VARIES; a LINEAR one reads, at every instance, the float its first two readings step to. */
static void index_classes(void)
{
    static const struct { const char *src; int want; } table[] = {
        { "i * 6.75 - 135", LUMIEXPR_LINEAR }, { "(k * 13 + i) * 6.75 - 135", LUMIEXPR_LINEAR }, { "i * 3", LUMIEXPR_LINEAR },
        { "0 - i * 0.5 + 7", LUMIEXPR_LINEAR }, { "-(k * 11 + i) * 3", LUMIEXPR_LINEAR }, { "i * 33.75", LUMIEXPR_LINEAR },
        { "7", LUMIEXPR_SAME }, { "n * 2 + 1", LUMIEXPR_SAME }, { "x * 2", LUMIEXPR_SAME }, { "12 > 3 ? 4 : 5", LUMIEXPR_SAME },
        { "i * i", LUMIEXPR_VARIES }, { "i * k", LUMIEXPR_VARIES }, { "(i + 1) * (i + 2)", LUMIEXPR_VARIES },
        { "i / 2", LUMIEXPR_VARIES }, { "i % 5", LUMIEXPR_VARIES }, { "i > 3", LUMIEXPR_VARIES }, { "floor(i * 0.5)", LUMIEXPR_VARIES },
        { "x + i", LUMIEXPR_VARIES }, { "tick", LUMIEXPR_VARIES }, { "i * 16777216 + 0.5", LUMIEXPR_VARIES }, { "i * 3mm", LUMIEXPR_VARIES },
        { "(k * 13 + i) * 6.75 - 135.1", LUMIEXPR_VARIES }, { "min(i, 3)", LUMIEXPR_VARIES },
    };
    for (size_t row = 0; row < sizeof table / sizeof table[0]; row++) {
        lumiexpr_t code;
        ok(class_of(table[row].src, &code) == table[row].want, table[row].src);
        lumiexpr_free(&code);
    }
    /* random lines of both indexes: a LINEAR one, whose second index agrees (k steps by 4 i), reads base + t x step at
     * every instance t = 4 k + i, bit for bit; some are LINEAR and some are not */
    static const char *const steps[] = { "6.75", "0.1", "0.3", "33.75", "1.5", "7", "0.0625", "360", "1.1", "2.5", "0.0001" };
    static const char *const bases[] = { "135", "0 - 90", "0.5", "0.07", "1000", "0" };
    unsigned seed = 4321;
    int linear = 0, other = 0;
    for (int line = 0; line < 400; line++) {
        char src[96];
        seed = seed * 1103515245u + 12345u;
        const char *step = steps[(seed >> 8) % 11], *base = bases[(seed >> 16) % 6];
        snprintf(src, sizeof src, "(k * 4 + i) * %s + %s", step, base);
        lumiexpr_t code;
        if (class_of(src, &code) != LUMIEXPR_LINEAR) { other++; lumiexpr_free(&code); continue; }
        linear++;
        float values[12];
        for (int at = 0; at < 12; at++) {
            int outer = at / 4;
            values[at] = (float) lumiexpr_eval(&code, at % 4, 4, 0, outer_lookup, &outer);
        }
        float first = values[0], step_by = values[1] - values[0];
        bool same = true;
        for (int at = 0; at < 12; at++) same &= !memcmp(&values[at], &(float[]){ first + (float) at * step_by }, sizeof(float));
        ok(same, src);
        lumiexpr_free(&code);
    }
    ok(linear > 50 && other > 50, "the random lines are both LINEAR and not");
}

static double yaw_is_10(void *user, const char *name, unsigned len, bool *found)
{
    (void) user;
    *found = len == 3 && !memcmp(name, "yaw", 3);
    return 10.0;
}

/* Expressions that differ only in their literals share one template; names are ids into one table; everything
 * is given back when the last expression goes. @req UI-44 */
static void templates_are_shared(void)
{
    int t0, n0, t, n;
    lumilang_expr_debug_counts(&t0, &n0);
    lumiexpr_t a, b, c;
    static const char *const sa = "50+25.854*cos(58-yaw)", *const sb = "50+27.936*cos(60.5-yaw)", *const sc = "yaw*2";
    ok(lumiexpr_compile(sa, strlen(sa), &a) == LUMIEXPR_OK && lumiexpr_compile(sb, strlen(sb), &b) == LUMIEXPR_OK
       && lumiexpr_compile(sc, strlen(sc), &c) == LUMIEXPR_OK, "three compiles");
    lumilang_expr_debug_counts(&t, &n);
    ok(a.instr == b.instr && a.instr != c.instr && t == t0 + 2 && n == n0 + 1,
       "two literal-only variants share a template; one name, `yaw`, held once");
    unsigned la = 0, lc = 0;
    ok(lumiexpr_name(&a, 0, &la) == lumiexpr_name(&c, 0, &lc) && la == 3 && !strcmp(lumiexpr_name(&a, 0, NULL), "yaw"),
       "a name is one string in the table, whoever reads it");
    const char *before = lumiexpr_name(&b, 0, NULL);
    lumiexpr_t many[40];
    for (int k = 0; k < 40; k++) {
        char src[16];
        snprintf(src, sizeof src, "n%d+1", k);
        lumiexpr_compile(src, strlen(src), &many[k]);
    }
    ok(lumiexpr_name(&b, 0, NULL) == before, "a name stays put while the table grows past a chunk");
    for (int k = 0; k < 40; k++) lumiexpr_free(&many[k]);
    lumiexpr_free(&a);
    ok_near(lumiexpr_eval(&b, 0, 0, 0, yaw_is_10, NULL), 50 + 27.936 * cos((60.5 - 10) * 3.14159265358979 / 180), 1e-3,
            "freeing one sharer leaves the other's template and literals whole");
    lumiexpr_free(&b);
    lumiexpr_free(&c);
    lumilang_expr_debug_counts(&t, &n);
    ok(t == t0 && n == n0, "the last expression gone, no template and no name is left");
    lumiexpr_t z;
    memset(&z, 0, sizeof z);
    lumiexpr_free(&z);
    lumiexpr_free(&z);
    ok(!z.valid && !z.instr && !z.lit, "freeing a zeroed expression, twice, is a no-op");
}

/* A compile refused at each of its allocations in turn: LUMIEXPR_E_NOMEM, nothing held, and the next one whole.
 * @req DEV-21 @req DEV-22 */
static void compile_short_of_memory(void)
{
    char wide[600] = "100000";   /* 64 slots: the scratch moves to a bigger block while it parses */
    for (int term = 2; term <= 32; term++) snprintf(wide + strlen(wide), sizeof wide - strlen(wide), "+%d00000", term);
    const char *const sources[] = { "50+25.854*cos(58-yaw)*pitch + 3mm", wide };
    int t0, n0, t, n, refused = 0;
    lumilang_expr_debug_counts(&t0, &n0);
    for (int source = 0; source < 2; source++)
        for (int at = 1; at < 16; at++) {
            long blocks = s_blocks;
            lumiexpr_t e;
            s_fail_in = at;
            lumiexpr_err_t err = lumiexpr_compile(sources[source], strlen(sources[source]), &e);
            s_fail_in = 0;
            refused += err == LUMIEXPR_E_NOMEM;
            ok(err == LUMIEXPR_OK || (err == LUMIEXPR_E_NOMEM && !e.valid && !e.instr && !e.lit), "refused or whole");
            lumiexpr_free(&e);
            lumilang_expr_debug_counts(&t, &n);
            ok(s_blocks == blocks && t == t0 && n == n0, "nothing held after a refused or freed compile");
        }
    ok(refused >= 6, "the names, the template, the literals and the scratch's move were each refused once");
}

/* An expression computes in Q16: a name rounds once onto the grid, an integer below 2^46 is exact, timestamps and
 * counters past 2^24 included. Each name is read once however often it is named. @req UI-42 */
static int s_reads;
static double counting_lookup(void *user, const char *name, unsigned len, bool *found)
{
    s_reads++;
    return lookup_fixture(user, name, len, found);
}

static void number_width(void)
{
    fixture_var_t small[] = { { "a", 0.1 }, { "b", 0.2 }, { NULL, 0 } };
    double sum = eval_str("a + b", 0, 0, lookup_fixture, small);
    ok(sum == on_grid(0.1) + on_grid(0.2), "each name rounds once onto the grid, then adds exactly");
    fixture_var_t big[] = { { "ts", 1759999999.0 }, { "t0", 1759999000.0 }, { "wh", 16777217.0 }, { NULL, 0 } };
    ok(eval_str("ts - t0", 0, 0, lookup_fixture, big) == 999.0, "two timestamps past 2^24 subtract exactly");
    ok(eval_str("wh % 10", 0, 0, lookup_fixture, big) == 7.0, "a counter just past 2^24 keeps its last digit");
    ok(eval_str("1 + 100000000", 0, 0, NULL, NULL) == 100000001.0, "a literal past 2^24 is exact");
    ok(eval_str("1759999999123 - 1759999999000", 0, 0, NULL, NULL) == 123.0, "and a millisecond timestamp");
    char many[600] = "100000";   /* 32 literals of two slots each, all 64 instructions: the scratch holds them */
    for (int term = 2; term <= 32; term++) snprintf(many + strlen(many), sizeof many - strlen(many), "+%d00000", term);
    ok(eval_str(many, 0, 0, NULL, NULL) == 100000.0 * 32 * 33 / 2, "a source of the most literals, each wide, compiles and sums exactly");
    ok(eval_str_tick("tick % 1000", 0, 0, 4000000123u, NULL, NULL) == 123.0, "tick near its wrap keeps its milliseconds");
    ok(eval_str_tick("floor(tick / 1000)", 0, 0, 4000000123u, NULL, NULL) == 4000000.0, "and its seconds");
    s_reads = 0;
    ok(eval_str("a * a + a - b * a", 0, 0, counting_lookup, small) != 0.0 && s_reads == 2, "each name is read once");
    const char *both[] = { "a / 3 + b", "ts - t0 + 0.1", "tick * 0.36", "ts * 1000" };
    for (size_t k = 0; k < sizeof both / sizeof both[0]; k++) {
        lumiexpr_t e;
        if (!try_compile(both[k], &e)) continue;
        double d = lumiexpr_eval(&e, 0, 0, 4000000123u, lookup_fixture, k ? (void *) big : (void *) small);
        ok(lumiexpr_eval_num(&e, 0, 0, 4000000123u, lookup_fixture, k ? (void *) big : (void *) small) == (lumiexpr_num_t) d,
           "lumiexpr_eval_num() is lumiexpr_eval() kept as an lumiexpr_num_t");
        lumiexpr_free(&e);
    }
}

/* A literal's digits on the Q16 grid, exactly rounded once (to nearest, ties to even), whichever reader takes them:
 * the exact decimal, or the digit walk past it, both against 128-bit arithmetic; and the decimal's double is the
 * walk's, bit for bit. Every string of up to five digits with its point anywhere, then longer ones. #3311 */
static long s_decimals_held;   /* spans lumilang_decimal_parse() took */

/* The leading digits of `text` on the grid by 128-bit integers: the reference. */
static int64_t exact_q16(const char *text, size_t length)
{
    unsigned __int128 top = 0, scale = 1;
    bool point = false;
    for (size_t at = 0; at < length && scale < (unsigned __int128) 1 << 100 && top < (unsigned __int128) 1 << 100; at++) {
        if (text[at] == '.') { point = true; continue; }
        top = top * 10 + (unsigned) (text[at] - '0');
        if (point) scale *= 10;
    }
    unsigned __int128 shifted = top << 16, quotient = shifted / scale, rest = shifted - quotient * scale;
    quotient += rest * 2 > scale || (rest * 2 == scale && (quotient & 1));
    return quotient > INT64_MAX ? INT64_MAX : (int64_t) quotient;
}

static bool same_bits_as_walk(const char *text, size_t length)
{
    q16_t walked = lumilang_digits_q16(text, text + length, INT64_MAX >> 1);
    int64_t exact = exact_q16(text, length);
    if (walked != (exact > (INT64_MAX >> 1) ? INT64_MAX >> 1 : exact)) return false;   /* held at the limit given */
    lumilang_decimal_t number;
    if (!lumilang_decimal_parse(text, text + length, &number)) return true;   /* the walk reads it */
    s_decimals_held++;
    double read = lumilang_decimal_double(number), walked_double = lumilang_digits_double(text, text + length);
    return lumilang_decimal_q16(number) == walked && !memcmp(&read, &walked_double, sizeof read);
}

static void literal_digits(void)
{
    char text[24];
    long differ = 0, tried = 0;
    for (unsigned digits = 1; digits <= 5; digits++) {
        unsigned count = 1;
        for (unsigned power = 0; power < digits; power++) count *= 10u;
        for (unsigned value = 0; value < count; value++) {
            for (unsigned decimals = 0; decimals <= digits; decimals++) {   /* "000123", "00012.3" ... ".000123" */
                snprintf(text, sizeof text, "%0*u", (int) digits, value);
                if (decimals) {
                    memmove(text + digits - decimals + 1, text + digits - decimals, decimals + 1);
                    text[digits - decimals] = '.';
                }
                tried++;
                differ += !same_bits_as_walk(text, strlen(text));
            }
        }
    }
    uint32_t seed = 0x3311u;
    for (int sample = 0; sample < 500000; sample++) {
        seed = seed * 1664525u + 1013904223u;
        unsigned length = 7 + (seed >> 28) % 8u, point = (seed >> 8) % (length + 1u);
        for (unsigned position = 0; position < length; position++) {
            seed = seed * 1664525u + 1013904223u;
            text[position] = position == point && position ? '.' : (char) ('0' + (seed >> 24) % 10u);
        }
        tried++;
        differ += !same_bits_as_walk(text, length);
    }
    for (int sample = 0; sample < 1000000; sample++) {   /* below 2^24, every scale: one float division's range */
        seed = seed * 1664525u + 1013904223u;
        unsigned value = seed >> 8, decimals = (seed & 0xFFu) % (LUMILANG_DECIMAL_SCALE_MAX + 1u);
        int length = snprintf(text, sizeof text, "%0*u", (int) decimals + 1, value);
        if (decimals) {
            memmove(text + length - decimals + 1, text + length - decimals, decimals + 1);
            text[length - decimals] = '.';
        }
        tried++;
        differ += !same_bits_as_walk(text, strlen(text));
    }
    printf("  literal digits: %ld spans, %ld held as decimals, %ld read differently from the walk\n", tried,
           s_decimals_held, differ);
    ok(differ == 0, "every reader puts a literal on the grid exactly, rounded once");
    lumilang_decimal_t number;
    ok(!lumilang_decimal_parse("2147483648", "2147483648" + 10, &number), "an unscaled value past int32 is the walk's");
    ok(!lumilang_decimal_parse("0.1234567891", "0.1234567891" + 12, &number), "and so is a tenth decimal");
    ok(lumilang_decimal_parse("2147483647", "2147483647" + 10, &number) && number.unscaled == INT32_MAX,
       "int32's top is held");
    ok(lumilang_decimal_parse("12.50mm", "12.50mm" + 7, &number) && number.unscaled == 1250 && number.scale == 2,
       "the digits before a suffix, as written");
    ok(eval_str("0.84 * 100", 0, 0, NULL, NULL) == 55050.0 * 100 / 65536, "a decimal literal is its Q16 number");
    ok(eval_str("3.141592653589793", 0, 0, NULL, NULL) == 205887.0 / 65536, "a literal past the decimal's digits too");
    ok(eval_str("16777217", 0, 0, NULL, NULL) == 16777217.0, "a whole literal is exact");
    ok(eval_str("0.0000076293945312500001", 0, 0, NULL, NULL) == 1.0 / 65536, "a digit past the 14th decimal breaks a tie");
    ok(eval_str("0.00000762939453125", 0, 0, NULL, NULL) == 0.0, "an exact tie rounds to even");
    ok(eval_str("99999999999999999999", 0, 0, NULL, NULL) == Q16_HELD, "a literal past 2^46 is held");
}

static bool same_bits(double left, double right) { return !memcmp(&left, &right, sizeof left); }

/* ------------------------------------------------- a number's text, written and read (#3412, #3413) --- */
/* A number label's text is printf's "%.*f", a negative zero's sign dropped, bit for bit: binary ties, decimal halves
 * and their neighbours, every exponent from 2^-8 to 2^31, at 0..9 decimals; printf's own outside that. #3412 */
static uint64_t s_text_seed = 0x3412u;
static long s_text_differ, s_text_tried;

static void printf_text(double value, int decimals, char *buffer, size_t capacity)
{
    snprintf(buffer, capacity, "%.*f", decimals, value);
    if (buffer[0] == '-' && !buffer[1 + strspn(buffer + 1, "0.")]) memmove(buffer, buffer + 1, strlen(buffer));
}

static void text_as_printf(double value, int decimals)
{
    char want[400], got[32];
    s_text_tried++;
    printf_text(value, decimals, want, sizeof want);
    double size = fabs(value);
    bool promised = size == 0.0 || (size >= 0x1p-8 && size < 0x1p31);
    if (lumilang_decimal_text(value, decimals, got, sizeof got) ? strcmp(want, got) != 0 : promised) {
        if (s_text_differ++ < 5) printf("  %a at %d decimals: printf %s\n", value, decimals, want);
    }
}

static void decimal_text(void)
{
    for (int decimals = 0; decimals <= LUMILANG_DECIMAL_SCALE_MAX; decimals++) {
        for (uint32_t odd = 1; odd < 40000u; odd += 2) {   /* odd / 2^(decimals + 1): a tie at `decimals` */
            double tie = ldexp((double) odd, -(decimals + 1));
            text_as_printf(tie, decimals);
            text_as_printf(-tie, decimals);
            text_as_printf(nextafter(tie, 0), decimals);
            text_as_printf(nextafter(tie, INFINITY), decimals);
        }
        double unit = 1.0 / LUMILANG_POWERS_OF_TEN[decimals];
        for (int whole = 0; whole < 20000; whole++) {
            double half = ((double) whole + 0.5) * unit;
            text_as_printf(half, decimals);
            text_as_printf(nextafter(half, 0), decimals);
            text_as_printf(nextafter(half, INFINITY), decimals);
        }
        const double edges[] = { 0.0, -0.0, 5e-324, -5e-324, -1e-10, 0.5 * unit, -0.5 * unit, 2147483647.0,
                                 -2147483647.0, 2147483647.5, nextafter(2147483648.0, 0), 4.2, 0.15, 64.0 };
        for (size_t edge = 0; edge < sizeof edges / sizeof edges[0]; edge++) text_as_printf(edges[edge], decimals);
        for (int sample = 0; sample < 30000; sample++) {
            s_text_seed = s_text_seed * 6364136223846793005ull + 1442695040888963407ull;
            uint64_t bits = (s_text_seed & 0x800FFFFFFFFFFFFFull) | ((1023ull - 60u + (s_text_seed >> 52) % 91u) << 52);
            double value;
            memcpy(&value, &bits, sizeof value);
            text_as_printf(value, decimals);
            text_as_printf((float) value, decimals);
        }
    }
    printf("  decimal text: %ld numbers, %ld unlike printf\n", s_text_tried, s_text_differ);
    ok(s_text_differ == 0, "a number's text at a step's decimals is printf's, bit for bit");
    char text[32];
    ok(!lumilang_decimal_text(2147483648.0, 1, text, sizeof text) && !lumilang_decimal_text(NAN, 1, text, sizeof text) &&
       !lumilang_decimal_text(-INFINITY, 0, text, sizeof text) && !lumilang_decimal_text(1e-3, 1, text, sizeof text) &&
       !lumilang_decimal_text(5e-324, 1, text, sizeof text) && !lumilang_decimal_text(1.5, 10, text, sizeof text) &&
       !lumilang_decimal_text(1.5, 1, text, 21), "past 2^31, under 2^-8, a NaN, 10 decimals or a short buffer: printf's own");
}

/* A number's text reads as strtod() reads it, bit for bit: every text of up to five digits with its point anywhere and
 * either sign, random int32 decimals; anything else, an exponent or a space, is left to strtod(). #3413 */
static long s_read_differ, s_read_tried;

static void read_matches_standard(const char *text)
{
    lumilang_decimal_t number;
    bool negative;
    double want = strtod(text, NULL);
    s_read_tried++;
    if (!lumilang_decimal_span(text, (unsigned) strlen(text), &number, &negative) ||
        !same_bits(lumilang_decimal_nearest(number, negative), want)) {
        if (s_read_differ++ < 5) printf("  '%s' reads unlike strtod\n", text);
    }
}

/* `value` with `decimals` of its digits behind a point, `sign` first, into `text` (32 bytes). */
static void decimal_written(char *text, const char *sign, unsigned value, unsigned digits, unsigned decimals)
{
    int length = snprintf(text, 32, "%s%0*u", sign, (int) digits, value);
    if (decimals) {
        memmove(text + length - decimals + 1, text + length - decimals, decimals + 1);
        text[length - decimals] = '.';
    }
}

static void decimal_reads_match_standard(void)
{
    char text[32];
    for (unsigned digits = 1, count = 10; digits <= 5; digits++, count *= 10u)
        for (unsigned value = 0; value < count; value++)
            for (unsigned decimals = 0; decimals <= digits; decimals++) {
                decimal_written(text, "-", value, digits, decimals);
                read_matches_standard(text);
                read_matches_standard(text + 1);
            }
    uint64_t seed = 0x3413u;
    for (int sample = 0; sample < 1500000; sample++) {
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        unsigned decimals = (unsigned) (seed >> 20) % (LUMILANG_DECIMAL_SCALE_MAX + 1u);
        decimal_written(text, seed & 1u ? "-" : "", (unsigned) (seed >> 33), decimals + 1, decimals);
        read_matches_standard(text);
    }
    printf("  decimal reads: %ld texts, %ld unlike strtod\n", s_read_tried, s_read_differ);
    ok(s_read_differ == 0, "a number's text reads as strtod() reads it");
    const char *refused[] = { "1e5", "1.5E-3", " 1", "+1", "0x10", "-", ".", "", "-.", "2147483648", "-2147483648",
                              "1.0000000000", "inf", "nan", "12abc", "1..2" };
    bool none = true;
    for (size_t index = 0; index < sizeof refused / sizeof refused[0]; index++) {
        lumilang_decimal_t number;
        bool negative;
        none &= !lumilang_decimal_span(refused[index], (unsigned) strlen(refused[index]), &number, &negative);
    }
    ok(none, "an exponent, a sign but '-', a space, hex, no digit or past the decimal is strtod()'s to read");
}

static uint32_t next_random(uint32_t *seed) { return *seed = *seed * 1103515245u + 12345u; }

/* One instruction of random_expression()'s postfix walk on `stack` (`*depth` deep): push an atom, or combine the top. */
static bool put600(char *destination, const char *src);
static bool random_step(char stack[][600], int *depth, unsigned random)
{
    static const char *const atom[] = { "i", "total", "x", "y", "0", "1", "3", "7", "12", "4096", "8388607", "16777215" };
    static const char *const binary_operators[] = { "+", "-", "*", "%", "==", "!=", "<", ">", "<=", ">=", "/", "||", "&&" };
    static const char *const one_operand_functions[] = { "floor", "ceil", "round", "abs", "sign", "-", "sqrt" };
    static const char *const two_operand_functions[] = { "min", "max", "wrap" };
    char text[2000];
    unsigned choice = random / 3 % 18;
    if (*depth < 2 || (random % 3 == 0 && *depth < 24)) return put600(stack[(*depth)++], atom[random / 3 % 12]);
    if (random % 3 == 2) {
        snprintf(text, sizeof text, "%s(%s)", one_operand_functions[random / 3 % 7], stack[*depth - 1]);
        return put600(stack[*depth - 1], text);
    }
    if (choice < 13) snprintf(text, sizeof text, "(%s %s %s)", stack[*depth - 2], binary_operators[choice], stack[*depth - 1]);
    else if (choice < 16) snprintf(text, sizeof text, "%s(%s, %s)", two_operand_functions[choice - 13], stack[*depth - 2], stack[*depth - 1]);
    else if (*depth < 3) snprintf(text, sizeof text, "(%s - %s)", stack[*depth - 2], stack[*depth - 1]);
    else {
        snprintf(text, sizeof text, choice == 16 ? "(%s ? %s : %s)" : "clamp(%s, %s, %s)", stack[*depth - 3], stack[*depth - 2],
                 stack[*depth - 1]);
        (*depth)--;
    }
    *depth -= 2;
    return put600(stack[(*depth)++], text);
}

/* `src` into `destination` (600 bytes) when it fits. */
static bool put600(char *destination, const char *src)
{
    size_t count = strlen(src);
    if (count >= 600) return false;
    memcpy(destination, src, count + 1);
    return true;
}

/* A random expression over integer operators and two that are not (`/`, sqrt), or NULL past 600 bytes. */
static const char *random_expression(uint32_t *seed)
{
    static char stack[24][600];
    int depth = 0;
    bool fits = true;
    for (int step = 0; step < 14; step++) fits &= random_step(stack, &depth, next_random(seed) >> 16);
    return fits ? stack[depth - 1] : NULL;
}

/* `src` in double with each step rounded onto the Q16 grid, by a second, independent reader: a tiny recursive descent
 * over random_expression()'s output (atoms, `(a op b)`, `f(a)`, `f(a, b)`, `(c ? a : b)`, clamp). */
static const char *s_ref_at;
static double s_ref_x, s_ref_y, s_ref_i;
static double ref_expr(void);

static double ref_atom(void)
{
    if (*s_ref_at == 'i') { s_ref_at++; return s_ref_i; }
    if (!strncmp(s_ref_at, "total", 5)) { s_ref_at += 5; return 9; }
    if (*s_ref_at == 'x') { s_ref_at++; return s_ref_x; }
    if (*s_ref_at == 'y') { s_ref_at++; return s_ref_y; }
    char *end;
    double v = strtod(s_ref_at, &end);
    s_ref_at = end;
    return v;
}

static double ref_one(const char *name, double a)
{
    if (!strcmp(name, "floor")) return floor(a);
    if (!strcmp(name, "ceil")) return ceil(a);
    if (!strcmp(name, "round")) return floor(a + 0.5);
    if (!strcmp(name, "abs")) return fabs(a);
    if (!strcmp(name, "sign")) return (a > 0) - (a < 0);
    if (!strcmp(name, "-")) return -a;
    return a > 0 ? on_grid(sqrt(a)) : 0;   /* sqrt */
}

static double ref_call(const char *name)
{
    double a = ref_expr(), b = 0, c = 0;
    int arguments = 1;
    for (; *s_ref_at == ','; arguments++) {
        s_ref_at += 2;
        *(arguments == 1 ? &b : &c) = ref_expr();
    }
    s_ref_at++;   /* ')' */
    if (arguments == 1) return ref_one(name, a);
    if (!strcmp(name, "min")) return a < b ? a : b;
    if (!strcmp(name, "max")) return a > b ? a : b;
    if (!strcmp(name, "wrap")) return b > 0 ? fmod(fmod(a, b) + b, b) : 0;
    double low = a < b ? b : a;   /* clamp: lo > hi lands on hi */
    return low > c ? c : low;
}

/* The comparisons and `||`, `&&` (the operand that decides). */
static double ref_logic(double a, const char *op, double b)
{
    switch (op[0]) {
    case '=': return a == b;
    case '!': return a != b;
    case '|': return a != 0 ? a : b;
    case '&': return a != 0 ? b : a;
    case '<': return op[1] == '=' ? a <= b : a < b;
    default:  return op[1] == '=' ? a >= b : a > b;
    }
}

static double ref_binary(double a, const char *op, double b)
{
    switch (op[0]) {
    case '+': return a + b;
    case '-': return a - b;
    case '*': return on_grid(a * b);
    case '/': return b ? on_grid(a / b) : 0;
    case '%': return b ? fmod(a, b) : 0;
    default:  return ref_logic(a, op, b);
    }
}

/* After a `(`: a ternary or a binary operator, to its `)`. */
static double ref_parenthesis(void)
{
    double a = ref_expr();
    if (*s_ref_at == ' ' && s_ref_at[1] == '?') {
        s_ref_at += 3;
        double t = ref_expr();
        s_ref_at += 3;   /* " : " */
        double f = ref_expr();
        s_ref_at++;
        return a ? t : f;
    }
    char op[3] = { 0 };
    s_ref_at++;
    op[0] = *s_ref_at++;
    if (*s_ref_at != ' ') op[1] = *s_ref_at++;
    s_ref_at++;
    double b = ref_expr();
    s_ref_at++;   /* ')' */
    return ref_binary(a, op, b);
}

/* Whether the cursor is at a call: a name and `(`, or the `-(` negation. */
static bool ref_at_call(void)
{
    if (*s_ref_at == '-') return true;
    size_t name = strspn(s_ref_at, "abcdefghijklmnopqrstuvwxyz");
    return name > 0 && s_ref_at[name] == '(';
}

static double ref_expr(void)
{
    if (*s_ref_at == '(') {
        s_ref_at++;
        return ref_parenthesis();
    }
    if (!ref_at_call()) return ref_atom();
    char name[8] = { 0 };
    size_t n = strcspn(s_ref_at, "(");
    memcpy(name, s_ref_at, n < 7 ? n : 7);
    s_ref_at += n + 1;
    return ref_call(name);
}

/* The dial's offset against the exact one, every whole angle x every radius to 400 px: truncated like main's libm double
 * was, and never further from the exact truncation than it. */
static void dial_offsets(void)
{
    unsigned table_wrong = 0, libm_wrong = 0, exact_at_thirty = 1;
    long double worst = 0;
    for (int32_t degrees = 0; degrees < 360; degrees++) {
        for (int cosine = 0; cosine < 2; cosine++) {   /* a tip's x is the cosine, y the sine */
            int32_t turned = (degrees + 90 * cosine) % 360;
            long double sine = sinl((long double) turned * 3.14159265358979323846264338327950288L / 180.0L);
            double theta = degrees * (3.14159265358979323846 / 180.0);
            for (int32_t radius = 1; radius <= 400; radius++) {
                long double exact = radius * sine, whole = nearbyintl(exact);
                if (fabsl(exact - whole) < 1e-12L) exact = whole;   /* sin of 30k degrees is 0, 1/2 or 1: exact, not 1e-19 off */
                int32_t want = (int32_t) exact, got = fixed_sine_offset(radius, turned);
                table_wrong += got != want;
                libm_wrong += (int32_t) (radius * (cosine ? cos(theta) : sin(theta))) != want;
                if (degrees % 30 == 0 && got != want) exact_at_thirty = 0;
                long double error = got > exact ? got - exact : exact - got;
                if (error > worst) worst = error;
            }
        }
    }
    printf("  dial offsets off the exact truncation: table %u, libm double %u of 288000; worst error %.4Lf px\n", table_wrong,
           libm_wrong, worst);
    ok(exact_at_thirty, "a dial offset at a multiple of 30 degrees is the exact truncation, at every radius");
    ok(table_wrong <= libm_wrong, "the table's offsets miss the exact truncation no more often than libm's double");
    ok(worst < 1.01L, "a dial offset is within 1.01 px of the exact one up to 400 px");
}

/* Random expressions on the grid, against the reference: every operator rounds once, integers stay exact. */
/* q16_to_double() and q16_to_float(), built from bits, against the conversions they stand in for. */
static void q16_conversions(void)
{
    uint32_t seed = 3311, double_same = 0, float_same = 0, cases = 0;
    for (int count = 0; count < 200000; count++) {
        uint64_t random = (uint64_t) next_random(&seed) << 32 | next_random(&seed);
        int64_t raw = (int64_t) (random >> (count % 63));   /* every magnitude, from 1 bit to 63 */
        raw = count & 1 ? -raw : raw;
        if (raw > ((int64_t) 1 << 62) - 1 || raw < -(((int64_t) 1 << 62) - 1)) continue;
        cases++;
        double_same += q16_to_double(raw) == (double) raw / 65536.0;
        float_same += q16_to_float(raw) == (float) raw * (1.0f / 65536.0f);
    }
    ok(q16_to_double(0) == 0.0 && q16_to_float(0) == 0.0f && q16_to_float(-1) == -1.0f / 65536.0f, "0 and -1/65536 convert");
    ok(q16_to_float(((int64_t) 1 << 40) - 1) == 16777216.0f, "a float rounded up to 2^24 steps its exponent");
    ok(double_same == cases && float_same == cases, "every raw converts as (double) raw / 65536 and (float) raw / 65536");
}

/* A packed line point's percent of a box, against the double chain the line drew with before it was integers. */
static void percent_of_length(void)
{
    long cases = 0, wrong = 0, ties = 0, down = 0;
    for (int32_t width = 0; width <= FIXED_PERCENT_LENGTH_MAX; width++) {
        double centre = width / 2.0;
        for (uint32_t hundredths = 0; hundredths <= 10000; hundredths++) {
            double placed = hundredths / 100.0 * width / 100.0;
            uint32_t product = hundredths * (uint32_t) width;
            int32_t want = (int32_t) lround(centre + (placed - centre)), got = fixed_percent_pixels((uint16_t) hundredths, width);
            bool tie = product % 10000u == 5000u;
            cases++;
            ties += tie;
            down += tie && got == (int32_t) ((product + 5000u) / 10000u) - 1;
            if (got != want && wrong++ < 5)
                printf("  differ: %u hundredths of %d px: %d, want %d\n", hundredths, (int) width, (int) got, (int) want);
        }
    }
    printf("  %ld (percent, width) pairs, %ld ties of which %ld round down\n", cases, ties, down);
    ok(wrong == 0, "every hundredth of a percent of every width to 4096 px lands where the double chain put it");
}

/* A point name (vw, vh, mm, progress) is the evaluator's `/` of two whole numbers, pt_expr_reserved_raw(): the same Q16
 * number as the double quotient it was before, rounded to the grid. */
static void point_names_divide(void)
{
    uint32_t seed = 3313;
    long cases = 0, same = 0;
    lumiexpr_t quotient, rounded;
    lumiexpr_compile("top / bottom", 12, &quotient);
    lumiexpr_compile("x", 1, &rounded);
    fixture_var_t variables[] = { { "top", 0 }, { "bottom", 0 }, { "x", 0 }, { NULL, 0 } };
    for (int32_t bottom = 1; bottom <= 1536; bottom++) {
        for (int32_t top = 0; top <= 1536; top += 1 + (bottom & 1)) {
            variables[0].value = top;
            variables[1].value = bottom;
            variables[2].value = (double) top / bottom;
            cases++;
            same += lumiexpr_eval(&quotient, 0, 0, 0, lookup_fixture, variables)
                 == lumiexpr_eval(&rounded, 0, 0, 0, lookup_fixture, variables);
        }
    }
    for (int count = 0; count < 300000; count++) {
        uint32_t period = next_random(&seed) >> (count % 22), tick = next_random(&seed);
        if (!period) continue;
        variables[0].value = tick % period;
        variables[1].value = period;
        variables[2].value = (double) (tick % period) / period;
        cases++;
        same += lumiexpr_eval(&quotient, 0, 0, 0, lookup_fixture, variables)
             == lumiexpr_eval(&rounded, 0, 0, 0, lookup_fixture, variables);
    }
    lumiexpr_free(&quotient);
    lumiexpr_free(&rounded);
    ok(same == cases, "a box ratio or a progress as the evaluator's division is the double quotient rounded to the grid");
}

static void q16_random(void)
{
    static const double values[] = { 0, 1, -1, 3, -7, 0.5, -2.5, 4095, 4096, -4096, 8388607, -8388609, 16777215,
                                     -16777215, 16777216, 0.1, -0.3, 1e9 };
    uint32_t seed = 3312, agreed = 0, cases = 0;
    for (int count = 0; count < 4000; count++) {
        const char *src = random_expression(&seed);
        lumiexpr_t expression;
        if (!src) continue;
        if (lumiexpr_compile(src, strlen(src), &expression) != LUMIEXPR_OK) { lumiexpr_free(&expression); continue; }
        for (int trial = 0; trial < 6; trial++) {
            uint32_t random = next_random(&seed);
            fixture_var_t variables[] = { { "x", values[(random >> 8) % 18] }, { "y", values[(random >> 16) % 18] }, { NULL, 0 } };
            int32_t index = (int32_t) values[(random >> 24) % 18 % 15];
            s_ref_at = src;
            s_ref_x = on_grid(variables[0].value);
            s_ref_y = on_grid(variables[1].value);
            s_ref_i = index;
            double want = ref_expr();
            if (!(fabs(want) < 1e11)) continue;   /* the reference's double is exact only well below 2^53 / 2^16 */
            double got = lumiexpr_eval(&expression, index, 9, 0, lookup_fixture, variables);
            cases++;
            agreed += got == want;
            if (got != want && agreed + 5 > cases) printf("  differ: %s at i=%d x=%g y=%g: %.17g, want %.17g\n", src,
                                                        (int) index, variables[0].value, variables[1].value, got, want);
        }
        lumiexpr_free(&expression);
    }
    printf("  Q16: %u random evaluations, %u equal to the reference\n", cases, agreed);
    ok(cases > 10000 && agreed == cases, "every random evaluation is the reference's, bit for bit");
}

int main(void)
{
    constant_folding();
    index_classes();
    arithmetic();
    comparisons();
    precedence_chain();
    logical_operators();
    functions();
    math_functions();
    rounding();
    fast_math_error();
    trig_repeats();
    variables();
    units();
    tick_binding();
    uptime_q16();
    number_width();
    literal_digits();
    q16_random();
    q16_conversions();
    percent_of_length();
    point_names_divide();
    dial_offsets();
    decimal_text();
    decimal_reads_match_standard();
    randomness();
    malformed();
    cap_enforcement();
    depth_cap();
    fixture_parity();
    window_blinds_expr();
    report_size();
    templates_are_shared();
    compile_short_of_memory();

    printf("%d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
