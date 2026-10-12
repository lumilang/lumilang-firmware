/* A driver that calls lumilang_load() in a loop, and nothing else.
 *
 *     bench_lumilang --input clock|keypad --iters N --dir <inputs> [--size WxH]
 *                 [--dpi N] [--shape rect|round] [--warmup N] [--quiet]
 *
 * Why it exists: every profiler on the ladder in
 * ~/research/lumilang-host-profile.md needs the same thing - one process whose
 * cost is dominated by lumilang_load() of one realistic screen, repeated
 * enough times that start-up is noise. Nothing here is a test; the assertions
 * about what lumilang.c decides are panel/test/test_lumilang_algo.c's job and this
 * links the same two things that suite does (lumilang.c, and the fake LVGL in
 * panel/test/lvmock/) for the same reason: the arithmetic is the subject.
 *
 * The state changes on every iteration, on purpose. lumilang_load() has a
 * fast path that returns the previous report when the document, the state and
 * the geometry are all unchanged, so a loop over a *constant* state would
 * measure a strcmp and call it a render. A clock whose seconds advance and a
 * readout whose digits change are what the panel actually does - the clock
 * screen re-renders twice a second precisely because its state moved.
 *
 * The measured loop is bench_loop(), kept noinline so that
 * `valgrind --tool=callgrind --toggle-collect=bench_loop` can be pointed at
 * it and leave the warm-up, the file reads and lvmock's boot out of the
 * numbers.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_log.h"
#include "esp_err.h"
#include "lumilang.h"
#include "lumilang_debug.h"
#include "lumilang_icons.h"
#include "images/icons_compiled.h"
#include "lv_mock.h"

/* The pool panel/test/test_lumilang_algo.c measures against: lv_mem_monitor()
 * .total_size = 127,168 on an idle 128 KB-pool build, which is a size the
 * panel left behind in #150 - lv_mock.h has the standing reason. Same number
 * here so a budget refusal in this driver means what it means there. */
#define POOL_TOTAL LVMOCK_POOL_TOTAL   /* the single measured figure now lives in lv_mock.h, issue #498 */

static char *slurp(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(2); }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = malloc((size_t) n + 1);
    if (!b || fread(b, 1, (size_t) n, f) != (size_t) n) { perror(path); exit(2); }
    b[n] = 0;
    fclose(f);
    return b;
}

/* ------------------------------------------------------------ the states --
 *
 * clock:  panel/main/ui_clock.c build_state()'s six keys, with the clock
 *         running. Every field it writes is written here, in its order.
 * keypad: the calculator's one binding, `readout`, with the digits changing
 *         the way they do while somebody is typing.
 */
static void clock_state(char *out, size_t n, unsigned i)
{
    unsigned s = i % 60, m = (i / 60) % 60, h = (i / 3600) % 24;
    snprintf(out, n,
             "{\"time\":\"%02u:%02u:%02u\",\"ver\":\"firmware 1.4.2\","
             "\"msg\":\"\",\"pct\":%u,\"shown\":0,\"busy\":0}",
             h, m, s, i % 101);
}

static void keypad_state(char *out, size_t n, unsigned i)
{
    snprintf(out, n, "{\"readout\":\"%u\"}", 100000u + i);
}

/* The synthetic wide screen. Its rows bind `row0`..`rowN` and it exists to
 * answer one question the two real documents cannot: does the lookup count
 * grow with the node count, or with the node count squared? Both real screens
 * are small (12 and 38 widgets); the premise this profile was asked to test
 * says a real screen is ~250 nodes, and no document in this tree is. So one
 * is generated, and it is labelled synthetic wherever its numbers appear. */
static void big_state(char *out, size_t n, unsigned i)
{
    snprintf(out, n, "{\"v\":\"%u\"}", i);
}

static const char *g_doc;
static void (*g_state)(char *, size_t, unsigned);
static lumilang_report_t g_rep;
static int g_err_count;

__attribute__((noinline))
static void bench_loop(unsigned iters)
{
    char state[256];
    for (unsigned i = 0; i < iters; i++) {
        g_state(state, sizeof(state), i);
        if (lumilang_load(g_doc, state, &g_rep) != ESP_OK) g_err_count++;
    }
}

static void usage(void)
{
    fprintf(stderr,
            "bench_lumilang --input clock|keypad|big --dir DIR [--iters N] "
            "[--warmup N] [--size WxH] [--dpi N] [--shape rect|round] [--pool BYTES] [--quiet]\n");
    exit(2);
}

/* The panel lumilang is told it draws on: the compiled icons, no insets. */
static void lumilang_setup(int dpi, const char *shape)
{
    lumilang_icons_set(&icons_compiled);
    lumilang_set_dpi(dpi);
    lumilang_set_shape(shape);
    lumilang_set_scale(1.0f);
    lumilang_set_safe_inset(0);
    lumilang_set_bar_inset(0);
}

int main(int argc, char **argv)
{
    const char *input = "clock", *dir = ".", *shape = "rect";
    unsigned iters = 200, warmup = 2;
    size_t pool = POOL_TOTAL;
    int32_t w = 480, h = 320;
    int dpi = 150, quiet = 0;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--input") && i + 1 < argc)       input = argv[++i];
        else if (!strcmp(a, "--dir") && i + 1 < argc)    dir = argv[++i];
        else if (!strcmp(a, "--iters") && i + 1 < argc)  iters = (unsigned) atoi(argv[++i]);
        else if (!strcmp(a, "--warmup") && i + 1 < argc) warmup = (unsigned) atoi(argv[++i]);
        else if (!strcmp(a, "--dpi") && i + 1 < argc)    dpi = atoi(argv[++i]);
        else if (!strcmp(a, "--shape") && i + 1 < argc)  shape = argv[++i];
        else if (!strcmp(a, "--pool") && i + 1 < argc)   pool = (size_t) strtoul(argv[++i], NULL, 0);
        else if (!strcmp(a, "--quiet"))                  quiet = 1;
        else if (!strcmp(a, "--size") && i + 1 < argc) {
            int ww, hh;
            if (sscanf(argv[++i], "%dx%d", &ww, &hh) != 2) usage();
            w = ww; h = hh;
        } else usage();
    }

    char path[1024];
    if (!strcmp(input, "clock")) {
        snprintf(path, sizeof(path), "%s/clock.lumi.json", dir);
        g_state = clock_state;
    } else if (!strcmp(input, "keypad")) {
        snprintf(path, sizeof(path), "%s/keypad.lumi.json", dir);
        g_state = keypad_state;
    } else if (!strcmp(input, "big")) {
        snprintf(path, sizeof(path), "%s/big.lumi.json", dir);
        g_state = big_state;
    } else usage();
    g_doc = slurp(path);

    /* lumilang.c logs a refusal at ERROR and a document that fits logs nothing,
     * so the level only matters if something goes wrong - leave it at WARN
     * unless asked, and never below ERROR, or a refused render would profile
     * as a successful one and say nothing.
     *
     * --quiet therefore means ERROR, not NONE. It exists to keep a profiler's
     * output clean, and ERROR is silent on every run that works; the one run
     * it is not silent on is the one where the number would have been a lie.
     * g_err_count and the non-zero exit still report *that* a render was
     * refused, but only this line says which document and why. */
    if (quiet) esp_log_level_set(NULL, ESP_LOG_ERROR);

    /* A bigger pool than the panel has is only ever passed for the synthetic
     * wide screen, which no 96 KB panel could hold - the point of it is the
     * shape of the lookup count against node count, not whether it fits. */
    lvmock_pool(pool, 256);
    lumilang_set_max_nodes(4000);
    lvmock_boot(w, h);
    lumilang_setup(dpi, shape);

    bench_loop(warmup);

    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    bench_loop(iters);
    clock_gettime(CLOCK_MONOTONIC, &t1);

    double ns = (double) (t1.tv_sec - t0.tv_sec) * 1e9 +
                (double) (t1.tv_nsec - t0.tv_nsec);
    printf("bench_lumilang input=%s %dx%d dpi=%d shape=%s iters=%u "
           "nodes=%d errors=%d %.3f us/render (%.3f ms total)\n",
           input, (int) w, (int) h, dpi, shape, iters, g_rep.nodes,
           g_err_count, ns / iters / 1000.0, ns / 1e6);
    return g_err_count ? 1 : 0;
}
