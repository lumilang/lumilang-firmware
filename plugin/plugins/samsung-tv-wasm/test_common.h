/* @req PLG-20
 * @req PLG-72
 *
 * The three things every test_samsung_tv_wasm*.c file needs and none of
 * them differ on: the plugin id, a substring check against hp_doc(), and
 * the boot every scenario starts from. See test_samsung_tv_wasm.c's header
 * for why this plugin's tests are one scenario per file rather than one
 * function among several. `static inline` rather than plain `static`: not
 * every file uses every helper, and an unused plain `static` function is a
 * warning in every one that does not.
 */
#pragma once

#include <stdio.h>
#include <string.h>

#include "fakes.h"
#include "hostplug.h"

#define PLUGIN "samsung-tv-wasm"

static inline void doc_has(const char *needle, const char *what)
{
    const char *d = hp_doc();
    hp_check(d && strstr(d, needle), "%s (the panel showed: %s)",
             what, d ? d : "(nothing)");
}

static inline void doc_lacks(const char *needle, const char *what)
{
    const char *d = hp_doc();
    hp_check(!(d && strstr(d, needle)), "%s", what);
}

/* A fresh boot with the module already open: every scenario but the idle
 * screen's own needs this before it scripts its own fake_wasm_answer()s and
 * dispatches its own verb - ensure()'s tv_unwind_data gate is otherwise the
 * first thing every one of them would have to repeat. */
static inline void boot_ready(void)
{
    fake_reset_all();
    hp_boot();
    hp_open(PLUGIN);
    fake_wasm_answer("tv_unwind_data", 1);
}
