#pragma once
/* The checks of a host test that is one C file: CHECK() counts, and says where one failed. */
#include <stdio.h>

static int s_checks, s_failures;

#define CHECK(condition)                                                     \
    do {                                                                     \
        s_checks++;                                                          \
        if (!(condition)) {                                                  \
            s_failures++;                                                    \
            printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #condition);       \
        }                                                                    \
    } while (0)
