#pragma once
/* What the simulator control channel is allowed to ask the application to do.
 * Deliberately one function: the harness drives app lifecycle, not layout. */
void app_show_next(void);
