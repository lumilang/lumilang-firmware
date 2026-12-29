/* @req PLG-30
 * @req PLAB-16
 * @req OTA-2
 * @req OTA-4
 *
 * The `esp_https_ota` + `esp_app_desc` + `esp_ota_ops` binding's double.
 *
 * @mirrors components/esp_https_ota/include/esp_https_ota.h
 * @mirrors components/esp_app_format/include/esp_app_desc.h
 * @mirrors components/app_update/include/esp_ota_ops.h
 * @mirrors components/esp_http_client/include/esp_http_client.h
 * @mirrors components/mbedtls/esp_crt_bundle/include/esp_crt_bundle.h
 *   refuse  a manifest URL no scenario answered   -> esp_http_client_open()
 *                                                    fails, nothing read
 *   refuse  a manifest answered with a status     -> the body is readable and
 *           other than 200                          the status is that status,
 *                                                    as the real client does
 *   refuse  esp_https_ota_begin() when the        -> ESP_FAIL, handle untouched
 *           scenario said the download is refused
 *   refuse  a download that stops short           -> perform() returns ESP_FAIL
 *                                                    and is_complete_data_received()
 *                                                    is false, both, because
 *                                                    panel_ota.c checks both
 *   accept  a download that completes             -> IN_PROGRESS per chunk,
 *                                                    then ESP_OK
 *   accept  esp_ota_get_state_partition()         -> the scripted state
 *   accept  esp_ota_mark_app_valid_cancel_rollback -> ESP_OK, and the image is
 *                                                    recorded as confirmed
 *
 * The two refusals that carry weight are the download that stops short and
 * the version comparison, and they are opposite kinds of thing.
 *
 * panel_ota.c's install() treats `err != ESP_OK || !is_complete_data_received()`
 * as one condition, because the real API can return ESP_OK from the last
 * perform() on a connection that closed early. A double that made those two
 * agree would collapse the condition and leave half of it untested - so they
 * are separately scriptable here, and a truncated download reports exactly
 * what the real one reports.
 *
 * The version comparison is where a bug would be permanent rather than
 * visible. `!strcmp(version, panel_ota_running_version())` decides whether a
 * panel installs, and what it compares against is esp_app_get_description()'s
 * `version` - which on a device is stamped into the binary and cannot be
 * wrong, and on a host is whatever a scenario said. That is the point: PLG-5
 * puts the set id in that string, so a scenario can put a panel on the wrong
 * channel and watch what store_app_ok() does about it, which is a state no
 * emulator run can be talked into.
 *
 * What this cannot see, and OTA-2 is the requirement for it: nothing here is
 * signed, and nothing here writes an app slot. There is no second partition,
 * no bootloader, and no reboot - probation and rollback are modelled as the
 * state machine the bootloader would have left behind, not as one. An image
 * that would not boot is an image this tier calls installed.
 */
#include <stdio.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_https_ota.h"
#include "esp_ota_ops.h"
#include "platform.h"

#define URL_MAX  384
#define BODY_MAX 2048

static esp_app_desc_t s_desc;
static bool           s_have_desc;

static char s_murl[URL_MAX];
static char s_mbody[BODY_MAX];
static int  s_mstatus = 200;
static bool s_fetch_fails;

static char s_last_url[URL_MAX];
static bool s_last_verified;
static int  s_fetches, s_installs, s_aborts;

static int  s_img_size = 512 * 1024;
static int  s_img_chunk = 64 * 1024;
static int  s_stop_at = -1;
static bool s_begin_fails, s_finish_fails;

static int  s_state = ESP_OTA_IMG_VALID;
static bool s_confirmed;

/* ---------------------------------------------------------- esp_app_desc */

const esp_app_desc_t *esp_app_get_description(void)
{
    /* NULL, not a blank struct, when no scenario said what this image is.
     * Every caller in panel/main tests the pointer - `d ? d->version : "?"` -
     * and a double that always answered would leave that branch unreachable
     * on a tier where it is the only place it can be reached at all. */
    return s_have_desc ? &s_desc : NULL;
}

/* -------------------------------------------------------- esp_crt_bundle */

/* Weak: the live panel's real_tls.c verifies for real. */
#pragma weak esp_crt_bundle_attach
esp_err_t esp_crt_bundle_attach(void *conf)
{
    (void) conf;
    return ESP_OK;
}

/* panel/main/tls_dates.c: the bundle's attach with no date judged, which is all this tier's attach does. */
esp_err_t tls_dates_undated(void *config)
{
    return esp_crt_bundle_attach(config);
}

/* ------------------------------------------------------- esp_http_client */

struct esp_http_client {
    char url[URL_MAX];
    bool verified;
    int  read_at;
    bool open;
};

static struct esp_http_client s_client;

esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *config)
{
    if (!config || !config->url) {
        return NULL;
    }
    memset(&s_client, 0, sizeof(s_client));
    snprintf(s_client.url, sizeof(s_client.url), "%s", config->url);
    s_client.verified = config->crt_bundle_attach != NULL;
    snprintf(s_last_url, sizeof(s_last_url), "%s", config->url);
    s_last_verified = s_client.verified;
    return &s_client;
}

/* Accepted and not modelled: this double answers 200 and sends no ETag, so a host panel never asks conditionally. */
esp_err_t esp_http_client_set_header(esp_http_client_handle_t client, const char *key, const char *value)
{
    (void) key;
    (void) value;
    return client ? ESP_OK : ESP_ERR_INVALID_ARG;
}

esp_err_t esp_http_client_open(esp_http_client_handle_t client, int write_len)
{
    (void) write_len;
    if (!client) {
        return ESP_ERR_INVALID_ARG;
    }
    s_fetches++;
    if (s_fetch_fails || !s_murl[0] || strcmp(s_murl, client->url) != 0) {
        return ESP_FAIL;
    }
    client->open = true;
    client->read_at = 0;
    return ESP_OK;
}

int64_t esp_http_client_fetch_headers(esp_http_client_handle_t client)
{
    return (client && client->open) ? (int64_t) strlen(s_mbody) : -1;
}

int esp_http_client_read(esp_http_client_handle_t client, char *buffer, int len)
{
    if (!client || !client->open || !buffer || len <= 0) {
        return -1;
    }
    int have = (int) strlen(s_mbody) - client->read_at;
    if (have <= 0) {
        return 0;
    }
    int n = have < len ? have : len;
    memcpy(buffer, s_mbody + client->read_at, (size_t) n);
    client->read_at += n;
    return n;
}

int esp_http_client_get_status_code(esp_http_client_handle_t client)
{
    return (client && client->open) ? s_mstatus : 0;
}

esp_err_t esp_http_client_close(esp_http_client_handle_t client)
{
    if (client) {
        client->open = false;
    }
    return ESP_OK;
}

esp_err_t esp_http_client_cleanup(esp_http_client_handle_t client)
{
    (void) client;
    return ESP_OK;
}

/* -------------------------------------------------------- esp_https_ota */

struct ota_run {
    int  read;
    bool complete;
};
static struct ota_run s_run;

esp_err_t esp_https_ota_begin(const esp_https_ota_config_t *ota_config,
                              esp_https_ota_handle_t *handle)
{
    if (!ota_config || !ota_config->http_config || !handle) {
        return ESP_ERR_INVALID_ARG;
    }
    snprintf(s_last_url, sizeof(s_last_url), "%s", ota_config->http_config->url);
    s_last_verified = ota_config->http_config->crt_bundle_attach != NULL;
    if (s_begin_fails) {
        return ESP_FAIL;            /* handle untouched, as the real one does */
    }
    memset(&s_run, 0, sizeof(s_run));
    *handle = &s_run;
    return ESP_OK;
}

esp_err_t esp_https_ota_perform(esp_https_ota_handle_t h)
{
    struct ota_run *r = h;
    if (!r) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_stop_at >= 0 && r->read >= s_stop_at) {
        return ESP_FAIL;
    }
    r->read += s_img_chunk;
    if (r->read < s_img_size) {
        return ESP_ERR_HTTPS_OTA_IN_PROGRESS;
    }
    r->read = s_img_size;
    r->complete = true;
    return ESP_OK;
}

bool esp_https_ota_is_complete_data_received(esp_https_ota_handle_t h)
{
    struct ota_run *r = h;
    return r && r->complete;
}

esp_err_t esp_https_ota_finish(esp_https_ota_handle_t h)
{
    struct ota_run *r = h;
    if (!r) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_finish_fails) {
        return ESP_FAIL;
    }
    s_installs++;
    /* A written slot is on probation until something confirms it. That is
     * OTA-4's whole mechanism, and it is the state the next boot reads. */
    s_state = ESP_OTA_IMG_PENDING_VERIFY;
    s_confirmed = false;
    return ESP_OK;
}

esp_err_t esp_https_ota_abort(esp_https_ota_handle_t h)
{
    (void) h;
    s_aborts++;
    return ESP_OK;
}

int esp_https_ota_get_image_len_read(esp_https_ota_handle_t h)
{
    struct ota_run *r = h;
    return r ? r->read : 0;
}

int esp_https_ota_get_image_size(esp_https_ota_handle_t h)
{
    (void) h;
    return s_img_size;
}

/* No image bytes here, so no header: the real call's ESP_FAIL, and the caller downloads on. */
esp_err_t esp_https_ota_get_img_desc(esp_https_ota_handle_t h, esp_app_desc_t *d)
{
    (void) h;
    (void) d;
    return ESP_FAIL;
}

/* ---------------------------------------------------------- esp_ota_ops */

/* One partition, and the OS never looks inside it. */
static struct esp_partition_t *s_running = (struct esp_partition_t *) 0x1;

const esp_partition_t *esp_ota_get_running_partition(void) { return s_running; }

esp_err_t esp_ota_get_state_partition(const esp_partition_t *partition,
                                      esp_ota_img_states_t *ota_state)
{
    if (!partition || !ota_state) {
        return ESP_ERR_INVALID_ARG;
    }
    *ota_state = (esp_ota_img_states_t) s_state;
    return ESP_OK;
}

/* No second slot, so no image was ever rolled back. */
const esp_partition_t *esp_ota_get_last_invalid_partition(void) { return NULL; }

esp_err_t esp_ota_get_partition_description(const esp_partition_t *partition, esp_app_desc_t *app_desc)
{
    (void) partition;
    (void) app_desc;
    return ESP_ERR_NOT_FOUND;
}

esp_err_t esp_ota_mark_app_invalid_rollback_and_reboot(void)
{
    s_state = ESP_OTA_IMG_INVALID;
    return ESP_FAIL;
}

esp_err_t esp_ota_mark_app_valid_cancel_rollback(void)
{
    s_confirmed = true;
    s_state = ESP_OTA_IMG_VALID;
    return ESP_OK;
}

/* --------------------------------------------------- what a scenario drives */

void fake_ota_reset(void)
{
    memset(&s_desc, 0, sizeof(s_desc));
    s_have_desc = false;
    s_murl[0] = s_mbody[0] = '\0';
    s_mstatus = 200;
    s_fetch_fails = false;
    s_last_url[0] = '\0';
    s_last_verified = false;
    s_fetches = s_installs = s_aborts = 0;
    s_img_size = 512 * 1024;
    s_img_chunk = 64 * 1024;
    s_stop_at = -1;
    s_begin_fails = s_finish_fails = false;
    s_state = ESP_OTA_IMG_VALID;
    s_confirmed = false;
}

void fake_app_desc(const char *version, const char *project_name)
{
    memset(&s_desc, 0, sizeof(s_desc));
    s_desc.magic_word = ESP_APP_DESC_MAGIC_WORD;
    snprintf(s_desc.version, sizeof(s_desc.version), "%s", version ? version : "");
    snprintf(s_desc.project_name, sizeof(s_desc.project_name), "%s",
             project_name ? project_name : "");
    /* The real descriptor's `date` and `time` are `__DATE__` and `__TIME__`
     * from the build that produced the image; here they are this harness's,
     * which is the same statement about the same thing - "when was the code
     * that is running compiled". A scenario does not say them because there is
     * nothing for a scenario to decide: leaving them zeroed left a caller that
     * reads them (the launcher's title) with an empty string on the one tier
     * that can photograph it. */
    snprintf(s_desc.date, sizeof(s_desc.date), "%s", __DATE__);
    snprintf(s_desc.time, sizeof(s_desc.time), "%s", __TIME__);
    s_have_desc = true;
}

void fake_ota_manifest(const char *url, const char *body)
{
    snprintf(s_murl, sizeof(s_murl), "%s", url ? url : "");
    snprintf(s_mbody, sizeof(s_mbody), "%s", body ? body : "");
    s_fetch_fails = false;
}

void fake_ota_manifest_status(int status) { s_mstatus = status; }
void fake_ota_fetch_fail(void)            { s_fetch_fails = true; }

void fake_ota_image(int size, int chunk)
{
    s_img_size = size;
    s_img_chunk = chunk > 0 ? chunk : 1;
}

void fake_ota_download_fails_at(int bytes) { s_stop_at = bytes; }
void fake_ota_finish_fails(void)           { s_finish_fails = true; }
void fake_ota_begin_fails(void)            { s_begin_fails = true; }

void fake_ota_set_state(int state) { s_state = state; }
int  fake_ota_state(void)          { return s_state; }
bool fake_ota_confirmed(void)      { return s_confirmed; }

const char *fake_ota_last_url(void)   { return s_last_url; }
bool        fake_ota_last_verified(void) { return s_last_verified; }
int         fake_ota_fetch_count(void)   { return s_fetches; }
int         fake_ota_install_count(void) { return s_installs; }
int         fake_ota_abort_count(void)   { return s_aborts; }
