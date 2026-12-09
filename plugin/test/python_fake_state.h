/* The fake renderer's state both python host tests share: keys a script set, read back as it would be. Included
 * by test_cap_python.c and peripherals_python.c, which add their own redraw and emit. @req PLG-102 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_python.h"
#include "python_vm.h"

#define STATE_KEYS 128
static struct { char key[CAP_PYTHON_KEY_BYTES], literal[CAP_PYTHON_LITERAL_MAX + 1]; } s_state[STATE_KEYS];
static int s_state_count;
static uint32_t s_now;

static int state_find(const char *key)
{
    for (int slot = 0; slot < s_state_count; slot++)
        if (!strcmp(s_state[slot].key, key)) return slot;
    return -1;
}

static bool fake_get(const char *key, cap_python_value_t *out)
{
    int slot = state_find(key);
    if (slot < 0) return false;
    const char *literal = s_state[slot].literal;
    memset(out, 0, sizeof *out);
    out->kind = literal[0] == '"' ? CAP_PYTHON_TEXT : CAP_PYTHON_NUMBER;   /* the fake holds no booleans */
    if (out->kind == CAP_PYTHON_TEXT && python_decode_literal(literal, out->text, sizeof out->text) >= sizeof out->text)
        out->kind = CAP_PYTHON_UNREADABLE;
    else if (out->kind == CAP_PYTHON_NUMBER) out->number = atof(literal);
    return true;
}

static size_t fake_get_text(const char *key, char *out, size_t room)
{
    int slot = state_find(key);
    if (slot < 0 || s_state[slot].literal[0] != '"') return (size_t) -1;
    return python_decode_literal(s_state[slot].literal, out, room);
}

static bool fake_set(const char *key, const char *literal)
{
    if (!strcmp(key, "unheld")) {   /* a renderer with no memory left for this key */
        cap_python_no_memory(key);
        return false;
    }
    int slot = state_find(key);
    if (slot < 0) {
        if (s_state_count == STATE_KEYS) return false;
        slot = s_state_count++;
    }
    snprintf(s_state[slot].key, sizeof s_state[slot].key, "%s", key);
    snprintf(s_state[slot].literal, sizeof s_state[slot].literal, "%s", literal);
    return true;
}

static uint32_t fake_now(void) { return s_now; }

static const char *literal_of(const char *key)
{
    int slot = state_find(key);
    return slot < 0 ? "" : s_state[slot].literal;
}
