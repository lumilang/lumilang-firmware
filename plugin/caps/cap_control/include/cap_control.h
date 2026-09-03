#pragma once
/*
 * The control channel, as something a plugin may answer.
 *
 * The core's four entry points are what the core calls on a plugin. This is
 * the other direction: a plugin calls out to a capability it declared, which
 * is the ordinary way a plugin reaches machinery, and registration happens in
 * its `init()`. Nothing about answering a control verb needs a fifth entry
 * point - a conclusion this project reached the long way round, having first
 * built the network verbs into the core because the contract looked closed.
 *
 * The core asks this registry after its own verbs and before answering
 * "unknown command". An image without this capability does not link it, and
 * the core's weak default answers false, so the channel is exactly as small as
 * the set that was composed.
 */
/* @req PLG-13 */
#include <stdbool.h>
#include <stdio.h>

/* Answers one line, or returns false to say it is not one of ours. */
typedef bool (*cap_control_fn)(const char *line);

/* Claim a verb prefix. Called from a plugin's init(). The prefix is matched
 * against the start of the line, so "NET" claims NET and NETSTAT alike -
 * plugins are composed by someone who can see both manifests, so a collision
 * is a composition mistake and is reported at registration rather than
 * silently letting the first registrant win. */
bool cap_control_register(const char *prefix, cap_control_fn fn);

/* Offer a line to whoever claimed it. The core calls this; plugins do not. */
bool cap_control_dispatch(const char *line);

/* ------------------------------------------------------ another way in
 *
 * Everything above is a plugin answering a line the core read off the console
 * UART. These two are a plugin *supplying* the line, which is what a transport
 * plugin does: it owns the wire, and the channel it carries is still the
 * core's.
 *
 * The pair is what makes it work without a second protocol. A verb's answer is
 * a printf, in the core and in every plugin that has ever claimed a verb, and
 * none of them will be rewritten to return a string. So the transport says
 * "replies from this task are mine" once, then feeds lines, and the same code
 * that answers a console answers a broker without knowing it did.
 * @req DEV-11
 */

/* Hand one line to the channel's parser, as if it had arrived on the console.
 * Answers nothing: the replies come back through the sink below, because a
 * verb may print several lines - or a hundred, streaming - and a return value
 * could only carry the first. */
void cap_control_feed(const char *line);

/* One line the device said, and whatever the sink was registered with. */
typedef void (*cap_control_reply_fn)(const char *line, void *ctx);

/* Send this task's replies to `fn` as well as to the console.
 *
 * Scoped to the calling task, which is the whole trick: a transport feeds
 * lines from its own task, the verb runs on that task, and what the verb
 * prints therefore lands here without anything global changing. A panel with
 * two transports gives each its own sink and neither sees the other's traffic.
 *
 * The console keeps everything regardless. A transport that stole the log
 * would make a remotely-driven panel undebuggable from the bench, and NET-3
 * is emphatic that the panel itself must still be able to show what is
 * happening on it.
 *
 * What it does not cover on its own: a verb that defers its work to another
 * task answers on *that* task, so its reply would reach the console and not
 * the sink. TREE, SCROLLTO and LUMILANG all hand themselves to the LVGL task, and
 * the spike measured the consequence - every synchronous verb answered over a
 * broker and TREE answered nothing. cap_control_sink() below is what closes
 * that, by letting the channel carry the sink across the deferral.
 *
 * Returns false if the sink could not be installed, which a caller must treat
 * as fatal to its transport: feeding lines afterwards would run the verbs and
 * answer them into a UART nobody is reading. */
bool cap_control_replies_to(cap_control_reply_fn fn, void *ctx);

/* The sink bound to the calling task, or NULL if it has none.
 *
 * For the core's channel and not for plugins: a verb whose work must run on
 * another task asks for the sink on the task the line arrived on, points that
 * task's stdout at it for the length of the deferred work, and puts it back.
 * Exposed here rather than solved inside the core because the binding belongs
 * to whichever transport made it, and only this file knows which those are. */
FILE *cap_control_sink(void);

/* ------------------------------------------------ what the device has left
 *
 * One line of JSON: uptime and reset reason, the heap with its monotonic
 * low-water mark and its largest free block, and the LVGL pool - which is a
 * different arena and leaks differently. True if it fitted; 256 bytes is
 * comfortable.
 *
 * Here rather than in a plugin because the numbers are the core's. A transport
 * that wants to publish them on a timer asks for them; it does not learn what
 * a heap is. The `HEALTH` verb prints the same string from the same function,
 * so a value read off a broker and one read off the console cannot disagree.
 * @req DEV-12 */
bool cap_control_health(char *out, size_t n);

/* Put a line on the panel's console strip. The strip belongs to the core -
 * an app that could replace it could remove it, and NET-3 exists to stop
 * that - so this is a plugin's way to write to it, not to own it. */
void cap_control_note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
