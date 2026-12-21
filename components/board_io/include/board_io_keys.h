/* @req HW-220. A line of space-separated `key=value` words read through a table of keys, each key at most once; plain C. */
#pragma once

#include <stdbool.h>
#include <stddef.h>

/* What `value` breaks of the key's grammar, or NULL when `target` took it. */
typedef const char *(*board_io_key_handler_t)(void *target, const char *value);

typedef struct {
    const char             *key;
    board_io_key_handler_t  handler;
} board_io_key_t;

/* "KEY: WHY" into `reason`; returns -1. */
int board_io_keys_reject(char *reason, size_t reason_size, const char *key, const char *why);

/* Each word of `body` given to its key's handler, `seen[key]` set for each key met; 0, or -1 with the reason for an unknown or
 * repeated key, a word that is not key=value or is too long, or a value its handler refuses. */
int board_io_keys_take(const char *body, const board_io_key_t *keys, int key_count, void *target, bool *seen, char *reason,
                       size_t reason_size);
