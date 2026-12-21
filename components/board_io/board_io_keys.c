/* @req HW-220. See board_io_keys.h. */
#include "board_io_keys.h"

#include <stdio.h>
#include <string.h>

int board_io_keys_reject(char *reason, size_t reason_size, const char *key, const char *why)
{
    snprintf(reason, reason_size, "%s: %s", key, why);
    return -1;
}

/* One `key=value` word of `length` characters at `word`, given to its handler. */
static int word_take(const char *word, size_t length, const board_io_key_t *keys, int key_count, void *target, bool *seen, char *reason,
                     size_t reason_size)
{
    const char *equals = memchr(word, '=', length);
    char key[16], value[64];
    if (!equals || equals == word || equals == word + length - 1) {
        return board_io_keys_reject(reason, reason_size, "word", "not key=value");
    }
    if ((size_t) (equals - word) >= sizeof key || (size_t) (word + length - equals - 1) >= sizeof value) {
        return board_io_keys_reject(reason, reason_size, "word", "too long");
    }
    memcpy(key, word, (size_t) (equals - word));
    key[equals - word] = '\0';
    memcpy(value, equals + 1, (size_t) (word + length - equals - 1));
    value[word + length - equals - 1] = '\0';
    for (int known = 0; known < key_count; known++) {
        if (strcmp(keys[known].key, key)) {
            continue;
        }
        if (seen[known]) {
            return board_io_keys_reject(reason, reason_size, key, "repeated");
        }
        seen[known] = true;
        const char *why = keys[known].handler(target, value);
        return why ? board_io_keys_reject(reason, reason_size, key, why) : 0;
    }
    return board_io_keys_reject(reason, reason_size, key, "unknown key");
}

int board_io_keys_take(const char *body, const board_io_key_t *keys, int key_count, void *target, bool *seen, char *reason,
                       size_t reason_size)
{
    for (const char *at = body ? body : ""; *at;) {
        size_t length = strcspn(at, " ");
        if (length && word_take(at, length, keys, key_count, target, seen, reason, reason_size)) {
            return -1;
        }
        at += length + (at[length] == ' ');
    }
    return 0;
}
