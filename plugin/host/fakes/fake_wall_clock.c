/* esp_timer_get_time() as the host's wall clock, for links that wait on real sockets (cap_ssdp's receive deadline);
 * the shim's own clock (esp_timer.h) never moves unless a test moves it, so a deadline on it never comes. @req PLG-45 @req PLG-116 */
#include <stdint.h>
#include <sys/time.h>

#include "esp_timer.h"

int64_t esp_timer_get_time(void)
{
    struct timeval now;
    gettimeofday(&now, NULL);
    return (int64_t) now.tv_sec * 1000000 + now.tv_usec;
}
