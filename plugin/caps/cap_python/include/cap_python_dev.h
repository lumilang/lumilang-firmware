/* The dev Python session (docs/architecture/dev-python-session.md): an agent's MicroPython source runs on a worker
 * task with the panel's own `lumilang`, `lumilang.http` and `lumilang.i2c`, and everything it prints streams back as `up/py`
 * events. Compiled only with PANEL_DEV_PYTHON=1 (dev images, PSRAM targets); answers nothing until the owner arms it
 * with the setup-line key `devpy=<minutes>`. Experimental. @req DEV-49 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CAP_PYTHON_DEV_SOURCE_MAX  131072u   /* PYRUN's bytes, PSRAM */
#define CAP_PYTHON_DEV_CHUNK_B64      600u   /* one PYSRC/PYIN payload, one `out` event */
#define CAP_PYTHON_DEV_CHUNK_BYTES    450u   /* what 600 base64 characters carry */
#define CAP_PYTHON_DEV_WINDOW           4u   /* chunks a sender may have un-acked */
#define CAP_PYTHON_DEV_OUT_RING    131072u   /* output sent or waiting, not yet PYACKed; PSRAM */
#define CAP_PYTHON_DEV_STDIN_RING    4096u   /* stdin taken, not yet read: above the window's 1800 */
#define CAP_PYTHON_DEV_ARM_MAX_MIN     60u
#define CAP_PYTHON_DEV_LINE_MAX       704u   /* the longest PY* line: PYIN with a ten-digit offset and a tag */

/* What the transport lends the session: one `up/py` event out (QoS 1), false when it could not be queued (the
 * session keeps it and tries again); any task. `rendered`, or NULL: a dev run's lumilang.render() put its document up;
 * the UI task, before render() returns to the script. */
typedef struct {
    bool (*publish)(const char *json, size_t length);
    void (*rendered)(void);
} cap_python_dev_host_t;

/* Once, from the transport's init(). */
bool cap_python_dev_up(const cap_python_dev_host_t *host);

/* The owner's arming: `minutes` 1..60 from now, 0 disarms; false (nothing changed) for a value outside that.
 * RAM only, so a reboot disarms. Any task. */
bool cap_python_dev_arm(unsigned minutes);
bool cap_python_dev_armed(void);

/* One control line; false when it is not a PY* verb. `PYARM <0..60>` arms (or with 0 disarms) from dn/ctrl as
 * cap_python_dev_arm() does, answered `armed` {"minutes":N} or `refused`, seq 0. Answers by events, never by a reply line. The transport's task. */
bool cap_python_dev_line(const char *line);

/* The UI task, every pass of the transport's tick: sends what is due, applies a script's lumilang.set/emit, answers its
 * lumilang.get, disarms on expiry. Never waits. */
void cap_python_dev_tick(void);

/* The broker link went down (false) or came back (true): events in flight across a drop are announced as `gap`. */
void cap_python_dev_link(bool up);

/* What the renderer lends the session for lumilang.render() and lumilang.document(); both on the UI task, from
 * cap_python_dev_tick(). `load`: the document (and a state, or NULL) through lumilang_load(), the entry a pushed document
 * takes; false, and why in `why`, when it was refused and the previous screen stays. `document`: the document up as
 * compact JSON into `out`; its length, 0 when none is up, -1 when it does not fit `room`. */
typedef struct {
    bool (*load)(const char *document, const char *state, char *why, size_t room);
    long (*document)(char *out, size_t room);
} cap_python_dev_renderer_t;
#define CAP_PYTHON_DEV_DOC_MAX   65536u   /* a document lumilang.render() sends or lumilang.document() reads, as JSON */
#define CAP_PYTHON_DEV_STATE_MAX 16384u
void cap_python_dev_renderer(const cap_python_dev_renderer_t *renderer);
