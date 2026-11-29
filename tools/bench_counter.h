#pragma once
/* Retired instructions in a measured region, for every QEMU bench (bench_support.h's, benchmarks/arc-scale, panel/test):
 * a debug image, never a release one. @req MEA-3 */
#include <stdint.h>
#include <stdio.h>
#include "sdkconfig.h"
#include "esp_system.h"

/* Instructions retired: `minstret` on riscv, and on xtensa the debug ICOUNT, which CCOUNT is not (it counts cycles of QEMU's
 * clock). ICOUNT counts only between region_open() and region_close(), at level 15 so every instruction counts there. */
static inline uint32_t counter(void)
{
    uint32_t value;
#if CONFIG_IDF_TARGET_ARCH_RISCV
    __asm__ volatile("csrr %0, minstret" : "=r"(value));
#else
    __asm__ volatile("rsr.icount %0" : "=a"(value));
#endif
    return value;
}

#if !CONFIG_IDF_TARGET_ARCH_RISCV
#include "xtensa/config/core.h"
#if CONFIG_ESP_SYSTEM_GDBSTUB_RUNTIME
#error "xt_debugexception below calls _xt_panic, which the runtime gdbstub replaces"
#endif
_Static_assert(XCHAL_DEBUGLEVEL == 6 && XCHAL_DEBUGCAUSE_ICOUNT_SHIFT == 0, "xt_debugexception below names level 6 and bit 0");
/* ICOUNT raises a debug exception at 2^32 - 1, and IDF's panic, running below level 15, re-raises it on every instruction:
 * this replaces IDF's weak handler, disarms the counter for region_close() to report, and hands other causes to the panic. */
__asm__(".section .iram1.bench_debug,\"ax\"\n .global xt_debugexception\n .type xt_debugexception,@function\n .align 4\n"
        "xt_debugexception:\n rsr.debugcause a0\n bbci a0, 0, 1f\n movi a0, 0\n wsr.icountlevel a0\n isync\n rsr.excsave6 a0\n rfi 6\n"
        "1:\n movi a0, 1\n wsr.exccause a0\n rsr.epc6 a0\n wsr.epc1 a0\n rsr.excsave6 a0\n wsr.excsave1 a0\n call0 _xt_panic\n"
        " .previous");
#endif

static inline uint32_t region_open(void)
{
#if !CONFIG_IDF_TARGET_ARCH_RISCV
    __asm__ volatile("movi a2, 0\n wsr.icount a2\n movi a2, 15\n wsr.icountlevel a2\n isync" ::: "a2");
#endif
    return counter();
}

/* The instructions since `start`; a region the counter overran ends the bench with `tag`'s FATAL line naming `region`. */
static inline uint32_t region_close(uint32_t start, const char *tag, const char *region)
{
    uint32_t used = counter() - start;
#if !CONFIG_IDF_TARGET_ARCH_RISCV
    uint32_t level;
    __asm__ volatile("rsr.icountlevel %0\n movi a2, 0\n wsr.icountlevel a2\n isync" : "=a"(level) :: "a2");
    if (level == 0) {
        printf("@@%s FATAL {\"why\":\"%s ran over 4294967295 instructions, the counter's range\"}\n@@%s DONE {}\n", tag, region, tag);
        fflush(stdout);
        esp_restart();
    }
#else
    (void) tag;
    (void) region;
#endif
    return used;
}
