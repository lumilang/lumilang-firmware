/*
 * The set an image carries when nobody composed one.
 *
 * A composed image gets this table from plugin/plugc.py, which writes it into
 * the set's own `plugin_set` component. Building panel/ directly — a plain
 * `idf.py build`, which is what CI does to produce the flashable and the OTA
 * image (CI-1), and what anyone does who is working on the application rather
 * than on a set — runs no composer, so nothing defined the table and the link
 * failed on four symbols no person had typed. That error reads as "you forgot
 * a build step", but the application has an honest answer for this case and
 * always had one: an image with no plugins in it. panel/CMakeLists.txt has
 * been saying so in the version string, 0.1.0+uncomposed, since before the
 * runtime arrived; this is the same statement in the table.
 *
 * It is compiled only when no `plugin_set` component is in the build, decided
 * in the CMakeLists.txt beside this file, rather than left weak for the linker
 * to override. A weak definition in libplug.a is one ld may satisfy before it
 * ever opens libplugin_set.a, and what that produces is not a diagnostic: it
 * is a composed image that links cleanly and boots with an empty set. Silent
 * wrong composition is the exact failure PLG-5's set identifier exists to make
 * impossible, and it is not worth reintroducing underneath it. Decided once,
 * at configure time, either definition is in the build or the other one is,
 * and getting it wrong in either direction is a link error with a name on it.
 */
/* @req PLG-2 */
/* @req DEV-9 */
#include "plug.h"

/* Empty, in the shape plugc generates for a set with nothing in it. plug.c
 * walks the table by g_plug_count and never dereferences past it, so the
 * runtime needs no special case: plug_first_app() and plug_home() answer NULL,
 * which is the state a library-only set reaches too and which main.c already
 * has a view for. */
const plug_entry_t g_plug_set[] = {
};

const size_t g_plug_count = 0;

/* Not a hash, because there is no set to hash. PLG-5 asks that a panel can say
 * which set it is running; for an image running none, saying so is the answer,
 * and "uncomposed" is the word panel/CMakeLists.txt already puts in the
 * version string of this same image. */
const char g_plug_set_id[]    = "uncomposed";
const char g_plug_set_canon[] = "no set composed";

void plug_release_owner(const char *owner) { (void) owner; }
