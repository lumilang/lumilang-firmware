/* tools/parsebench.py's QEMU bench: the device's document parse (plug_doc begin/feed/end in 640 B pieces, the path a
 * streamed document takes) and the keyword lookups, each counted in retired instructions (minstret, or the xtensa
 * ICOUNT), the minimum of `reps` runs. Linked only through PANEL_DEBUG_MODULES and wrapping app_main (wrap/): a debug
 * image, never a release one. The bundle is written into raw flash by the driver. @req MEA-3 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_flash.h"
#include "esp_system.h"
#include "spi_flash_mmap.h"
#include "lumilang.h"
#include "lumilang_ids.h"
#include "lumilang_icons.h"
#include "luminode.h"
#include "plug.h"
#include "plug_doc.h"
#include "images/icons_compiled.h"
#include "../bench_support.h"

#if CONFIG_IDF_TARGET_ARCH_RISCV
#define BUNDLE_OFFSET 0x250000u   /* past the QEMU table's `storage` (panel/partitions.qemu.csv); parsebench.py */
#else
#define BUNDLE_OFFSET 0x800000u
#endif
#define OUT(...) do { printf(__VA_ARGS__); fflush(stdout); } while (0)
#define PIECE 640   /* host_render.c's DOC_PIECE: what a board's broker hands over */

void parse_bench_register(void) {}   /* kept by the -u panel/main/CMakeLists.txt adds for each debug module */

static int s_repeats = 5;
static const char *s_cursor;
static const char *next_field(void)
{
    const char *field = s_cursor;
    s_cursor += strlen(field) + 1;
    return field;
}

static const char *s_text;
static size_t s_length;
static plug_doc_err_t s_error;
static plug_doc_t *s_doc;
static luminode_doc_t *s_whole;
static luminode_err_t s_whole_error;
static volatile uint32_t s_sink;

__attribute__((noinline, noipa)) static void bench_stream(void)
{
    plug_doc_reader_t *reader = plug_doc_luminode_ops.begin(true);
    bool going = reader != NULL;
    for (size_t at = 0; going && at < s_length; at += PIECE)
        going = plug_doc_luminode_ops.feed(reader, s_text + at, s_length - at < PIECE ? s_length - at : PIECE);
    s_error = (plug_doc_err_t) { "ok", 0, 0 };
    s_doc = reader ? plug_doc_luminode_ops.end(reader, &s_error) : NULL;
}

__attribute__((noinline, noipa)) static void bench_whole(void)
{
    s_whole = luminode_parse_document_at(s_text, s_length, &s_whole_error, NULL);
}

/* plug_doc's per-byte fingerprint alone (FNV-1a, 64 bit): what a 32-bit core pays for it. */
__attribute__((noinline, noipa)) static void bench_fingerprint(void)
{
    uint64_t fingerprint = 14695981039346656037ULL;
    for (size_t at = 0; at < s_length; at++) fingerprint = (fingerprint ^ (unsigned char) s_text[at]) * 1099511628211ULL;
    s_sink = (uint32_t) fingerprint;
}

/* The byte loop of luminode_stream_feed with nothing behind it: the cost of calling a per-byte function. */
__attribute__((noinline, noipa)) static int byte_stub(const char *bytes, size_t count) { return (int) (bytes[0] + count); }

__attribute__((noinline, noipa)) static void bench_loop(void)
{
    uint32_t sum = 0;
    for (size_t at = 0; at < s_length; at++) sum += (uint32_t) byte_stub(s_text + at, s_length - at);
    s_sink = sum;
}

static void run_document(const char *name)
{
    uint32_t best = UINT32_MAX, worst = 0, whole_best = UINT32_MAX, lumip_best = UINT32_MAX, loop_best = UINT32_MAX;
    unsigned nodes = 0, pool = 0, chunks = 0;
    const char *why = "ok";
    for (int run = 0; run < s_repeats; run++) {
        uint32_t start = region_open();
        bench_stream();
        uint32_t used = region_close(start, "PB", "the stream parse");
        if (used < best) best = used;
        if (used > worst) worst = used;
        if (s_doc) {
            uint64_t fingerprint;
            size_t length;
            luminode_doc_t *tree = plug_doc_unwrap(s_doc, &fingerprint, &length);
            nodes = tree->n;
            pool = tree->text_len;
            chunks = tree->node_chunks;
            luminode_free(tree);
            s_doc = NULL;
            why = "ok";
        } else why = s_error.why;
    }
    for (int run = 0; run < s_repeats; run++) {
        uint32_t start = region_open();
        bench_whole();
        uint32_t used = region_close(start, "PB", "the whole parse");
        if (used < whole_best) whole_best = used;
        luminode_free(s_whole);
        s_whole = NULL;
    }
    for (int run = 0; run < s_repeats; run++) {
        uint32_t start = region_open();
        bench_fingerprint();
        uint32_t used = region_close(start, "PB", "the fingerprint");
        if (used < lumip_best) lumip_best = used;
        start = region_open();
        bench_loop();
        used = region_close(start, "PB", "the byte loop");
        if (used < loop_best) loop_best = used;
    }
    OUT("@@PB DOC {\"name\":\"%s\",\"len\":%u,\"why\":\"%s\",\"stream\":%lu,\"worst\":%lu,\"whole\":%lu,\"fp\":%lu,"
        "\"loop\":%lu,\"nodes\":%u,\"pool\":%u,\"node_chunks\":%u}\n",
        name, (unsigned) s_length, why, (unsigned long) best, (unsigned long) worst, (unsigned long) whole_best,
        (unsigned long) lumip_best, (unsigned long) loop_best, nodes, pool, chunks);
}

/* ---- keyword lookups. keys: (u8 length, bytes)... ; values: (u8 key length, key, u16 length, value)... ----
 * A variant under test (a candidate lookup, linked as one more debug module) is one more row of this table. */
static const struct { const char *name; int (*key)(const char *, unsigned); int (*classify)(int, const char *, unsigned); } s_variants[] = {
    {"main", lumilang_key_id, lumilang_classify},
};
typedef struct { const char *key, *value; uint16_t key_length, value_length; int key_id; } lookup_t;
static lookup_t *s_lookups;
static size_t s_lookup_count;

enum { STUB = -1 };   /* the variant that only calls an empty function, to take the cost of the loop away */

__attribute__((noinline, noipa)) static int call_stub(const char *span, unsigned length) { return (int) (span[0] + length); }
__attribute__((noinline, noipa)) static int classify_stub(int key, const char *span, unsigned length) { return (int) (span[0] + length + key); }

/* One pass over the stream through variant `variant`, asked for keys or for values. */
__attribute__((noinline, noipa)) static uint32_t lookup_pass(bool values, int variant)
{
    uint32_t sum = 0;
    for (size_t index = 0; index < s_lookup_count; index++) {
        const lookup_t *entry = &s_lookups[index];
        if (values) {
            sum += (uint32_t) (variant == STUB ? classify_stub(entry->key_id, entry->value, entry->value_length)
                                               : s_variants[variant].classify(entry->key_id, entry->value, entry->value_length));
        } else {
            sum += (uint32_t) (variant == STUB ? call_stub(entry->key, entry->key_length) : s_variants[variant].key(entry->key, entry->key_length));
        }
    }
    return sum;
}

static uint32_t least_instructions(bool values, int variant)
{
    uint32_t least = UINT32_MAX;
    for (int run = 0; run < s_repeats; run++) {
        uint32_t start = region_open();
        s_sink = lookup_pass(values, variant);
        uint32_t used = region_close(start, "PB", "a lookup pass");
        if (used < least) least = used;
    }
    return least;
}

/* The stream decoded into s_lookups, then counted through every variant. A value is classified only under a known key, as
 * on_string() asks. */
static void run_lookups(bool values, const char *name, const char *payload, size_t count)
{
    free(s_lookups);
    s_lookups = malloc(count * sizeof *s_lookups);
    s_lookup_count = 0;
    const unsigned char *at = (const unsigned char *) payload;
    for (size_t index = 0; index < count; index++) {
        lookup_t entry = { .value = "", .value_length = 0 };
        entry.key_length = *at++;
        entry.key = (const char *) at;
        at += entry.key_length;
        if (values) {
            entry.value_length = (uint16_t) (at[0] | at[1] << 8);
            entry.value = (const char *) at + 2;
            at += 2 + entry.value_length;
        }
        entry.key_id = lumilang_key_id(entry.key, entry.key_length);
        if (!values || entry.key_id > LUMIK_UNKNOWN) s_lookups[s_lookup_count++] = entry;
    }
    uint32_t stub = least_instructions(values, STUB);
    for (size_t variant = 0; variant < sizeof s_variants / sizeof *s_variants; variant++)
        OUT("@@PB %s {\"name\":\"%s\",\"variant\":\"%s\",\"strings\":%u,\"calls\":%u,\"instr\":%lu,\"stub\":%lu}\n", values ? "VALUES" : "KEYS",
            name, s_variants[variant].name, (unsigned) count, (unsigned) s_lookup_count,
            (unsigned long) least_instructions(values, (int) variant), (unsigned long) stub);
}

static void bench(const char *bundle)
{
    s_cursor = bundle;
    if (strcmp(next_field(), "PB1")) {
        OUT("@@PB FATAL {\"why\":\"no bundle at flash offset 0x%x\"}\n", (unsigned) BUNDLE_OFFSET);
        return;
    }
    int entries = 0;
    sscanf(next_field(), "reps=%d entries=%d", &s_repeats, &entries);
    lumilang_icons_set(&icons_compiled);   /* as the panel's boot: the fold and the packing of points are set here */
    OUT("@@PB BAND {\"target\":\"%s\",\"reps\":%d,\"entries\":%d,\"int_free\":%u}\n", CONFIG_IDF_TARGET, s_repeats, entries,
        (unsigned) heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    for (int entry = 0; entry < entries; entry++) {
        const char *kind = next_field(), *name = next_field();
        size_t count = (size_t) atoi(next_field());
        if (!strcmp(kind, "doc")) {
            s_text = next_field();
            s_length = strlen(s_text);
            run_document(name);
        } else {
            size_t bytes = (size_t) atoi(next_field());   /* the payload holds NULs, so it is skipped by its length */
            const char *payload = s_cursor;
            s_cursor += bytes + 1;
            run_lookups(strcmp(kind, "keys") != 0, name, payload, count);
        }
    }
    OUT("@@PB DONE {\"entries\":%d,\"stack_free\":%u}\n", entries, (unsigned) uxTaskGetStackHighWaterMark(NULL));
}

static void bench_task(void *parameter)
{
    (void) parameter;
    const char *bundle = bundle_map(BUNDLE_OFFSET, "PB");
    bench(bundle);
    fflush(stdout);
    esp_restart();   /* QEMU runs with -no-reboot, so a finished bench ends the emulator */
}

BENCH_BOOT(bench_task, "parsebench", 16384)
