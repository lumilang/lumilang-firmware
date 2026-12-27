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
 * That split is DEV-10: this header is the port, and nothing above it names a
 * transport. Swapping the implementation underneath - console UART on the
 * bench, a composed transport plugin on a board - changes no line of any verb.
 * @req DEV-10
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

#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif

#include "esp_err.h"

/* Bring the channel up: the tap and swipe timers, and the pointer wrapper.
 *
 * Call it before the LVGL task starts. The wrapper has to sit *inside*
 * panel_gesture.c's, which wraps whatever it finds at the top of lvgl_task —
 * a synthesised swipe that the gesture recogniser cannot see is a swipe that
 * tests the network instead of the recogniser. */
esp_err_t ctrl_init(void);

#if PANEL_HAND_PRESS
/* A key went down: a press by hand, as no verb reaches the keys. UI task. @req SEC-29 */
void ctrl_hand_key(void);

/* One line of an AI agent (ctrl_guest.h): its own screen alone, and no agent control as DEV-41 counts it. Any task. @req SEC-29 */
void ctrl_feed_guest(const char *line);
/* Whether the pointer's last sample was a guest's; whether its press is the last one made, or ended a moment ago. UI task. */
bool ctrl_guest_pointer(void);
bool ctrl_guest_press(void);
#endif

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

/* The same line for a transport's periodic up/health: its cpu covers the time since the previous one (DEV-56). */
bool ctrl_health_published(char *out, size_t size);   // namecheck: ok the ctrl_ family this file exports

/* How far the glass trails a drag, as one line of JSON (panel.h's
 * panel_input_t, keys in ctrl_channel.c). True if it fitted; 320 always does.
 * Not on the health line: these are windows that move both ways, and that
 * line's fields only grow (UI-21). LVGL task. @req UI-90 */
bool ctrl_input(char *out, size_t n);

/* The board's temperature and humidity, {"temp_c":22.41,"rh":41.20}; false while there is no reading
 * (no sensor declared, not sampled yet, or two misses). Any task. @req DEV-32 */
bool ctrl_env(char *out, size_t n);

/* The backlight level 1-100 (-1: this board cannot dim), and a request for one; either from any task. @req DEV-47 */
int  ctrl_backlight(void);   // namecheck: ok the ctrl_ seam names every core answer a capability asks for (ctrl_env, ctrl_input)
bool ctrl_backlight_set(int level);   // namecheck: ok the ctrl_ seam names every core answer a capability asks for (ctrl_env, ctrl_input)

/* The relays and RGB LED of the setup line's `out=` (panel_outputs_esp.h): the up/out document, the watcher called after a
 * pin moved, a command. Any task. @req DEV-42 */
bool control_outputs_document(char *out, size_t size);
void outputs_watcher_set(void (*watcher)(void));
bool control_output_command(const char *name, const char *json, bool retained);

/* LVGL task only; false may leave a cut string in out. @req DEV-18 */
bool ctrl_display(char *out, size_t n);
bool ctrl_board(char *out, size_t n);
/* up/device's object (device_info.h); UI task. @req DEV-28 */
bool ctrl_device(char *out, size_t n);
const char *ctrl_caps(void);

/* Where the way in has got to, or NULL when this image has no transport in it
 * or none has said anything yet. @req NET-3
 *
 * The one thing the core knows about a composed drive channel, and it knows it
 * without knowing what a broker is: a transport plugin records a line through
 * cap_control_link_set() and this hands it on. Here rather than in
 * ui_settings.c because the weak declaration that makes an image with no
 * transport link belongs beside the other two (cap_control_dispatch,
 * cap_control_sink), and because a settings sheet that declared a capability's
 * symbol itself would be a second place for the two to disagree about the
 * signature.
 *
 * Not on the console strip. That is NET-3's window onto what is being done to
 * a network through this panel, and a transport's own dialling is not that -
 * see the entry's note. */
const char *ctrl_link_state(void);

/* True once a broker session was accepted in this boot, and stays true. @req OTA-20 */
bool panel_broker_session_seen(void);

/* Open the heap-trace window, from the first line of app_main(). @req MEA-2
 *
 * A build that has not turned `CONFIG_HEAP_TRACING_STANDALONE` on compiles
 * this to nothing at all - not a call, not a symbol - and that is the point
 * rather than tidiness: the instrument's own record buffer is internal RAM,
 * which is the scarce thing it exists to account for, so it may not have a
 * presence in an image nobody is measuring. `panel/sdkconfig.heaptrace` is
 * the only fragment in the tree that sets the symbol and no shipped build
 * reads it; `tools/heaptrace.py` applies it and reads it back.
 *
 * It is called this early because everything a panel allocates before the
 * window opens is invisible to the trace, and the display buffers, NVS and
 * the composed plugin set are all allocated inside app_main(). What is
 * allocated *before* app_main - ESP-IDF's own startup and the main task's
 * stack - is outside it either way, so the verb reports the free-heap reading
 * it opened at and the report says what it could not see. */
#if defined(CONFIG_HEAP_TRACING_STANDALONE) && CONFIG_HEAP_TRACING_STANDALONE
void ctrl_heaptrace_boot(void);
#else
#define ctrl_heaptrace_boot() ((void) 0)
#endif
