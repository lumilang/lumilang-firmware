/* The core's side of a plugin's view on the glass (plug_view.c): plug.h's view and state documents into lumilang. */
#ifndef PLUG_VIEW_H
#define PLUG_VIEW_H
#include "esp_err.h"
#include "lumilang.h"

/* A view as a plugin's view() returned it - text, plug_view_keep, or plug_view_doc and the tree plug_view_parsed()
 * handed over - onto the glass, with a state as text or plug_state_doc and the tree plug_refresh_doc() handed over. */
esp_err_t lumilang_render_view(const char *doc, const char *state_json, lumilang_report_t *report);
/* lumilang_patch() for such a state. */
esp_err_t lumilang_patch_view(const char *state_json, lumilang_report_t *report);

/* A theme a server set, as plug_theme() hands it: derived, graded, the glass redrawn, and what happened written to
 * `report` as JSON; NULL puts the panel's own theme back; `msg` is taken. @req UI-61 */
struct plug_doc;
bool lumilang_theme_view(struct plug_doc *msg, char *report, size_t cap);
/* E-paper: light from here on, a server's dark or night ignored and reported; `palette` is a colour ink ("bwr",
 * "bwy"), NULL mono. @req UI-97 @req UI-102 */
void lumilang_theme_for_paper(const char *palette);
#endif
