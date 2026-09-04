#pragma once
/* @req DEV-14
 *
 * PROD-BLOCKER — firmware bytes arriving over the debug broker.
 *
 * A development board flashed by publishing the image to the broker it is
 * already connected to. This is a second update path, not a trigger for the
 * first one: nothing here fetches a manifest, nothing here verifies a
 * certificate, and the only thing standing between a publish and a running
 * image is the broker credential plus a SHA-256 the publisher supplied about
 * its own bytes. Read DEV-14 in requirements.yml before deciding this is
 * fine anywhere but a bench.
 *
 * There are two gates, and they are different in kind.
 *
 * The first is the build. The whole file below this header compiles to
 * nothing unless PANEL_MQTT_OTA was defined at build time
 * (panel/main/CMakeLists.txt reads it from the environment). That flag is
 * deliberately separate from PANEL_MQTT_URI: accepting an unsigned image over
 * a plaintext link is a larger concession than accepting a "check for an
 * update now" trigger over one, and the two should not be turned on by the
 * same switch. A production image does not contain this code at all - that is
 * a property of what got linked, not a branch taken at run time, and it has
 * to stay one.
 *
 * The second gate is per board, and it lives inside the first. A development
 * image is one image; it gets flashed onto whatever is on the bench, so "this
 * build can be pushed to" says nothing about whether *this board* was meant
 * to be a deployment target. So each board carries its own approval, in NVS,
 * in the same "ota" namespace panel_ota.c already keeps its overridable URL
 * in. It survives a reboot and it survives an update - an OTA install writes
 * an app slot and nothing else - it is granted and taken back over
 * disp/<id>/dn/ota/, and it is published on disp/<id>/up/health so a person
 * or a tool can ask a board what it thinks it is without a cable. A board
 * that has never been approved refuses a push and says so on up/ota; see
 * panel_ota_mqtt_approval() below for why that default and not the other.
 *
 * The interface is free of esp-mqtt on purpose. panel_mqtt_log.c owns the one
 * broker session this panel has - a second client would be a second CONNECT,
 * a second set of buffers out of the internal DRAM this path exists to avoid
 * spending, and a second thing to reconnect - so it feeds events in here and
 * publishes what comes back out. This file knows about flash, SHA-256 and
 * ordering; it does not know what MQTT is.
 */
#include <stdbool.h>
#include <stddef.h>

/* How the receiver answers. One line of text, already formatted, to be
 * published on this device's disp/<id>/up/ota. Every refusal goes through
 * here: a push that fails silently is exactly the bug #54 was. */
typedef void (*panel_ota_mqtt_say_t)(void *ctx, const char *line);

/* Whether this image carries the binary push path at all. False on every
 * build that did not ask for it, which is every build but a bench one. */
bool panel_ota_mqtt_available(void);

/* Whether this board is currently an approved deployment target, in one word
 * fit for disp/<id>/up/health. Three values, because there are three states
 * and collapsing them loses the one a reader most needs:
 *
 *   "absent"      this image carries no push receiver at all - PANEL_MQTT_OTA
 *                 was not defined, so there is no code here to approve. That
 *                 is what a production image says, and it says it from the
 *                 stub at the bottom of panel_ota_mqtt.c rather than from a
 *                 flag some other file keeps a copy of.
 *   "unapproved"  the receiver is compiled in and this board has not been
 *                 enrolled, so a push is refused before anything is opened.
 *   "approved"    the receiver is compiled in and this board has been
 *                 enrolled; a push is accepted, subject to every other check
 *                 the receiver already makes.
 *
 * Never approved means refused, and that is a deliberate default rather than
 * a convenient one. The alternative - a dev build accepting a push from any
 * board nobody has said otherwise about - leaves the approval able only to
 * subtract, which means the boards it protects are exactly the ones nobody
 * has got round to: the one on somebody else's desk, the one whose id was
 * mistyped, the one flashed with a dev image months ago and forgotten.
 * Enrolling costs one publish, once, and it persists. The other default
 * costs a board.
 *
 * It fails closed for the same reason: if NVS cannot be read at all the
 * answer is "unapproved", which is the same answer as never-approved and is
 * the safe one. Callable before panel_ota_mqtt_bind() - it reads NVS on
 * first use, so up/health can carry it whatever order things started in.
 */
const char *panel_ota_mqtt_approval(void);

/* The topic filter to subscribe, or "" when the path is not compiled in.
 * Valid only after panel_ota_mqtt_bind(). One filter rather than three
 * subscriptions: disp/<id>/dn/ota/+ is one SUBSCRIBE and one broker-side
 * filter, and it stays inside the `pattern read disp/%u/dn/#` the fleet's
 * ACL already grants - no ACL change is needed for any of this. It is also
 * why `approve` and `revoke` are two more verbs under the same prefix rather
 * than a topic of their own: the grant that already carries an image is the
 * grant that carries permission to send one, and publishing into it already
 * requires the operator credential the `server` role holds. */
const char *panel_ota_mqtt_filter(void);

/* Name the device and say how to answer. Safe to call more than once; the
 * second call is ignored. */
void panel_ota_mqtt_bind(const char *device_id,
                         panel_ota_mqtt_say_t say, void *ctx);

/* One MQTT_EVENT_DATA, fragments and all.
 *
 * esp-mqtt delivers a PUBLISH larger than its receive buffer as several
 * events: the first carries the topic and `offset` 0, and the rest carry
 * `topic == NULL`, `topic_len == 0` and a growing `offset` into the same
 * payload. `total` is the whole payload's length. Callers must pass every
 * event, not only the first, and must not try to reassemble on this
 * function's behalf - the reason this path exists is that a megabyte does
 * not fit anywhere on this device.
 *
 * Returns true when the event belonged to this receiver, so the caller can
 * stop looking. */
bool panel_ota_mqtt_data(const char *topic, int topic_len,
                         const char *data, int data_len,
                         int offset, int total);

/* Throw away a transfer in flight and give the OTA partition back. Called
 * when the broker session drops: an OTA handle left open holds the update
 * partition and panel_ota.c's in-progress flag for ever. */
void panel_ota_mqtt_reset(const char *why);
