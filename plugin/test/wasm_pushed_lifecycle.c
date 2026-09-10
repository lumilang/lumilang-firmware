/* @req PLG-48 @req PLG-49 @req PLG-50
 *
 * The install -> load -> run -> uninstall round trip, host-tier, cycled and
 * leak-checked.
 *
 * A module's bytes, written through PluginFS's real allocator
 * (panel/test/pluginfs_mock.c's backend - real flash needs ESP_PLATFORM and
 * either a real board or QEMU with LAB-15's storage partition, neither
 * reachable here), read back exactly the way PLG-46's receiver and PLG-50's
 * loader do, opened and run through the real WAMR interpreter (cap_wasm.h,
 * unfaked - the same cap_wasm_open()/_call_*()/_close() sequence
 * wasm_host.c's own ensure()/view()/stop() make), then removed. Cycled
 * repeatedly - install/load/run/uninstall once and never again is not the
 * claim a board pushed to more than once needs proven - with live()
 * bracketing every cycle: a push that leaks a module's worth of RAM per
 * push is a board that falls over after enough of them, not a bug one pass
 * would ever show.
 *
 * What this does not prove, and why nothing here tries to: panel_plug_mqtt.c's
 * own MQTT wire parsing (do_begin/do_data/do_end/do_remove) and the real
 * esp_partition_* backend (PLG-44) are ESP_PLATFORM-only, reachable at the
 * QEMU tier (LAB-15) or on glass - not at this one. wasm_host.c's own
 * single-slot swap bookkeeping (s_bytes/s_swap, deferred to the plugin's
 * next view()) is exercised directly here rather than through
 * wasm_host_module() itself: that function's fallback path references an
 * embedded module blob only a real ESP-IDF EMBED_FILES build produces, so
 * this driver makes the same cap_wasm.h calls wasm_host_module()'s own
 * ensure() makes instead of linking wasm_host.c's translation unit.
 *
 * usage: wasm_pushed_lifecycle <module.wasm> [cycles]
 */
#include <malloc.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_wasm.h"
#include "pluginfs.h"
#include "pluginfs_mock.h"

#define MODULE_STACK 8192
#define MODULE_HEAP  0
#define DEFAULT_CYCLES 5
#define MOCK_BLOCKS 64
#define PUSHED_ID "pushed"

static int s_pass, s_fail;

static void ok(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    printf("ok   ");
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
    s_pass++;
}

static void bad(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    printf("FAIL ");
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
    s_fail++;
}

/* live() byte counter - see plugin/test/wasm_conformance.c's own header for
 * why counted allocations, not mallinfo2(): a chunk left in malloc's
 * per-thread cache after a free reads as still-allocated to mallinfo2()
 * and is not a leak. Duplicated rather than shared: harness.py links each
 * host driver as its own translation unit, with its own --wrap link flags
 * bound to this file's own __wrap_* symbols. */
static size_t s_live;

void *__real_malloc(size_t n);
void *__real_calloc(size_t n, size_t m);
void *__real_realloc(void *p, size_t n);
void __real_free(void *p);

void *__wrap_malloc(size_t n)
{
    void *p = __real_malloc(n);
    if (p) { s_live += malloc_usable_size(p); }
    return p;
}

void *__wrap_calloc(size_t n, size_t m)
{
    void *p = __real_calloc(n, m);
    if (p) { s_live += malloc_usable_size(p); }
    return p;
}

void *__wrap_realloc(void *p, size_t n)
{
    size_t was = p ? malloc_usable_size(p) : 0;
    void *q = __real_realloc(p, n);
    if (q) { s_live += malloc_usable_size(q) - was; }
    return q;
}

void __wrap_free(void *p)
{
    if (p) { s_live -= malloc_usable_size(p); }
    __real_free(p);
}

static size_t live(void) { return s_live; }

static uint8_t *read_file(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) { return NULL; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0) { fclose(f); return NULL; }
    uint8_t *b = malloc((size_t) n);
    if (b && fread(b, 1, (size_t) n, f) != (size_t) n) { free(b); b = NULL; }
    fclose(f);
    if (b) { *len = (size_t) n; }
    return b;
}

/* Install: the same write session PLG-46's do_begin/do_data/do_end drive,
 * one chunk. */
static bool do_install(pluginfs_t *fs, const uint8_t *mod, size_t mlen, int n)
{
    pluginfs_write_handle_t *h = NULL;
    pluginfs_err_t rc = pluginfs_write_begin(fs, PUSHED_ID, PUSHED_ID ".wasm",
                                              (uint32_t) mlen, "1", NULL,
                                              NULL, NULL, &h);
    if (rc != PLUGINFS_OK) {
        bad("cycle %d: write_begin refused (%d)", n, (int) rc);
        return false;
    }
    rc = pluginfs_write_chunk(fs, h, mod, (uint32_t) mlen);
    if (rc != PLUGINFS_OK) {
        bad("cycle %d: write_chunk refused (%d)", n, (int) rc);
        pluginfs_write_abort(fs, h);
        return false;
    }
    rc = pluginfs_write_end(fs, h);
    if (rc != PLUGINFS_OK) {
        bad("cycle %d: write_end refused (%d)", n, (int) rc);
        return false;
    }
    if (pluginfs_find(fs, PUSHED_ID) == NULL) {
        bad("cycle %d: installed, but pluginfs_find() sees nothing", n);
        return false;
    }
    return true;
}

/* Load and run: the same read PLG-50's do_end() makes, into a buffer this
 * function owns for exactly as long as the app built from it is open -
 * wasm_host_module()'s own "the caller's bytes have to outlive the
 * override" contract, honoured here by construction rather than by a swap
 * deferred to a later call - then the same open/init/view/stop/close
 * sequence wasm_host.c's own ensure()/view()/stop() make. */
static bool do_load_and_run(pluginfs_t *fs, size_t mlen, int n)
{
    uint8_t *buf = malloc(mlen);
    if (buf == NULL || pluginfs_read(fs, PUSHED_ID, buf, (uint32_t) mlen) != PLUGINFS_OK) {
        bad("cycle %d: read-back failed", n);
        free(buf);
        return false;
    }

    cap_wasm_app_t *app = cap_wasm_open(buf, mlen, MODULE_STACK, MODULE_HEAP);
    bool init_ok = false;
    int32_t init_rc = app ? cap_wasm_call_int(app, "plug_init", &init_ok) : -1;
    const char *doc = (app && init_ok && init_rc == 0)
                           ? cap_wasm_call_text(app, "plug_view") : NULL;
    bool ran = app != NULL && init_ok && init_rc == 0 && doc != NULL;
    if (app) {
        cap_wasm_call_void(app, "plug_stop");
        cap_wasm_close(app);
    }
    free(buf);
    if (!ran) {
        bad("cycle %d: the module did not open, init or answer plug_view", n);
        return false;
    }
    return true;
}

/* Uninstall: PLG-48's own contract, checked from the other end too - not
 * just that remove() answers OK, but that the id is actually gone. */
static bool do_uninstall(pluginfs_t *fs, int n)
{
    pluginfs_err_t rc = pluginfs_remove(fs, PUSHED_ID);
    if (rc != PLUGINFS_OK) {
        bad("cycle %d: remove refused (%d)", n, (int) rc);
        return false;
    }
    if (pluginfs_find(fs, PUSHED_ID) != NULL) {
        bad("cycle %d: removed, but pluginfs_find() still sees it", n);
        return false;
    }
    return true;
}

/* One install -> load -> run -> uninstall pass. Caller checks live() before
 * and after. */
static bool one_cycle(pluginfs_t *fs, const uint8_t *mod, size_t mlen, int n)
{
    return do_install(fs, mod, mlen, n)
        && do_load_and_run(fs, mlen, n)
        && do_uninstall(fs, n);
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: wasm_pushed_lifecycle <module.wasm> [cycles]\n");
        return 2;
    }
    int cycles = argc > 2 ? atoi(argv[2]) : DEFAULT_CYCLES;

    size_t mlen = 0;
    uint8_t *mod = read_file(argv[1], &mlen);
    if (!mod) {
        fprintf(stderr, "wasm_pushed_lifecycle: could not read %s\n", argv[1]);
        return 2;
    }

    pluginfs_mock_t m;
    pluginfs_mock_init(&m, MOCK_BLOCKS);
    pluginfs_mock_backend(&m);   /* fills in m.backend, bound to this mock */
    pluginfs_t fs;
    if (pluginfs_format(&m.backend, MOCK_BLOCKS) != PLUGINFS_OK
        || pluginfs_mount(&fs, &m.backend, MOCK_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT,
                          &pluginfs_mock_digest) != PLUGINFS_OK) {
        bad("mount: could not format/mount the mock backend");
        pluginfs_mock_free(&m);
        free(mod);
        printf("%d/%d\n", s_pass, s_pass + s_fail);
        return 1;
    }

    /* Warmed up once first, same reasoning wasm_conformance.c's own "ram"
     * check uses: the first cap_wasm_open() of a process fills caches
     * inside the runtime that are not this module's, or this test's, cost.
     * The baseline every cycle is judged against is taken after this. */
    if (one_cycle(&fs, mod, mlen, 0)) {
        s_pass--;   /* the warm-up pass is not one of the counted cycles */
    } else {
        s_fail--;
    }
    size_t baseline = live();

    for (int i = 1; i <= cycles; i++) {
        if (!one_cycle(&fs, mod, mlen, i)) {
            continue;
        }
        size_t after = live();
        if (after != baseline) {
            bad("cycle %d: %ld byte(s) not returned after teardown "
                "(baseline %zu, now %zu)",
                i, (long) (after - baseline), baseline, after);
        } else {
            ok("cycle %d: install -> load -> run -> uninstall, %zu bytes, "
               "no growth", i, mlen);
        }
    }

    pluginfs_mock_free(&m);
    free(mod);
    printf("%d/%d\n", s_pass, s_pass + s_fail);
    return s_fail ? 1 : 0;
}
