/* The core's side of a plugin's view on the glass (plug_view.c): plug.h's view and state documents into lumilang. */
#ifndef PLUG_VIEW_H
#define PLUG_VIEW_H
#include "esp_err.h"
#include "lumilang.h"
#include "theme_choice.h"

/* A view as a plugin's view() returned it - text, plug_view_keep, or plug_view_doc and the tree plug_view_parsed()
 * handed over - onto the glass, with a state as text or plug_state_doc and the tree plug_refresh_doc() handed over. */
esp_err_t lumilang_render_view(const char *doc, const char *state_json, lumilang_report_t *report);
/* lumilang_patch() for such a state. */
esp_err_t lumilang_patch_view(const char *state_json, lumilang_report_t *report);

/* A theme a server set, as plug_theme() hands it: kept, worn as the person's choice allows (UI-194), graded, the glass
 * redrawn, and what happened written to `report` as JSON; NULL puts the panel's own theme back; `msg` is taken. @req UI-61 */
struct plug_doc;
bool lumilang_theme_view(struct plug_doc *msg, char *report, size_t cap);
/* E-paper: light from here on, a server's dark or night ignored and reported; `palette` is a colour ink ("bwr",
 * "bwy"), NULL mono. @req UI-97 @req UI-102 */
void lumilang_theme_for_paper(const char *palette);
/* The person's choice, worn at once; and the local minute (THEME_NO_MINUTE with no clock), worn only when it moves
 * the mode. UI task only. @req UI-194 */
void plug_view_theme_choose(const theme_choice_t *choice);
void plug_view_theme_minute(uint16_t minute);
/* The choice worn, the default until one is chosen. */
const theme_choice_t *plug_view_theme_choice(void);
/* What the last server message said of the mode and the sun. */
const theme_server_t *plug_view_theme_server(void);
#endif
