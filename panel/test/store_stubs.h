/* The store and OTA-hold answers panel_setup.c links against, for host tests that do not exercise them. */
#pragma once

void panel_store_channel(char *out, size_t n) { strlcpy(out, "", n); }
bool panel_store_set(char *out, size_t n) { (void) out; (void) n; return false; }
bool panel_store_following_store(void) { return false; }
esp_err_t panel_store_unfollow(void) { return ESP_OK; }
esp_err_t panel_store_follow(const char *url, char *why, size_t n)
{
    (void) url; (void) why; (void) n;
    return ESP_OK;
}
bool panel_ota_held(void) { return false; }
