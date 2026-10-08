/* QEMU TCG plugin: the esp32s3's icache (IBUS 0x42000000) and dcache (DBUS 0x3C000000), LRU, write-back, sized by
 * args from the built sdkconfig. A miss is a PSRAM or flash fill by the guest's own MMU table, re-read every 1 M
 * instructions and at each mark. Lines: M at `mark` calls, P/D/I/G/U at `phase` calls, C per console byte, T series
 * and E at exit. Args: out icache dcache mark phase bucket. Driven by tools/psramtrace.py. */
#include <glib.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <qemu-plugin.h>

QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;

#define DBASE 0x3C000000u
#define IBASE 0x42000000u
#define WIN 0x02000000u
#define PAGE_SHIFT 16
#define NPAGES (WIN >> PAGE_SHIFT)
#define MMU_TABLE 0x600C5000u
#define UART0_FIFO 0x60000000u
#define G_SHIFT 12                       /* per-page histogram granularity: 4 KB */
#define NG (WIN >> G_SHIFT)
#define NHIST 6

typedef struct {
    uint32_t sets, ways, line_shift, set_mask;
    uint32_t *tag;                       /* tag | 1 (valid) ; dirty in a separate array */
    uint8_t *dirty;
    uint64_t *age;
    uint64_t tick;
} cache_t;

typedef struct {
    uint64_t acc, pfill, ffill, wb, last;
    uint64_t hist[NHIST];
} dsite_t;

typedef struct { uint64_t pfill, ffill; } isite_t;

typedef struct { uint32_t n_insns, n_lines; uint32_t lines[]; } tbinfo_t;

static cache_t ic, dc;
static uint32_t mmu[NPAGES];
static uint64_t insns, next_mmu_refresh;      /* insns: refreshed from the inline counter at every TB */
static struct qemu_plugin_scoreboard *sb;
static qemu_plugin_u64 icnt;                   /* executed instructions, per vCPU, inline (exact under retries) */
static uint64_t tot_ipf, tot_iff, tot_dpf, tot_dff, tot_wb, tot_dacc, tot_iacc;
static uint64_t mark_addr, phase_addr, bucket = 240000;
static uint64_t seq;
static FILE *out;
static GHashTable *dsites, *isites;
static uint32_t (*gpage)[3];             /* [NG*2]: [win*NG + idx] -> ifill, dfill, wb (PSRAM only) */
static GArray *series;                   /* uint32 triples: ipf, dpf, wb per bucket */

static void cache_init(cache_t *c, uint32_t size, uint32_t ways, uint32_t line)
{
    c->ways = ways;
    c->line_shift = (uint32_t) __builtin_ctz(line);
    c->sets = size / (ways * line);
    c->set_mask = c->sets - 1;
    c->tag = g_new0(uint32_t, c->sets * ways);
    c->dirty = g_new0(uint8_t, c->sets * ways);
    c->age = g_new0(uint64_t, c->sets * ways);
}

static void mmu_refresh(void)
{
    GByteArray *b = g_byte_array_new();
    if (qemu_plugin_read_memory_vaddr(MMU_TABLE, b, NPAGES * 4) && b->len == NPAGES * 4) {
        memcpy(mmu, b->data, NPAGES * 4);
    }
    g_byte_array_free(b, TRUE);
    next_mmu_refresh = insns + 1000000;
}

/* 1 PSRAM, 0 flash, -1 unmapped; `off` is the offset into the window. */
static int backing(uint32_t off)
{
    uint32_t e = mmu[off >> PAGE_SHIFT];
    if (e & (1u << 14)) return -1;
    return (e >> 15) & 1;
}

static void series_add(int which)
{
    uint64_t b = insns / bucket;
    if (b >= series->len) {
        uint32_t z[3] = { 0, 0, 0 };
        while (series->len <= b) g_array_append_vals(series, z, 1);
    }
    ((uint32_t (*)[3]) (void *) series->data)[b][which]++;
}

/* One line access; returns 1 PSRAM fill, 2 flash fill, 0 hit; *wb set when a dirty PSRAM line was evicted. */
static int cache_access(cache_t *c, uint32_t off, int store, int *wb, uint32_t *wb_off)
{
    uint32_t lineno = off >> c->line_shift;
    uint32_t set = lineno & c->set_mask, tag = (lineno << 1) | 1u;
    uint32_t base = set * c->ways, victim = base;
    *wb = 0;
    c->tick++;
    for (uint32_t w = 0; w < c->ways; w++) {
        if (c->tag[base + w] == tag) {
            c->age[base + w] = c->tick;
            if (store) c->dirty[base + w] = 1;
            return 0;
        }
        if (c->age[base + w] < c->age[victim]) victim = base + w;
    }
    if (c->tag[victim] && c->dirty[victim]) {
        uint32_t vline = c->tag[victim] >> 1;
        *wb_off = vline << c->line_shift;
        *wb = backing(*wb_off) == 1;
    }
    c->tag[victim] = tag;
    c->dirty[victim] = (uint8_t) store;
    c->age[victim] = c->tick;
    return backing(off) == 1 ? 1 : 2;
}

static dsite_t *dsite(uint64_t pc, uint32_t off)
{
    dsite_t *s = g_hash_table_lookup(dsites, GUINT_TO_POINTER((guint) pc));
    if (!s) {
        s = g_new0(dsite_t, 1);
        s->last = off;
        g_hash_table_insert(dsites, GUINT_TO_POINTER((guint) pc), s);
    }
    int64_t d = (int64_t) off - (int64_t) s->last;
    uint64_t ad = (uint64_t) (d < 0 ? -d : d);
    s->hist[ad == 0 ? 0 : ad <= 32 ? 1 : ad <= 128 ? 2 : ad <= 1024 ? 3 : ad <= 65536 ? 4 : 5]++;
    s->last = off;
    s->acc++;
    return s;
}

static void dline(dsite_t *s, uint32_t lo, int store)
{
    int wb;
    uint32_t wb_off = 0;
    int r = cache_access(&dc, lo, store, &wb, &wb_off);
    if (r == 1) {
        s->pfill++;
        tot_dpf++;
        gpage[NG + (lo >> G_SHIFT)][1]++;
        series_add(1);
    } else if (r == 2) {
        s->ffill++;
        tot_dff++;
    }
    if (wb) {
        s->wb++;
        tot_wb++;
        gpage[NG + (wb_off >> G_SHIFT)][2]++;
        series_add(2);
    }
}

static void vcpu_mem(unsigned int vcpu, qemu_plugin_meminfo_t info, uint64_t vaddr, void *udata)
{
    (void) vcpu;
    if (vaddr == UART0_FIFO && qemu_plugin_mem_is_store(info)) {   /* one console byte: aligns the log to insns */
        fprintf(out, "C %" PRIu64 "\n", qemu_plugin_u64_sum(icnt));
        return;
    }
    if (vaddr < DBASE || vaddr >= DBASE + WIN) return;
    uint32_t off = (uint32_t) (vaddr - DBASE), size = 1u << qemu_plugin_mem_size_shift(info);
    dsite_t *s = dsite((uint64_t) (uintptr_t) udata, off);
    tot_dacc++;
    for (uint32_t l = off >> dc.line_shift; l <= (off + size - 1) >> dc.line_shift; l++)
        dline(s, l << dc.line_shift, qemu_plugin_mem_is_store(info));
}

static void vcpu_tb(unsigned int vcpu, void *udata)
{
    (void) vcpu;
    tbinfo_t *t = udata;
    insns = qemu_plugin_u64_sum(icnt);
    if (insns >= next_mmu_refresh) mmu_refresh();
    for (uint32_t i = 0; i < t->n_lines; i++) {
        uint32_t off = t->lines[i];
        int wb;
        uint32_t wb_off;
        tot_iacc++;
        int r = cache_access(&ic, off, 0, &wb, &wb_off);
        if (!r) continue;
        isite_t *s = g_hash_table_lookup(isites, GUINT_TO_POINTER((guint) off));
        if (!s) {
            s = g_new0(isite_t, 1);
            g_hash_table_insert(isites, GUINT_TO_POINTER((guint) off), s);
        }
        if (r == 1) {
            s->pfill++;
            tot_ipf++;
            gpage[off >> G_SHIFT][0]++;
            series_add(0);
        } else {
            s->ffill++;
            tot_iff++;
        }
    }
}

static void on_mark(unsigned int vcpu, void *udata)
{
    (void) vcpu;
    (void) udata;
    insns = qemu_plugin_u64_sum(icnt);
    mmu_refresh();
    fprintf(out, "M %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64
            " %" PRIu64 "\n", seq++, insns, tot_ipf, tot_dpf, tot_wb, tot_iff, tot_dff, tot_iacc, tot_dacc);
}

static void dump_d(gpointer k, gpointer v, gpointer u)
{
    (void) u;
    dsite_t *s = v;
    if (!s->pfill && !s->wb && !s->ffill) return;
    fprintf(out, "D 0x%08x %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64, GPOINTER_TO_UINT(k), s->acc, s->pfill,
            s->ffill, s->wb);
    for (int i = 0; i < NHIST; i++) fprintf(out, " %" PRIu64, s->hist[i]);
    fputc('\n', out);
    s->acc = s->pfill = s->ffill = s->wb = 0;
    memset(s->hist, 0, sizeof s->hist);
}

static void dump_i(gpointer k, gpointer v, gpointer u)
{
    (void) u;
    isite_t *s = v;
    if (!s->pfill && !s->ffill) return;
    fprintf(out, "I 0x%08x %" PRIu64 " %" PRIu64 "\n", IBASE + GPOINTER_TO_UINT(k), s->pfill, s->ffill);
    s->pfill = s->ffill = 0;
}

static void on_phase(unsigned int vcpu, void *udata)
{
    (void) vcpu;
    (void) udata;
    insns = qemu_plugin_u64_sum(icnt);
    mmu_refresh();
    fprintf(out, "P %" PRIu64 " %" PRIu64 "\n", seq, insns);
    g_hash_table_foreach(dsites, dump_d, NULL);
    g_hash_table_foreach(isites, dump_i, NULL);
    for (uint32_t i = 0; i < 2 * NG; i++) {
        if (gpage[i][0] | gpage[i][1] | gpage[i][2]) {
            fprintf(out, "G 0x%08x %u %u %u\n", (i < NG ? IBASE : DBASE) + ((i % NG) << G_SHIFT), gpage[i][0],
                    gpage[i][1], gpage[i][2]);
        }
    }
    memset(gpage, 0, sizeof(*gpage) * 2 * NG);
    for (uint32_t i = 0; i < NPAGES; i++) {
        if (!(mmu[i] & (1u << 14))) fprintf(out, "U 0x%08x %u %u\n", DBASE + (i << PAGE_SHIFT), (mmu[i] >> 15) & 1,
                                          mmu[i] & 0x3fff);
    }
    fflush(out);
}

static void tb_trans(qemu_plugin_id_t id, struct qemu_plugin_tb *tb)
{
    (void) id;
    size_t n = qemu_plugin_tb_n_insns(tb);
    tbinfo_t *t = g_malloc0(sizeof *t + (n + 1) * 2 * sizeof(uint32_t));
    t->n_insns = (uint32_t) n;
    uint32_t prev = UINT32_MAX;
    for (size_t i = 0; i < n; i++) {
        struct qemu_plugin_insn *insn = qemu_plugin_tb_get_insn(tb, i);
        uint64_t va = qemu_plugin_insn_vaddr(insn);
        size_t sz = qemu_plugin_insn_size(insn);
        qemu_plugin_register_vcpu_insn_exec_inline_per_vcpu(insn, QEMU_PLUGIN_INLINE_ADD_U64, icnt, 1);
        if (va == mark_addr) qemu_plugin_register_vcpu_insn_exec_cb(insn, on_mark, QEMU_PLUGIN_CB_NO_REGS, NULL);
        if (va == phase_addr) qemu_plugin_register_vcpu_insn_exec_cb(insn, on_phase, QEMU_PLUGIN_CB_NO_REGS, NULL);
        qemu_plugin_register_vcpu_mem_cb(insn, vcpu_mem, QEMU_PLUGIN_CB_NO_REGS, QEMU_PLUGIN_MEM_RW,
                                         (void *) (uintptr_t) va);
        if (va >= IBASE && va < IBASE + WIN) {
            for (uint64_t a = va; a < va + sz; a += 1) {
                uint32_t l = (uint32_t) ((a - IBASE) >> ic.line_shift);
                if (l != prev) {
                    t->lines[t->n_lines++] = l << ic.line_shift;
                    prev = l;
                }
            }
        }
    }
    qemu_plugin_register_vcpu_tb_exec_cb(tb, vcpu_tb, QEMU_PLUGIN_CB_NO_REGS, t);
}

static void at_exit(qemu_plugin_id_t id, void *p)
{
    (void) id;
    (void) p;
    insns = qemu_plugin_u64_sum(icnt);
    fprintf(out, "E %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64 "\n", insns,
            tot_ipf, tot_dpf, tot_wb, tot_iff, tot_dff, bucket);
    uint32_t (*s)[3] = (void *) series->data;
    for (guint i = 0; i < series->len; i++) {
        if (s[i][0] | s[i][1] | s[i][2]) fprintf(out, "T %u %u %u %u\n", i, s[i][0], s[i][1], s[i][2]);
    }
    fclose(out);
}

static int geom(const char *v, cache_t *c)
{
    unsigned size, ways, line;
    if (sscanf(v, "%u:%u:%u", &size, &ways, &line) != 3 || !size || !ways || !line || (line & (line - 1))) return 0;
    uint32_t sets = size / (ways * line);
    if (!sets || (sets & (sets - 1))) return 0;
    cache_init(c, size, ways, line);
    return 1;
}

QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id, const qemu_info_t *info, int argc, char **argv)
{
    (void) info;
    const char *path = "psramcache.out";
    int ok_i = 0, ok_d = 0;
    for (int i = 0; i < argc; i++) {
        char *eq = strchr(argv[i], '=');
        if (!eq) return -1;
        *eq = 0;
        const char *k = argv[i], *v = eq + 1;
        if (!strcmp(k, "out")) path = v;
        else if (!strcmp(k, "icache")) ok_i = geom(v, &ic);
        else if (!strcmp(k, "dcache")) ok_d = geom(v, &dc);
        else if (!strcmp(k, "mark")) mark_addr = strtoull(v, NULL, 0);
        else if (!strcmp(k, "phase")) phase_addr = strtoull(v, NULL, 0);
        else if (!strcmp(k, "bucket")) bucket = strtoull(v, NULL, 0);
        else {
            fprintf(stderr, "psramcache: unknown arg %s\n", k);
            return -1;
        }
    }
    if (!ok_i || !ok_d || !bucket) {
        fprintf(stderr, "psramcache: icache= and dcache= SIZE:WAYS:LINE are required (from the built sdkconfig)\n");
        return -1;
    }
    out = fopen(path, "w");
    if (!out) return -1;
    fprintf(out, "H icache=%u:%u:%u dcache=%u:%u:%u mark=0x%" PRIx64 " phase=0x%" PRIx64 " bucket=%" PRIu64 "\n",
            ic.sets * ic.ways << ic.line_shift, ic.ways, 1u << ic.line_shift, dc.sets * dc.ways << dc.line_shift,
            dc.ways, 1u << dc.line_shift, mark_addr, phase_addr, bucket);
    for (uint32_t i = 0; i < NPAGES; i++) mmu[i] = 1u << 14;
    dsites = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, g_free);
    isites = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, g_free);
    gpage = g_malloc0(sizeof(*gpage) * 2 * NG);
    series = g_array_new(FALSE, TRUE, sizeof(uint32_t[3]));
    sb = qemu_plugin_scoreboard_new(sizeof(uint64_t));
    icnt = qemu_plugin_scoreboard_u64(sb);
    qemu_plugin_register_vcpu_tb_trans_cb(id, tb_trans);
    qemu_plugin_register_atexit_cb(id, at_exit, NULL);
    return 0;
}
