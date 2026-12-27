#pragma once
/* An AI agent's line is a guest's: what it may see, read or operate is its own screen and nothing else. The one rule for every verb,
 * asked on the UI task at the moment something would happen, by what is in front then: a sheet, a prompt or an app nobody has thought of
 * yet refuses it by itself. Only in an image that lets an agent in (PANEL_HAND_PRESS). @req SEC-29 */
#include <stdbool.h>

#include "plug.h"

#if PANEL_HAND_PRESS
/* The app in front shows an agent's screen, or no longer. Taken back from any task, given on the UI task. */
void ctrl_guest_screen(bool up);
/* Whether the glass shows that screen and nothing of the panel over it. UI task. */
bool ctrl_guest_may(void);
/* The same as the last UI pass found it, for an answer from any task; never what decides. */
bool ctrl_guest_open(void);

typedef enum { CTRL_GUEST_UNKNOWN, CTRL_GUEST_FREE, CTRL_GUEST_SCREEN } ctrl_guest_word_t;
/* Which of the core's own verbs a line of a guest is: free of the screen, only on its screen, or none a guest has. */
ctrl_guest_word_t ctrl_guest_word(const char *line);

/* Before any DEBUG: a guest's keeps the level to go back to, anyone else's is the one that stays. */
void ctrl_guest_log(bool guest);
/* Whether a guest may start (or stop) this plugin: none that is the panel's own, and to stop only what it started. */
bool ctrl_guest_plugin(const plug_entry_t *plugin, bool start);
void ctrl_guest_ran(const plug_entry_t *plugin, bool start);

/* The access ended, or one permission: what it started ends too. Any task. The bits are cap_control_guest_t's, whose header this
 * component does not see; test_ctrl_guest.c holds the two together. */
enum { GUEST_ENDS_INPUT = 1, GUEST_ENDS_PLUGINS = 2, GUEST_ENDS_LOG = 4 };
void ctrl_guest_end(unsigned started);
/* Every UI pass, after the verbs. */
void ctrl_guest_service(void);
#endif
