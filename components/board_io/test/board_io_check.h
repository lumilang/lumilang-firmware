/* A host test's CHECK: counts and prints a failed condition with its line; main returns `failures`. */
#pragma once

#include <stdio.h>

static int failures;

#define CHECK(condition, ...)                  \
    do {                                       \
        if (!(condition)) {                    \
            failures++;                        \
            printf("FAIL %d: ", __LINE__);     \
            printf(__VA_ARGS__);               \
            printf("\n");                      \
        }                                      \
    } while (0)
