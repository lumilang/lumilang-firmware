/* @req SEC-2 @req PLG-45. Any datagram as an SSDP answer, through cap_ssdp.c's header reader. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "../caps/cap_ssdp/cap_ssdp.c"

esp_err_t cap_tcp_up(void) { return ESP_OK; }
esp_log_level_t host_log_level = ESP_LOG_NONE;
int64_t esp_timer_get_time(void) { return 0; }

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)   // namecheck: ok libFuzzer's name
{
    char *message = strndup((const char *) data, size);
    char location[192], unique[128], tiny[4];
    header(message, "LOCATION", location, sizeof location);
    header(message, "USN", unique, sizeof unique);
    header(message, "LOCATION", tiny, sizeof tiny);
    free(message);
    return 0;
}
