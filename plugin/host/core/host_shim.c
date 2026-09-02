/* @req PLG-21
 *
 * The pieces of ESP-IDF a plugin's logic touches that are not capabilities:
 * an error-name table, a log level, a clock and a random source. Each one is
 * a place the host differs from the board, and each is small enough that the
 * difference is visible in a page rather than buried in a port layer.
 *
 * Tasks used to be here too. They are now host_tasks.c, because modelling
 * them properly took a scheduler.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_err.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"

/* ------------------------------------------------------------------ errors */

const char *esp_err_to_name(esp_err_t code)
{
    switch (code) {
    case ESP_OK:                     return "ESP_OK";
    case ESP_FAIL:                   return "ESP_FAIL";
    case ESP_ERR_NO_MEM:             return "ESP_ERR_NO_MEM";
    case ESP_ERR_INVALID_ARG:        return "ESP_ERR_INVALID_ARG";
    case ESP_ERR_INVALID_STATE:      return "ESP_ERR_INVALID_STATE";
    case ESP_ERR_INVALID_SIZE:       return "ESP_ERR_INVALID_SIZE";
    case ESP_ERR_NOT_FOUND:          return "ESP_ERR_NOT_FOUND";
    case ESP_ERR_NOT_SUPPORTED:      return "ESP_ERR_NOT_SUPPORTED";
    case ESP_ERR_TIMEOUT:            return "ESP_ERR_TIMEOUT";
    case ESP_ERR_INVALID_RESPONSE:   return "ESP_ERR_INVALID_RESPONSE";
    case ESP_ERR_INVALID_CRC:        return "ESP_ERR_INVALID_CRC";
    case ESP_ERR_INVALID_VERSION:    return "ESP_ERR_INVALID_VERSION";
    case ESP_ERR_INVALID_MAC:        return "ESP_ERR_INVALID_MAC";
    case ESP_ERR_NOT_FINISHED:       return "ESP_ERR_NOT_FINISHED";
    case ESP_ERR_NOT_ALLOWED:        return "ESP_ERR_NOT_ALLOWED";
    /* esp_http_client's base. A plugin that distinguishes "could not connect"
     * from "the store sent nonsense" is reading these, so a double that can
     * inject one has to be able to name it. */
    case 0x7000:                     return "ESP_ERR_HTTP_BASE";
    case 0x7001:                     return "ESP_ERR_HTTP_MAX_REDIRECT";
    case 0x7002:                     return "ESP_ERR_HTTP_CONNECT";
    case 0x7003:                     return "ESP_ERR_HTTP_WRITE_DATA";
    case 0x7004:                     return "ESP_ERR_HTTP_FETCH_HEADER";
    case 0x7005:                     return "ESP_ERR_HTTP_INVALID_TRANSPORT";
    case 0x7006:                     return "ESP_ERR_HTTP_CONNECTING";
    case 0x7007:                     return "ESP_ERR_HTTP_EAGAIN";
    default:                         break;
    }
    return "UNKNOWN ERROR";
}

/* --------------------------------------------------------------- log level */

esp_log_level_t host_log_level = ESP_LOG_WARN;

void esp_log_level_set(const char *tag, esp_log_level_t level)
{
    (void) tag;                       /* per-tag levels are not modelled */
    host_log_level = level;
}

/* ------------------------------------------------------------------- clock */

static int64_t s_now_us;

int64_t esp_timer_get_time(void) { return s_now_us; }
void host_clock_set_us(int64_t us) { s_now_us = us; }
void host_clock_advance_us(int64_t us) { s_now_us += us; }

/* ------------------------------------------------------------------ random */

/* xorshift32. Not entropy, and nothing here pretends otherwise; what it buys
 * is a run id that is the same on every run so a test can assert on it. */
static uint32_t s_rng = 0x2545f491u;

void host_random_seed(uint32_t seed) { s_rng = seed ? seed : 1u; }

uint32_t esp_random(void)
{
    s_rng ^= s_rng << 13;
    s_rng ^= s_rng >> 17;
    s_rng ^= s_rng << 5;
    return s_rng;
}

/* ------------------------------------------------- ESP_ERROR_CHECK, failing
 *
 * @req PLG-30
 *
 * On a device this aborts and the board reboots into the last image that
 * worked. Aborting here too is the faithful thing and the useful one: the
 * lines after a failed ESP_ERROR_CHECK are unreachable on hardware, and a
 * harness that logged and carried on would run them and call the result a
 * boot. panel/main uses the macro exactly where it has no answer - the netif
 * stack, the radio, the NVS bring-up - so reaching this is a scenario that
 * refused something the OS cannot proceed without, which is worth a name and
 * a line number rather than a stack trace.
 */
void host_error_check_failed(esp_err_t rc, const char *expr,
                             const char *file, int line)
{
    fflush(stdout);
    fprintf(stderr, "\nESP_ERROR_CHECK failed: %s (%s) at %s:%d\n"
                    "  On a board this aborts and the bootloader rolls back.\n"
                    "  Here it means a platform double refused something the\n"
                    "  OS has no branch for - script it, or expect this.\n",
            expr, esp_err_to_name(rc), file, line);
    abort();
}
