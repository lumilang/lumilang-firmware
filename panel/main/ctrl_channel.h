#pragma once
/*
 * The control channel — the verbs, not the wire.
 *
 * This used to be the top half of sim_control.c, which is in PANEL_SRCS only
 * under PANEL_SIM. PANEL_SIM is not a test flag; it is the board-backend
 * selector (panel/main/CMakeLists.txt), so the whole of TAP, TREE, SCROLLTO,
 * INFO and MEM was welded to the emulated panel. No build of a real board had
 * any of it, and `cap_control_feed()` on such an image answered
 * "@@ERR this image has no control channel to feed" — which is honest and
 * useless. The tier whose answer is the only one about the product had nothing
 * to ask and nothing that answers. @req LAB-13
 *
 * So the split is along what each half actually depends on rather than along
 * which board it was first written for:
 *
 *   here            the parser and every verb that is a question about a
 *                   laid-out screen or the device under it. Nothing in this
 *                   file knows what a UART is. Compiled on every backend.
 *   sim_control.c   the console UART reader, and LUMILANG/FSTATE, which push a
 *                   whole LumiLang document down the wire. Those two carry the
 *                   channel's two 6 KB buffers and they stay on the bench,
 *                   because a board already has a way to be given a document
 *                   and it is the store (PANEL_STORE_ORIGIN). A verb that
 *                   duplicates the product's own path is bench convenience;
 *                   TREE, TAP, SWIPE and SCROLLTO have no other route at all.
 *
 * A way *in* is still composed rather than configured. This file answers lines
 * and opens nothing: on the bench sim_control.c's reader feeds it, and on a
 * board a transport plugin does, reached through
 * cap_control_feed(). An image composed without such a plugin carries no MQTT
 * client, no broker address, no credential and no CA, and every verb here sits
 * unreachable. That is the property DEV-12 already established and this copies
 * rather than reinvents.
 */
/* @req LAB-1 */
#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

/* Bring the channel up: the tap and swipe timers, and the pointer wrapper.
 *
 * Call it before the LVGL task starts. The wrapper has to sit *inside*
 * panel_gesture.c's, which wraps whatever it finds at the top of lvgl_task —
 * a synthesised swipe that the gesture recogniser cannot see is a swipe that
 * tests the network instead of the recogniser. */
esp_err_t ctrl_init(void);

/* One line, from whatever collected the bytes. Runs the verb on the caller's
 * task, so the caller's stack is the one the verb uses. */
void ctrl_feed(const char *line);

/* Called from the LVGL task between lv_timer_handler() calls: the work that
 * must not race with rendering, which is every verb that reads or moves the
 * widget tree. */
void ctrl_service(void);

/* What this device has left, as one line of JSON, into a caller's buffer.
 * True if it fitted. @req DEV-12
 *
 * The `HEALTH` verb prints this and so does anything that wants to publish it
 * on a timer, which is the point: one producer, so a number read off a broker
 * and a number read off the console are the same number. Bounded and
 * allocation-free, because a periodic instrument that allocates is exactly the
 * wrong instrument for finding a leak. */
bool ctrl_health(char *out, size_t n);
