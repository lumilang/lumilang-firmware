#pragma once
/* `reading`, as a WebAssembly module reaches it: an adapter onto cap_reading.h and nothing else. One verb, "key value" or
 * "key" alone to clear, answering 1 or CAP_READING_WASM_REFUSED. Header-only. @req PLG-184 */
#include <stdint.h>
#include <string.h>

#include "cap_reading.h"
#include "cap_wasm.h"
#include "cap_wasm_numbers.h"

#define CAP_READING_WASM_REFUSED (-1)   /* an unknown key, a value out of its range, or a malformed call */

/* "temp_c 2341" sets, "temp_c" clears. */
static inline int32_t cap_reading_wasm_set(const char *arguments)
{
    char key[16];
    const char *space = strchr(arguments, ' ');
    size_t length = space ? (size_t) (space - arguments) : strlen(arguments);
    if (!length || length >= sizeof key) return CAP_READING_WASM_REFUSED;
    memcpy(key, arguments, length);
    key[length] = '\0';
    int32_t value;
    bool done = space ? cap_wasm_numbers(space, &value, 1) && cap_reading_set(key, value) : cap_reading_clear(key);
    return done ? 1 : CAP_READING_WASM_REFUSED;
}

/* The one entry a host adds to its table to grant a module `reading`. */
#define CAP_READING_WASM_HOSTS { "cap_reading_set", CAP_WASM_HOST_SI, (void *) cap_reading_wasm_set }
