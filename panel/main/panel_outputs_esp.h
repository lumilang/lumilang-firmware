/* @req DEV-42 @req HW-172. The hardware half of panel_outputs.h: the panel's one instance, in panel_outputs_esp.c. */
#pragma once

#include <stdbool.h>

#include "panel.h"
#include "panel_outputs.h"


/* Before the display and Wi-Fi start: the outputs of the configuration's `out=`, each in its boot state. */
void panel_outputs_boot(const panel_config_t *config);
/* The report, the command and the watcher the control channel hands the link; all false or nothing without outputs. */
bool panel_outputs_json(char *out, size_t size);
bool panel_outputs_apply(const char *name, const char *json, bool retained);
void panel_outputs_watch(void (*watcher)(void));
/* In place of esp_restart() on every path that is a restart the panel asked for: the state is kept, the restart marked. */
void panel_restart_planned(void);
/* The same without the writes before it, which take locks and memory: what was not stored yet is lost. */
void panel_restart_now(void);
