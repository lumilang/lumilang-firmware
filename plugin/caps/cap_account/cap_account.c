/* @req SEC-29 */
#include "cap_account.h"

#include "nvs.h"

#define NAMESPACE "account"

size_t cap_account_read(const char *name, void *bytes, size_t room)
{
    nvs_handle_t handle;
    size_t length = room;
    if (nvs_open(NAMESPACE, NVS_READONLY, &handle) != ESP_OK) {
        return 0;
    }
    esp_err_t read = nvs_get_blob(handle, name, bytes, &length);
    nvs_close(handle);
    return read == ESP_OK ? length : 0;
}

bool cap_account_write(const char *name, const void *bytes, size_t length)
{
    nvs_handle_t handle;
    if (length > CAP_ACCOUNT_VALUE_MAX || nvs_open(NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) {
        return false;
    }
    bool kept = nvs_set_blob(handle, name, bytes, length) == ESP_OK && nvs_commit(handle) == ESP_OK;
    nvs_close(handle);
    return kept;
}

void cap_account_erase(const char *name)
{
    nvs_handle_t handle;
    if (nvs_open(NAMESPACE, NVS_READWRITE, &handle) == ESP_OK) {
        nvs_erase_key(handle, name);
        nvs_commit(handle);
        nvs_close(handle);
    }
}
