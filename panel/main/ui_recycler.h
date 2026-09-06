#pragma once
/*
 * The swipe strip: a recycler view over the apps in this set, with two
 * full-screen slots realised at a time.
 *
 * @req UI-23
 *
 * WHAT THIS IS, AND WHAT IT DELIBERATELY IS NOT YET
 *
 * A horizontal recycler whose items are whole screens. `gesture.h` says of a
 * fourth system gesture that "a recents gesture would open a window onto state
 * this system does not have ... plug_next_app() cycles a table; it is not a
 * stack of live apps and must not be dressed as one". That is still true and
 * this does not contradict it: what is realised here is a plugin's *view*, and
 * a swipe that settles hands the screen to that plugin through plug_open() -
 * the same enter() every other open goes through, so exactly one app is
 * entered at any moment and PLG-37's lifecycle is untouched.
 *
 * The realisation window is TWO and it is a constant, not a policy. There is
 * no garbage collector here: nothing measures the pool and decides, nothing
 * evicts on pressure. A slot outside the window is torn down because it is
 * outside the window. The dynamic version - reclaiming against free pool, the
 * way lumilang.c's registered evictors already do - is deliberately not in this
 * file, because a fixed window is what makes the arithmetic checkable.
 *
 * WHY TWO
 *
 * A swipe between full-screen slots needs both endpoints resident, which is
 * the doubling #47 recorded and #144 removed from the render path. This brings
 * it back on purpose, for two screens and no more. Host tier, panel/test/
 * lvglcmp on current main: the densest document this fleet ships is the
 * Samsung remote at 34,664 bytes of pool used and a 35,448-byte high-water,
 * against the ~91,200 usable of the 96 KB pool. Two of those is 69,328 - 76%,
 * and it fits. Three is 103,992, which is 114% of the pool and does not, and
 * that is why the window is two rather than the three a prev/current/next
 * carousel would want. CAP-1 states the same arithmetic for the same document.
 *
 * Every realisation goes through lumilang_render_into(), so it goes through
 * budget_check() before a widget is built: a slot that will not fit is
 * REFUSED, with a stated reason drawn in its place, rather than being
 * discovered by a failed malloc. @req CAP-1 @req DEV-9
 */
#include <stdbool.h>

/* Put the swipe strip on the glass.
 *
 * It creates and loads its own screen. Nothing in the boot path calls this:
 * the panel comes up on its ordinary home screen and stays there unless
 * somebody asks for this one, which is what keeps a fleet that self-updates from main
 * reachable while this is new. */
void ui_recycler_open(void);

/* Whether the swipe strip owns the screen right now.
 *
 * There is no ui_recycler_close() and no verb handler to go with it, because
 * there is nothing for either to do: `sys.home` and `sys.back` already reach
 * plug_home()/plug_back(), those render through main.c's one render path, and
 * lumilang_render() deletes the screen it replaces - this one included. Leaving
 * the strip is the ordinary way out of any screen, and adding a second one
 * would be a second thing to keep correct. */
bool ui_recycler_visible(void);
