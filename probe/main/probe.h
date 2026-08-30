/*
 * Probe internals shared between the boot-time report and the console.
 *
 * Two seams matter here, and they are the same seam twice:
 *
 *   - output goes to a *sink*, not to printf, so the identical report can be
 *     read over Bluetooth or WiFi later without touching a report function;
 *   - a question to the human goes to an *asker*, not to the console, so the
 *     identical question can be answered by a typed line now, and by the BOOT
 *     button or a tap on the panel once we can draw one.
 *
 * That second seam is the one that matters for bring-up. Whether a panel is
 * showing red where red was asked for is not a thing any register can answer;
 * only a person can. Making "ask a person" an interface means the probe can
 * keep asking as the hardware becomes more capable underneath it.
 */
/* @req HW-3 begin */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* One line of report output. */
typedef void (*probe_sink_fn)(const char *line);

void probe_emit_set(probe_sink_fn sink);   /* NULL restores stdout */
void probe_emitf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* Ask the operator something the hardware cannot answer for itself.
 * Returns the chosen option index, or -1 if nobody answered in time.
 * `opts` is a NULL-terminated array of short labels. */
typedef int (*probe_ask_fn)(const char *question, const char *const *opts,
                            int timeout_ms);

void probe_ask_set(probe_ask_fn asker);    /* NULL restores the console asker */
int  probe_ask(const char *question, const char *const *opts, int timeout_ms);

/* Reports. Each is safe to run again at any time, which is what makes them
 * usable as console commands as well as boot-time output. */
void probe_report_board(void);
void probe_report_efuse(void);
void probe_report_boards(void);            /* the generated board table */

/* Scans. Both return the number of devices that answered, or -1 if the pins
 * are unusable on this chip. */
int probe_scan_i2c(void);                  /* every safe candidate pair */
int probe_scan_i2c_pins(int sda, int scl); /* one named bus */

/* True for a pin that must never be driven on the running chip. */
bool probe_pin_is_dangerous(int gpio);

/* Console. dispatch() handles one line and is the whole command surface —
 * a different transport calls it directly and needs nothing else. */
void probe_console_dispatch(const char *line, probe_sink_fn reply);
void probe_console_start(void);
/* @req end */
