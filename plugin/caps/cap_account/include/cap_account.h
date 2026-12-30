#pragma once
/* @req SEC-29. What keeps a panel in a person's account: a key, a certificate and what was agreed, as named blobs in an NVS namespace of its
 * own, which neither a plugin's `keep` nor the panel's settings reach. For mcp-link alone (test_mcp_app.py). */
#include <stdbool.h>
#include <stddef.h>

#define CAP_ACCOUNT_VALUE_MAX 1536
/* The bytes kept under `name`, or 0 when there are none or they do not fit `room`. */
size_t cap_account_read(const char *name, void *bytes, size_t room);
/* Whole or not at all, a cut of power included. */
bool cap_account_write(const char *name, const void *bytes, size_t length);
void cap_account_erase(const char *name);
