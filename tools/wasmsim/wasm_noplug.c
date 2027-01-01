/* The plugin runtime's seam, unimplemented, so that host_render.c can be
 * compiled for wasm32 *unchanged*.
 *
 * host_render.c has two paths. With --doc it renders a document straight off
 * the disk through lumilang_load(), with no plugin behind it; without one it
 * boots a composed set through plug.c. This spike takes only the first, and
 * that is not a shortcut - it is what makes the port small. The second path
 * needs plug.c, the generated set table, the capability doubles and
 * host_tasks.c, and host_tasks.c is pthreads, which wasm32-wasip1 does not
 * have. A document is the thing the question was about.
 *
 * So: the symbols the unreachable branch references, defined to refuse. If a
 * wasm run ever reaches one of these it has been given a command line this
 * build cannot honour, and saying so beats a linker error nobody can read or
 * a silent empty screen.
 *
 * host_task_yield() is here for the same reason. host_shim.c is taken
 * unchanged for its clock and its error-name table (the two things
 * host_render.c actually uses out of it) and its queue and semaphore doubles
 * come along, referencing the scheduler in host_tasks.c. Nothing in a --doc
 * render creates a queue, so the honest answer is "there is nothing to yield
 * to", which is the same answer host_tasks.c gives on the driver's own
 * thread.
 */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

#include "lumibundle.h"
#include "plug.h"

static void refuse(const char *what)
{
    fprintf(stderr,
            "wasmsim: %s is the plugin path, and this build has no plugin\n"
            "  runtime in it. Render a document: --doc FILE.\n", what);
    exit(3);
}

void (*hp_render_hook)(const plug_entry_t *app, const char *state_json);
void (*hp_patch_hook)(const plug_entry_t *app, const char *state_json);

int hp_boot(void) { refuse("hp_boot"); return 0; }
const plug_entry_t *hp_open(const char *id) { refuse("hp_open"); return NULL; }
const plug_entry_t *hp_home(void) { refuse("hp_home"); return NULL; }
void hp_tick(void) { refuse("hp_tick"); }
void hp_emit(const char *verb) { refuse("hp_emit"); }
void plug_refresh(const char *state_json) { refuse("plug_refresh"); }
/* No plugin runs here, so no view buffer and no kept view exist. */
const char plug_view_keep[] = "";
const char plug_view_doc[] = "";
const char plug_view_boot[] = "";
void plug_set_doc_ops(const plug_doc_ops_t *ops) { (void) ops; }
plug_doc_t *plug_view_take(void) { return NULL; }
const char plug_state_doc[] = "";
plug_doc_t *plug_state_take(void) { return NULL; }

bool host_task_yield(void) { return false; }

/* navbar.c's bar is a plain row of builtin_doc.c; only a bundled screen would ask for the bundle's hash and inflate. */
const lumibundle_ops_t *lumibundle_port_ops(void)
{
    fprintf(stderr, "wasmsim: the panel's screen bundle is not in this build; a document render reads none of it\n");
    exit(3);
}

const lumibundle_ops_t *lumibundle_port_ops_in(void *(*take)(size_t), void (*give)(void *))
{
    (void) take, (void) give;
    return lumibundle_port_ops();
}
