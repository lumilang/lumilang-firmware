/* @req DEV-21. IDF prints a fault's backtrace to the UART only; this keeps it in RTC memory
 * (survives the panic reset, needs no partition, works across OTA) and publishes it after boot. */
#include "crash_report.h"
#include "panel_wdog.h"

#ifdef ESP_PLATFORM

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_cpu.h"
#include "esp_debug_helpers.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "esp_private/panic_internal.h"
#include "esp_private/system_internal.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#if CONFIG_IDF_TARGET_ARCH_XTENSA
#include "esp_cpu_utils.h"
#include "xtensa_context.h"
#else
#include "riscv/rvruntime-frames.h"
#endif

#define MAGIC (0xFA017ED1u ^ (uint32_t) sizeof(crash_rec_t))   /* a changed layout reads as no record */
#define BT_MAX 16
#define HEALTH_BT 2
#define HEALTH_CAUSE 32
#define SCAN_WORDS 64

typedef struct {
    uint32_t magic, count, pc, up_ms, heap;
    uint32_t bt[BT_MAX];
    uint8_t nbt, kind, scan, shown, reported, reset;   /* reset: esp_reset_reason() of the boot that followed */
    char task[16], cause[80], version[32], elf[17];
    uint32_t stack_pointer;   /* the frame's */
    int32_t stack_left;       /* stack_pointer above the task's stack start: <= 0 had run out (INT32_MIN: no task) */
    uint32_t sum;
} crash_rec_t;

static RTC_NOINIT_ATTR crash_rec_t s_rec;
static int64_t s_boot_us;
static bool s_show;
static bool s_unrecorded;   /* a fault reset that left no record: said once, as "fault":null */
static const char *const KIND[] = { "debug", "iwdt", "twdt", "abort", "fault", "restart" };
#define KIND_RESTART 5   /* a decided restart (DEV-41), after IDF's PANIC_EXCEPTION_FAULT */
_Static_assert(KIND_RESTART > PANIC_EXCEPTION_FAULT, "IDF's exception kinds grew into ours");
static const char *TAG = "crash";
/* The whole record as a line: 16 frames, an 80-byte cause and the version reach ~570 B. Allocated only while a fault
 * is printed or sent, never on the log publisher's 4 KB stack. */
#define LINE_BYTES 640

static uint32_t rec_sum(void)
{
    const uint8_t *p = (const uint8_t *) &s_rec;
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < offsetof(crash_rec_t, sum); i++) {
        h = (h ^ p[i]) * 16777619u;
    }
    return h;
}

static void seal(void)
{
    s_rec.sum = rec_sum();
}

static bool rec_valid(void)
{
    return s_rec.magic == MAGIC && s_rec.sum == rec_sum();
}

/* Bounded copy that keeps the JSON it ends up in valid: quotes, backslashes and controls become '?'. */
static void put_text(char *dst, size_t n, const char *a, const char *b)
{
    size_t at = 0;
    for (const char *s = a ? a : ""; *s && at + 1 < n; s++) {
        dst[at++] = ((unsigned char) *s < ' ' || strchr("\"\\", *s)) ? '?' : *s;
    }
    if (b && at + 3 < n) {
        dst[at++] = ':';
        dst[at++] = ' ';
        put_text(dst + at, n - at, b, NULL);
        return;
    }
    dst[at] = '\0';
}

#if CONFIG_IDF_TARGET_ARCH_XTENSA
static void capture_bt(const void *frame)
{
    const XtExcFrame *x = frame;
    esp_backtrace_frame_t f = { .pc = x->pc, .sp = x->a1, .next_pc = x->a0, .exc_frame = x };
    s_rec.bt[s_rec.nbt++] = esp_cpu_process_stack_pc(f.pc);
    while (s_rec.nbt < BT_MAX && f.next_pc && esp_backtrace_get_next_frame(&f)) {
        s_rec.bt[s_rec.nbt++] = esp_cpu_process_stack_pc(f.pc);
    }
}

/* IDF prints the debug cause from a dump function, not info->description; FreeRTOS's end-of-stack watch is watchpoint 1. */
static bool end_of_stack(const panic_info_t *info)
{
    uint32_t dc;
    asm volatile("rsr.debugcause %0" : "=r"(dc));
    return info->exception == PANIC_EXCEPTION_DEBUG && (dc & XCHAL_DEBUGCAUSE_DBREAK_MASK) && (dc & (1u << 8));
}
#else
static bool end_of_stack(const panic_info_t *info)
{
    (void) info;
    return false;   /* the RISC-V stack guard names itself in info->reason */
}

/* No unwinder on RISC-V without eh_frame: PC, RA, then code addresses found on the stack (may include stale ones). */
static void capture_bt(const void *frame)
{
    const RvExcFrame *r = frame;
    const uint32_t *sp = (const uint32_t *) r->sp;
    s_rec.scan = 1;
    s_rec.bt[s_rec.nbt++] = r->mepc;
    s_rec.bt[s_rec.nbt++] = r->ra;
    for (int i = 0; i < SCAN_WORDS && s_rec.nbt < BT_MAX && esp_ptr_in_dram(sp + i); i++) {
        if (esp_ptr_executable((const void *) sp[i])) {
            s_rec.bt[s_rec.nbt++] = sp[i];
        }
    }
}
#endif

/* What every record says about the run it ends: uptime, heap, version, image. */
static void stamp_run(void)
{
    s_rec.up_ms = (uint32_t) ((esp_timer_get_time() - s_boot_us) / 1000);
    s_rec.heap = (uint32_t) esp_get_free_heap_size();
    put_text(s_rec.version, sizeof(s_rec.version), esp_app_get_description()->version, NULL);
    esp_app_get_elf_sha256(s_rec.elf, sizeof(s_rec.elf));
    seal();
}

static void capture(const panic_info_t *info)
{
    uint32_t count = rec_valid() && !s_rec.reported ? s_rec.count : 0;
    memset(&s_rec, 0, sizeof(s_rec));
    s_rec.count = count + 1;
    bool twdt = esp_reset_reason_get_hint() == ESP_RST_TASK_WDT;
    s_rec.kind = twdt ? PANIC_EXCEPTION_TWDT : g_panic_abort ? PANIC_EXCEPTION_ABORT : info->exception;
    if (twdt) {
        const char *w = panel_wdog_cause();   /* @req DEV-27 */
        put_text(s_rec.cause, sizeof(s_rec.cause), w ? w : "task watchdog; task is the one it interrupted", NULL);
    } else if (end_of_stack(info)) {
        put_text(s_rec.cause, sizeof(s_rec.cause), "stack overflow (end-of-stack watchpoint)", NULL);
    } else if (g_panic_abort && g_panic_abort_details) {
        put_text(s_rec.cause, sizeof(s_rec.cause), g_panic_abort_details, NULL);
    } else {
        put_text(s_rec.cause, sizeof(s_rec.cause), info->reason, info->description);
    }
    s_rec.pc = panic_get_address(info->frame);
    capture_bt(info->frame);
    s_rec.magic = MAGIC;
    seal();
    /* Sealed above before the extras: a nested fault from here on still leaves the backtrace. */
    TaskHandle_t t = xTaskGetCurrentTaskHandleForCore(info->core);
    put_text(s_rec.task, sizeof(s_rec.task), t ? pcTaskGetName(t) : "-", NULL);
#if CONFIG_IDF_TARGET_ARCH_XTENSA
    s_rec.stack_pointer = ((const XtExcFrame *) info->frame)->a1;
#else
    s_rec.stack_pointer = ((const RvExcFrame *) info->frame)->sp;
#endif
    /* A one-frame record from inside the panic's own context save (2026-10-12, square screen) could not say whether
     * the stack had run out; this does. In an interrupt it is the ISR stack's sp, against the interrupted task. */
    StackType_t *stack_start = t ? xTaskGetStackStart(t) : NULL;
    s_rec.stack_left = stack_start ? (int32_t) (s_rec.stack_pointer - (uint32_t) stack_start) : INT32_MIN;
    stamp_run();
}

void crash_report_restart(const char *cause)
{
    uint32_t count = rec_valid() && !s_rec.reported ? s_rec.count : 0;
    memset(&s_rec, 0, sizeof(s_rec));
    s_rec.count = count + 1;
    s_rec.kind = KIND_RESTART;
    s_rec.stack_left = INT32_MIN;
    put_text(s_rec.cause, sizeof(s_rec.cause), cause, NULL);
    put_text(s_rec.task, sizeof(s_rec.task), pcTaskGetName(NULL), NULL);
    s_rec.magic = MAGIC;
    stamp_run();
    esp_restart();
}

void __real_esp_panic_handler(panic_info_t *info);

/* Linked in by -Wl,--wrap (main/CMakeLists.txt); runs before IDF prints and reboots. */
void __wrap_esp_panic_handler(panic_info_t *info)
{
    static bool s_in;
    if (!s_in) {
        s_in = true;
        capture(info);
    }
    __real_esp_panic_handler(info);
}

/* Takes snprintf's return: advances *at past what it wrote, or says it did not fit. */
static bool fits(int w, size_t n, size_t *at)
{
    if (w < 0 || (size_t) w >= n - *at) {
        return false;
    }
    *at += (size_t) w;
    return true;
}

/* The record as one JSON object; 0 if it does not fit. */
static size_t fault_json(char *out, size_t n, bool full)
{
    size_t at = 0;
    unsigned nbt = full || s_rec.nbt < HEALTH_BT ? s_rec.nbt : HEALTH_BT;
    bool ok = fits(snprintf(out + at, n - at, "{\"kind\":\"%s\",\"cause\":\"%.*s\",\"task\":\"%s\",\"pc\":\"0x%08" PRIx32 "\",\"bt\":[",
                  s_rec.kind < sizeof(KIND) / sizeof(KIND[0]) ? KIND[s_rec.kind] : "?",
                  full ? (int) sizeof(s_rec.cause) : HEALTH_CAUSE, s_rec.cause, s_rec.task, s_rec.pc), n, &at);
    for (unsigned i = 0; ok && i < nbt; i++) {
        ok = fits(snprintf(out + at, n - at, "%s\"0x%08" PRIx32 "\"", i ? "," : "", s_rec.bt[i]), n, &at);
    }
    if (ok && full) {
        ok = fits(snprintf(out + at, n - at, "]%s,\"sp\":\"0x%08" PRIx32 "\",\"stk_left\":%" PRId32 ",\"up_ms\":%" PRIu32
                 ",\"heap\":%" PRIu32 ",\"count\":%" PRIu32 ",\"version\":\"%s\",\"elf\":\"%s\"}",
                 s_rec.scan ? ",\"scan\":true" : "", s_rec.stack_pointer, s_rec.stack_left, s_rec.up_ms, s_rec.heap, s_rec.count,
                 s_rec.version, s_rec.elf), n, &at);
    } else if (ok) {
        ok = fits(snprintf(out + at, n - at, "]}"), n, &at);
    }
    return ok ? at : 0;
}

/* `prefix`, then the record as JSON; 0 if it does not fit. */
static size_t with_prefix(char *out, size_t n, const char *prefix, bool full)
{
    size_t at = 0;
    if (!fits(snprintf(out, n, "%s", prefix), n, &at)) {
        return 0;
    }
    size_t w = fault_json(out + at, n - at, full);
    return w ? at + w : 0;
}

static bool fault_line(char *out, size_t n)
{
    char pre[32];
    snprintf(pre, sizeof(pre), "fault: {\"reset\":%d,\"fault\":", s_rec.reset);
    size_t at = with_prefix(out, n, pre, true);
    return at && fits(snprintf(out + at, n - at, "}"), n, &at);
}

#ifdef PANEL_CRASH_TEST
/* Test builds only (PANEL_CRASH_TEST): CRASH fault|abort|assert|overflow|twdt resets the panel on purpose. */
#include "esp_task_wdt.h"

/* Weak: cap_control is in an image only when its set composes it (any set with a transport does). */
bool cap_control_register(const char *prefix, bool (*fn)(const char *line)) __attribute__((weak));

static int __attribute__((noinline)) deep(int n)
{
    volatile char pad[32];   /* every byte written, so no frame steps over the end-of-stack watchpoint */
    for (size_t i = 0; i < sizeof(pad); i++) {
        pad[i] = (char) n;
    }
    return n < 100000 ? deep(n + 1) + pad[n % sizeof(pad)] : 0;
}

static void crash_task(void *arg)
{
    if (arg) {
        esp_task_wdt_add(NULL);
        for (;;) {
        }
    }
    deep(0);
    vTaskDelete(NULL);
}

static bool crash_verb(const char *line)
{
    const char *how = line + 5;
    while (*how == ' ') {
        how++;
    }
    printf("@@CRASH %s\n", how);
    fflush(stdout);
    if (!strcmp(how, "fault")) {
        *(volatile int *) 0 = 1;
    } else if (!strcmp(how, "abort")) {
        abort();
    } else if (!strcmp(how, "assert")) {
        extern void panel_lv_assert_fail(void);   /* lvhook/lv_assert_hook.c */
        panel_lv_assert_fail();
    } else if (!strcmp(how, "twdt")) {
        esp_task_wdt_config_t c = { .timeout_ms = 2000, .idle_core_mask = (1 << CONFIG_FREERTOS_NUMBER_OF_CORES) - 1,
                                    .trigger_panic = true };
        if (esp_task_wdt_reconfigure(&c) != ESP_OK) {
            esp_task_wdt_init(&c);
        }
        xTaskCreate(crash_task, "crashtest", 2048, (void *) 1, 1, NULL);
    } else if (!strcmp(how, "overflow")) {
        xTaskCreate(crash_task, "crashtest", 2048, NULL, 1, NULL);
    }
    return true;
}
#endif

void crash_report_init(void)
{
    s_boot_us = esp_timer_get_time();
#ifdef PANEL_CRASH_TEST
    if (cap_control_register) {
        cap_control_register("CRASH", crash_verb);
    }
#endif
    if (rec_valid() && !s_rec.shown) {
        s_show = true;
        s_rec.shown = 1;
        s_rec.reset = (uint8_t) esp_reset_reason();
        seal();
        char *line = malloc(LINE_BYTES);
        if (line && fault_line(line, LINE_BYTES)) {
            ESP_LOGW(TAG, "%s", line);
        }
        free(line);
    }
    s_unrecorded = !s_show && reset_was_fault(esp_reset_reason());
}

size_t crash_report_health(char *out, size_t n)
{
    return s_show && rec_valid() ? with_prefix(out, n, ",\"fault\":", false) : 0;
}

void crash_report_publish(bool (*send)(const char *line))
{
    bool unreported = rec_valid() && !s_rec.reported;
    char *line = unreported || s_unrecorded ? malloc(LINE_BYTES) : NULL;   /* NULL: tried again on the next connect */
    if (!line) {
        return;
    }
    if (unreported) {
        if (fault_line(line, LINE_BYTES) && send(line)) {
            s_rec.reported = 1;
            seal();
        }
    } else {
        snprintf(line, LINE_BYTES, "fault: {\"reset\":%d,\"fault\":null}", (int) esp_reset_reason());
        s_unrecorded = !send(line);
    }
    free(line);
}

#else  /* !ESP_PLATFORM: the host tier has no panic handler to wrap. */

void crash_report_init(void) {}
size_t crash_report_health(char *out, size_t n) { (void) out; (void) n; return 0; }
void crash_report_publish(bool (*send)(const char *line)) { (void) send; }

#endif
