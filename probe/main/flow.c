/*
 * The boot report: what a board says about itself and which buses idle, measured with nothing driven and nothing
 * asked. Every other step is the server's to order (SRV-36): the probe measures and executes, it does not rank.
 */
/* @req HW-4 begin */
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "panel_map.h"
#include "probe.h"

static void stage(int n, const char *name, const char *doing)
{
    probe_stage_note(n);
    probe_emitf("{\"t\":\"stage\",\"n\":%d,\"of\":2,\"run\":%d,\"name\":\"%s\","
                "\"doing\":\"%s\",\"stack_free\":%u}", n, probe_run_no(), name,
                doing, (unsigned) probe_stack_headroom());
}

/* What boot runs, and all of it: the page asks for the rest step by step. @req HW-3 */
void probe_boot_report(void)
{
    stage(1, "silicon", "what the chip says about itself - costs nothing, drives nothing");
    probe_report_board();
    probe_report_efuse();

    stage(2, "wiring", "which pins are already spoken for, and which buses are idling");
    /* @req HW-80: every pair's i2cscan record, then the i2c_sweep count of scanned and refused ones. */
    if (probe_scan_i2c() == 0) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"no I2C address answered on a pair that was scanned. A pair "
                    "the scan refused is unknown, not empty - its i2cscan record says why - and a resistive "
                    "panel on SPI looks exactly like this too.\"}");
    }
    probe_emitf("{\"t\":\"note\",\"msg\":\"that is everything this board says without a pin driven or a question "
                "asked; the flashing page's Detect my board orders each next step from the setup service\"}");
    probe_state_report();
}
/* @req end */
