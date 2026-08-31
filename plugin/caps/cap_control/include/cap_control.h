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

/* Put a line on the panel's console strip. The strip belongs to the core -
 * an app that could replace it could remove it, and NET-3 exists to stop
 * that - so this is a plugin's way to write to it, not to own it. */
void cap_control_note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
