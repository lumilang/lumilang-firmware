/* The `i2c` capability's logic, platform-free: grants, limits, handles. i2c_backend_esp.c is the bus. @req PLG-104 */
#include "cap_i2c.h"

#include <string.h>

#include "i2c_backend.h"

/* A handle is slot | generation << 3, so a closed handle never names the slot's next owner. */
#define SLOT_BITS 3u
#define SLOT_MASK ((1u << SLOT_BITS) - 1u)
#define SCAN_PROBE_MS 2u   /* an address-only probe takes 0.1 ms at 100 kHz: eight stay inside a 20 ms handler */

typedef struct {
    cap_i2c_grant_t grant;
    uint8_t generation;   /* 0: free */
} slot_t;

static slot_t s_slots[CAP_I2C_HANDLES_MAX];
static uint8_t s_generation;

/* plugc's table for the set (plugin_set.c); a set with no grant links these. */
__attribute__((weak)) const cap_i2c_grant_t i2c_grants[1];
__attribute__((weak)) const size_t i2c_grant_count;

const cap_i2c_grant_t *cap_i2c_grant_for(const char *plugin_id)
{
    for (size_t index = 0; plugin_id && index < i2c_grant_count; index++) {
        if (!strcmp(i2c_grants[index].owner, plugin_id)) return &i2c_grants[index];
    }
    return NULL;
}

static void table_lock(const cap_i2c_backend_t *backend)
{
    if (backend->lock) backend->lock();
}

static void table_unlock(const cap_i2c_backend_t *backend)
{
    if (backend->unlock) backend->unlock();
}

static bool address_valid(uint8_t address) { return address >= 0x08 && address <= 0x77; }

int32_t cap_i2c_open(const cap_i2c_grant_t *grant)
{
    const cap_i2c_backend_t *backend = cap_i2c_platform();
    if (!grant) return CAP_I2C_ERR_DENIED;   /* the plugin's manifest grants none */
    if (!grant->owner[0] || !memchr(grant->owner, '\0', sizeof grant->owner) ||
        grant->address_count > CAP_I2C_ADDRESSES_MAX)
        return CAP_I2C_ERR_ARGUMENT;
    if (grant->address_count == 0) return CAP_I2C_ERR_DENIED;
    for (size_t index = 0; index < grant->address_count; index++) {
        if (!address_valid(grant->addresses[index])) return CAP_I2C_ERR_ARGUMENT;
    }
    if (!backend || !backend->bus_exposed(grant->bus)) return CAP_I2C_ERR_NO_BUS;
    int32_t handle = CAP_I2C_ERR_FULL;
    table_lock(backend);
    for (uint32_t slot = 0; slot < CAP_I2C_HANDLES_MAX; slot++) {
        if (s_slots[slot].generation) continue;
        s_generation = (uint8_t) (s_generation % 255u + 1u);
        s_slots[slot].grant = *grant;
        s_slots[slot].generation = s_generation;
        handle = (int32_t) (slot | (uint32_t) s_generation << SLOT_BITS);
        break;
    }
    table_unlock(backend);
    return handle;
}

/* The grant behind an open handle, copied out so a concurrent close cannot change it mid-transfer. */
static int32_t grant_of(int32_t handle, cap_i2c_grant_t *out)
{
    const cap_i2c_backend_t *backend = cap_i2c_platform();
    uint32_t slot = (uint32_t) handle & SLOT_MASK;
    if (handle <= 0 || !backend || slot >= CAP_I2C_HANDLES_MAX) return CAP_I2C_ERR_HANDLE;
    int32_t result = CAP_I2C_ERR_HANDLE;
    table_lock(backend);
    if (s_slots[slot].generation && s_slots[slot].generation == (uint32_t) handle >> SLOT_BITS) {
        *out = s_slots[slot].grant;
        result = 0;
    }
    table_unlock(backend);
    return result;
}

bool cap_i2c_owned(int32_t handle, const char *owner)
{
    cap_i2c_grant_t grant;
    return owner && grant_of(handle, &grant) == 0 && !strncmp(grant.owner, owner, CAP_I2C_OWNER_BYTES);
}

static bool granted(const cap_i2c_grant_t *grant, uint8_t address)
{
    for (size_t index = 0; index < grant->address_count; index++) {
        if (grant->addresses[index] == address) return true;
    }
    return false;
}

static uint32_t clamp_timeout(uint32_t timeout_ms)
{
    return timeout_ms == 0 ? 1u : timeout_ms > CAP_I2C_TIMEOUT_MAX_MS ? CAP_I2C_TIMEOUT_MAX_MS : timeout_ms;
}

/* Every refusal before the bus is touched; 0 when the transfer may go. */
static int32_t admit(int32_t handle, uint8_t address, cap_i2c_grant_t *grant)
{
    int32_t found = grant_of(handle, grant);
    if (found < 0) return found;
    if (!address_valid(address)) return CAP_I2C_ERR_ARGUMENT;
    if (!granted(grant, address) || cap_i2c_platform()->address_reserved(grant->bus, address)) return CAP_I2C_ERR_DENIED;
    return 0;
}

int32_t cap_i2c_write_read(int32_t handle, uint8_t address, const uint8_t *data, size_t length, uint8_t *reply,
                           size_t reply_length, uint32_t timeout_ms)
{
    cap_i2c_grant_t grant;
    int32_t admitted = admit(handle, address, &grant);
    if (admitted < 0) return admitted;
    if ((length && !data) || (reply_length && !reply) || (!length && !reply_length)) return CAP_I2C_ERR_ARGUMENT;
    if (length > CAP_I2C_TRANSFER_MAX || reply_length > CAP_I2C_TRANSFER_MAX) return CAP_I2C_ERR_SIZE;
    int32_t moved = cap_i2c_platform()->transfer(grant.bus, address, data, length, reply, reply_length,
                                                 clamp_timeout(timeout_ms));
    return moved < 0 ? moved : (int32_t) (reply_length ? reply_length : length);
}

int32_t cap_i2c_write(int32_t handle, uint8_t address, const uint8_t *data, size_t length, uint32_t timeout_ms)
{
    if (!length) return CAP_I2C_ERR_ARGUMENT;
    return cap_i2c_write_read(handle, address, data, length, NULL, 0, timeout_ms);
}

int32_t cap_i2c_read(int32_t handle, uint8_t address, uint8_t *data, size_t length, uint32_t timeout_ms)
{
    if (!length) return CAP_I2C_ERR_ARGUMENT;
    return cap_i2c_write_read(handle, address, NULL, 0, data, length, timeout_ms);
}

/* @cost O(addresses) probes; addresses <= CAP_I2C_ADDRESSES_MAX */
int32_t cap_i2c_scan(int32_t handle, uint8_t *found, size_t room)
{
    cap_i2c_grant_t grant;
    int32_t known = grant_of(handle, &grant);
    if (known < 0) return known;
    if (!found && room) return CAP_I2C_ERR_ARGUMENT;
    size_t count = 0;
    for (size_t index = 0; index < grant.address_count; index++) {
        uint8_t address = grant.addresses[index];
        if (cap_i2c_platform()->address_reserved(grant.bus, address)) continue;
        if (cap_i2c_platform()->probe(grant.bus, address, SCAN_PROBE_MS) != 0) continue;
        if (count == room) return CAP_I2C_ERR_SIZE;
        found[count++] = address;
    }
    return (int32_t) count;
}

/* Frees `slot` when it is live and `generation` (0: any) and `owner` (NULL: any) match; whether it did. */
static bool release(uint32_t slot, uint32_t generation, const char *owner)
{
    const cap_i2c_backend_t *backend = cap_i2c_platform();
    table_lock(backend);
    bool live = s_slots[slot].generation && (!generation || s_slots[slot].generation == generation);
    if (live && owner) live = !strncmp(s_slots[slot].grant.owner, owner, CAP_I2C_OWNER_BYTES);
    if (live) s_slots[slot].generation = 0;
    table_unlock(backend);
    return live;
}

int32_t cap_i2c_close(int32_t handle)
{
    uint32_t slot = (uint32_t) handle & SLOT_MASK, generation = (uint32_t) handle >> SLOT_BITS;
    if (handle <= 0 || slot >= CAP_I2C_HANDLES_MAX || !generation) return CAP_I2C_ERR_HANDLE;
    return release(slot, generation, NULL) ? 0 : CAP_I2C_ERR_HANDLE;
}

size_t cap_i2c_close_owner(const char *owner)
{
    size_t closed = 0;
    for (uint32_t slot = 0; owner && slot < CAP_I2C_HANDLES_MAX; slot++) closed += release(slot, 0, owner);
    return closed;
}

const char *cap_i2c_error_name(int32_t code)
{
    static const char *const names[] = {"argument", "no-bus", "denied", "full", "handle",
                                         "size", "nack", "timeout", "io"};
    if (code >= 0) return "ok";
    return (size_t) -code <= sizeof names / sizeof names[0] ? names[-code - 1] : "unknown";
}
