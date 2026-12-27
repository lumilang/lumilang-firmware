/* The account's blobs in memory, kept over a plugin's restart. @req SEC-29
 * @mirrors plugin/caps/cap_account/cap_account.c */
#include "cap_account.h"

#include <string.h>

static struct {
    char name[16];
    unsigned char bytes[CAP_ACCOUNT_VALUE_MAX];
    size_t length;
} s_kept[4];

static int slot_of(const char *name)
{
    for (int slot = 0; slot < 4; slot++) {
        if (s_kept[slot].length && !strcmp(s_kept[slot].name, name)) {
            return slot;
        }
    }
    return -1;
}

size_t cap_account_read(const char *name, void *bytes, size_t room)
{
    int slot = slot_of(name);
    if (slot < 0 || s_kept[slot].length > room) {
        return 0;
    }
    memcpy(bytes, s_kept[slot].bytes, s_kept[slot].length);
    return s_kept[slot].length;
}

bool cap_account_write(const char *name, const void *bytes, size_t length)
{
    int slot = slot_of(name);
    for (int free_slot = 0; slot < 0 && free_slot < 4; free_slot++) {
        slot = s_kept[free_slot].length ? -1 : free_slot;
    }
    if (slot < 0 || !length || length > CAP_ACCOUNT_VALUE_MAX || strlen(name) >= sizeof s_kept[slot].name) {
        return false;
    }
    strcpy(s_kept[slot].name, name);
    memcpy(s_kept[slot].bytes, bytes, length);
    s_kept[slot].length = length;
    return true;
}

void cap_account_erase(const char *name)
{
    int slot = slot_of(name);
    if (slot >= 0) {
        memset(&s_kept[slot], 0, sizeof s_kept[slot]);
    }
}
