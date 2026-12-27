/* @req WEB-111. The glass and the person in front of it, for tools/journeys/panel_console_serve.c. */
#pragma once
#include <stdbool.h>

typedef struct {
    bool taps;                              /* false: nobody touches the glass */
    bool wired_mirror_x, wired_mirror_y;    /* how this board's touch really lies on its picture */
    int misses;   /* touches that land beside the square before they reach it */
} glass_person_t;

void glass_start(glass_person_t person);    /* once, after the settings store is mounted */
void glass_restart(void);                    /* a restart in the middle of a check: the check is gone, the trial is not */
void glass_tick(void);                      /* about every 100 ms */
