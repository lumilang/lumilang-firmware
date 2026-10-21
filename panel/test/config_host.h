/* What a host test of panel_config.c links besides it: include after panel_config.c. */
#pragma once
#include <stdio.h>
#include <stdlib.h>

const char *esp_err_to_name(esp_err_t code) { (void) code; return "an ESP-IDF error"; }   /* only logged here */

void screen_confirm_carry(const panel_config_t *before) { (void) before; }   /* screen_confirm.c's: no trial here */
