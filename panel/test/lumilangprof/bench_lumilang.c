/* A driver that calls lumilang_load() in a loop, and nothing else; usage() lists
 * its flags. It links what panel/test/test_lumilang_algo.c links (lumilang.c and the
 * fake LVGL in panel/test/lvmock/) and asserts nothing.
 *
 * The state changes on every iteration, on purpose: lumilang_load() returns the
 * previous report when document, state and geometry are unchanged, so a
 * constant state would measure a strcmp and call it a render.
 *
 * The measured loop is bench_loop(), kept noinline so that `valgrind
 * --tool=callgrind --toggle-collect=bench_loop` leaves the warm-up, the file
 * reads and lvmock's boot out of the numbers.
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

struct options {
    const char *input, *dir, *shape;
    unsigned iterations, warmup;
    size_t pool;
    int32_t width, height;
    int dpi, quiet;
};

/* The value after option `name` at argv[*index], taken; NULL when argv[*index] is another option or has none. */
static const char *option_value(int argc, char **argv, int *index, const char *name)
{
    if (strcmp(argv[*index], name) != 0 || *index + 1 >= argc) return NULL;
    return argv[++*index];
}

static void parse_options(int argc, char **argv, struct options *options)
{
    for (int index = 1; index < argc; index++) {
        const char *value;
        if ((value = option_value(argc, argv, &index, "--input")))       options->input = value;
        else if ((value = option_value(argc, argv, &index, "--dir")))    options->dir = value;
        else if ((value = option_value(argc, argv, &index, "--iters")))  options->iterations = (unsigned) atoi(value);
        else if ((value = option_value(argc, argv, &index, "--warmup"))) options->warmup = (unsigned) atoi(value);
        else if ((value = option_value(argc, argv, &index, "--dpi")))    options->dpi = atoi(value);
        else if ((value = option_value(argc, argv, &index, "--shape")))  options->shape = value;
        else if ((value = option_value(argc, argv, &index, "--pool")))   options->pool = (size_t) strtoul(value, NULL, 0);
        else if (!strcmp(argv[index], "--quiet"))                        options->quiet = 1;
        else if ((value = option_value(argc, argv, &index, "--size"))) {
            int width, height;
            if (sscanf(value, "%dx%d", &width, &height) != 2) usage();
            options->width = width;
            options->height = height;
        } else usage();
    }
}

static const struct {
    const char *input, *file;
    void (*state)(char *, size_t, unsigned);
} INPUTS[] = {
    { "clock",  "clock.lumi.json",  clock_state },
    { "keypad", "keypad.lumi.json", keypad_state },
    { "big",    "big.lumi.json",    big_state },
};

/* Writes the input's document path and sets g_state; an unknown input is a usage error. */
static void select_input(const struct options *options, char *path, size_t path_size)
{
    for (size_t index = 0; index < sizeof INPUTS / sizeof *INPUTS; index++) {
        if (strcmp(options->input, INPUTS[index].input) != 0) continue;
        snprintf(path, path_size, "%s/%s", options->dir, INPUTS[index].file);
        g_state = INPUTS[index].state;
        return;
    }
    usage();
}

int main(int argc, char **argv)
{
    struct options options = {
        .input = "clock", .dir = ".", .shape = "rect", .iterations = 200, .warmup = 2,
        .pool = POOL_TOTAL, .width = 480, .height = 320, .dpi = 150,
    };
    parse_options(argc, argv, &options);

    char path[1024];
    select_input(&options, path, sizeof(path));
    g_doc = slurp(path);

    /* lumilang.c logs a refusal at ERROR and a document that fits logs nothing, so
     * --quiet means ERROR, not NONE: a refused render must not profile as a
     * successful one and say nothing. g_err_count and the exit code report that
     * a render was refused; only this line says which document and why. */
    if (options.quiet) esp_log_level_set(NULL, ESP_LOG_ERROR);

    /* A bigger pool than the panel has is only ever passed for the synthetic
     * wide screen, which no 96 KB panel could hold - the point of it is the
     * shape of the lookup count against node count, not whether it fits. */
    lvmock_pool(options.pool, 256);
    lumilang_set_max_nodes(4000);
    lvmock_boot(options.width, options.height);
    lumilang_setup(options.dpi, options.shape);

    bench_loop(options.warmup);

    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    bench_loop(options.iterations);
    clock_gettime(CLOCK_MONOTONIC, &t1);

    double ns = (double) (t1.tv_sec - t0.tv_sec) * 1e9 +
                (double) (t1.tv_nsec - t0.tv_nsec);
    printf("bench_lumilang input=%s %dx%d dpi=%d shape=%s iters=%u "
           "nodes=%d errors=%d %.3f us/render (%.3f ms total)\n",
           options.input, (int) options.width, (int) options.height, options.dpi, options.shape,
           options.iterations, g_rep.nodes, g_err_count, ns / options.iterations / 1000.0, ns / 1e6);
    return g_err_count ? 1 : 0;
}
