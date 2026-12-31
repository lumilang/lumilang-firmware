#pragma once
/* A document that restarts the panel twice within DOC_GUARD_SETTLE_MS of going up is not put up again: the next boot
 * shows the panel's own notice instead, says so, and only a different document is loaded. A document can never
 * keep a panel in a reboot loop. A document whose script stalls twice, or whose script was running at two watchdog
 * resets, is put up without its script. @req SEC-22 @req PLG-140 */
#include <stdbool.h>
#include <stdint.h>

#define DOC_GUARD_SETTLE_MS 15000
#define DOC_GUARD_STRIKES 2   /* strikes, or stalls, that bar a document, or its script */

/* At the top of app_main: a fault reset while a document was armed is a strike against it; two bar it. */
void doc_guard_boot(void);
/* Before document `id` goes up: false when it is barred (logged), else it is armed. */
bool doc_guard_admit(uint64_t id);
/* After it went up: it is disarmed and its strikes forgiven once the display loop has passed for DOC_GUARD_SETTLE_MS. */
void doc_guard_rendered(void);
/* The display loop, at the end of each pass. */
void doc_guard_passed(uint32_t now_ms);
/* Before the up document's script starts (cap_python.c): false when its stalls bar it; else the script counts as running. */
bool doc_guard_script_allowed(void);
/* The stall guard stopped the up document's script (cap_python.c): one stall against it, kept across restarts. */
void doc_guard_script_stalled(void);
