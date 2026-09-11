#pragma once
/*
 * `time`, as a WASM-hosted plugin can reach it.
 *
 * A module reaches exactly the import table its host published, and
 * cap_wasm.h's five host-function shapes are the only signatures that table
 * can carry - so a capability becomes reachable from a module only once
 * somebody writes the translation. It lives here, beside the header it
 * translates, so a shim spends one line on it and two capabilities in one
 * module are two lines rather than two translations to keep in step.
 *
 * requirements/PLG-62.md carries the argument. What is local to this file:
 *
 *   - Three entries, not four. cap_time_state() and cap_time_format()
 *     compute; cap_time_sync() starts lwIP's SNTP client, which is not
 *     something to do on cap_wasm's worker thread with the calling task
 *     blocked behind it - so a plugin calls that one from init() instead.
 *   - One verb per format. CAP_WASM_HOST_BUF is (buf, cap) and has no room
 *     for a format string; a fourth format is a fourth line here.
 *   - Header-only and `static inline`, so cap_time gains no dependency on
 *     cap_wasm and an image composed without `wasm` is unchanged.
 */
/* @req PLG-62 */
/* @req PLG-38 */
/* @req PLG-60 */
#include <stdint.h>

#include "cap_time.h"
#include "cap_wasm.h"

/* The tri-state as an i32. A module cannot include cap_time.h, so it hard-codes
 * these three values; the shim publishing this table static-asserts them. */
static inline int32_t cap_time_wasm_state(void)
{
    return (int32_t) cap_time_state();
}

/* 0, having written "", in any state but synced - cap_time.h's answer, read by
 * a module the same way a linked plugin reads it. cap_wasm's own h_buf has
 * already refused a null buffer and a zero capacity before either is reached,
 * so there is no second guard here. */
static inline int32_t cap_time_wasm_hhmm(char *buf, uint32_t cap)
{
    return (int32_t) cap_time_format(buf, (size_t) cap, "%H:%M");
}

static inline int32_t cap_time_wasm_date(char *buf, uint32_t cap)
{
    return (int32_t) cap_time_format(buf, (size_t) cap, "%a %d %b");
}

/* The three entries a host adds to its table to grant a module `time`. */
#define CAP_TIME_WASM_HOSTS                                                \
    { "cap_time_state", CAP_WASM_HOST_I,   (void *) cap_time_wasm_state }, \
    { "cap_time_hhmm",  CAP_WASM_HOST_BUF, (void *) cap_time_wasm_hhmm  }, \
    { "cap_time_date",  CAP_WASM_HOST_BUF, (void *) cap_time_wasm_date  }
