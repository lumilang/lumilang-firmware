#pragma once
/* A document that restarts the panel twice within DOC_GUARD_SETTLE_MS of going up is not put up again: the next boot
 * shows the panel's own notice instead, says so, and only a different document is loaded. A document can never
 * keep a panel in a reboot loop. @req SEC-22 */
#include <stdbool.h>
#include <stdint.h>

#define DOC_GUARD_SETTLE_MS 15000

/* At the top of app_main: a fault reset while a document was armed is a strike against it; two bar it. */
void doc_guard_boot(void);
/* Before document `id` goes up: false when it is barred (counted, logged), else it is armed. */
bool doc_guard_admit(uint64_t id);
/* After it went up: DOC_GUARD_SETTLE_MS later it is disarmed and its strikes forgiven. */
void doc_guard_rendered(void);
/* Documents refused since boot for being barred. */
unsigned doc_guard_refused(void);
