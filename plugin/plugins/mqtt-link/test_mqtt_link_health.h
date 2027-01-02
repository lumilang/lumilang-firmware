#pragma once
/*
 * The doubles of a test that watches the display's presence and reads the health it sends. Include in one file of a test only. */
#include <stdio.h>

static void (*s_watcher)(void);

void presence_watcher_set(void (*watcher)(void));
void presence_watcher_set(void (*watcher)(void))
{
    s_watcher = watcher;
}

bool ctrl_health(char *out, size_t size);   // namecheck: ok the core's function this double replaces
bool ctrl_health(char *out, size_t size)    // namecheck: ok the core's function this double replaces
{
    return (size_t) snprintf(out, size, "{\"up_ms\":1}") < size;
}
