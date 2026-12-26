/* @req OTA-23 @req OTA-3 @req OTA-24
 *
 * panel_ota.c driven through a failed transfer and the boot that follows it. The first boot runs in a child process, so
 * the second starts with every static fresh and only the RTC record carried over, as a software restart leaves it.
 */
#include <stdarg.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../main/panel_ota.c"

#define STORE_URL DEFAULT_MANIFEST
#define SERVER_URL "http://192.0.2.7:8123/api/lumilang/firmware/abc/firmware.json"

static int fails, checks;

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("FAIL: %s\n", what);
    }
}

/* What a boot asked for and did. */
static int s_store_requests, s_server_requests, s_installs, s_restarts, s_reports;
static bool s_transfer_breaks, s_server_gone;
static int s_server_misses;   /* this many of the server's next requests fail */
static const char *s_version;

esp_log_level_t host_log_level;
static const esp_app_desc_t RUNNING = {.version = "1.0"};
const esp_app_desc_t *esp_app_get_description(void) { return &RUNNING; }

struct esp_http_client { char url[320]; bool read; };
static struct esp_http_client s_client;

esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *config)
{
    snprintf(s_client.url, sizeof s_client.url, "%s", config->url);
    s_client.read = false;
    if (!strcmp(config->url, STORE_URL)) s_store_requests++;
    if (!strcmp(config->url, SERVER_URL)) s_server_requests++;
    return &s_client;
}

esp_err_t esp_http_client_open(esp_http_client_handle_t client, int write_length)
{
    (void) write_length;
    if (strcmp(client->url, SERVER_URL)) return ESP_OK;
    if (s_server_misses) {
        s_server_misses--;
        return ESP_FAIL;
    }
    return s_server_gone ? ESP_FAIL : ESP_OK;
}

int64_t esp_http_client_fetch_headers(esp_http_client_handle_t client) { (void) client; return 0; }
int esp_http_client_get_status_code(esp_http_client_handle_t client) { (void) client; return 200; }
esp_err_t esp_http_client_set_header(esp_http_client_handle_t client, const char *key, const char *value)
{
    (void) client, (void) key, (void) value;
    return ESP_OK;
}

/* The body is the version alone: the server publishes s_version, the store always a later one. */
int esp_http_client_read(esp_http_client_handle_t client, char *buffer, int length)
{
    if (client->read) return 0;
    client->read = true;
    return snprintf(buffer, (size_t) length, "%s", strcmp(client->url, STORE_URL) ? s_version : "3.0");
}

esp_err_t esp_http_client_close(esp_http_client_handle_t client) { (void) client; return ESP_OK; }
esp_err_t esp_http_client_cleanup(esp_http_client_handle_t client) { (void) client; return ESP_OK; }

ota_manifest_t *ota_manifest_read(const char *body, size_t length, const char *chip)
{
    static ota_manifest_t manifest;
    static char version[32];
    (void) length, (void) chip;
    snprintf(version, sizeof version, "%s", body);
    manifest = (ota_manifest_t) {.offered = true, .version = version, .url = "panel.bin"};
    return &manifest;
}

void ota_manifest_close(ota_manifest_t *manifest) { (void) manifest; }

esp_err_t esp_https_ota_begin(const esp_https_ota_config_t *config, esp_https_ota_handle_t *handle)
{
    (void) config;
    *handle = &s_client;
    return ESP_OK;
}

esp_err_t esp_https_ota_perform(esp_https_ota_handle_t handle) { (void) handle; return s_transfer_breaks ? ESP_FAIL : ESP_OK; }
bool esp_https_ota_is_complete_data_received(esp_https_ota_handle_t handle) { (void) handle; return !s_transfer_breaks; }
esp_err_t esp_https_ota_get_img_desc(esp_https_ota_handle_t handle, esp_app_desc_t *described)
{
    (void) handle, (void) described;
    return ESP_FAIL;
}
esp_err_t esp_https_ota_finish(esp_https_ota_handle_t handle) { (void) handle; s_installs++; return ESP_OK; }
esp_err_t esp_https_ota_abort(esp_https_ota_handle_t handle) { (void) handle; return ESP_OK; }
int esp_https_ota_get_image_len_read(esp_https_ota_handle_t handle) { (void) handle; return 0; }
int esp_https_ota_get_image_size(esp_https_ota_handle_t handle) { (void) handle; return 0; }

/* The timers and the plugin worker: run by settle(). */
struct esp_timer { void (*callback)(void *); bool armed; };
static struct esp_timer s_timers[4];
static int s_timer_count;
static plug_work_fn s_job;

esp_err_t esp_timer_create(const esp_timer_create_args_t *arguments, esp_timer_handle_t *out)
{
    s_timers[s_timer_count].callback = arguments->callback;
    *out = &s_timers[s_timer_count++];
    return ESP_OK;
}
esp_err_t esp_timer_start_once(esp_timer_handle_t timer, uint64_t microseconds) { (void) microseconds; timer->armed = true; return ESP_OK; }
esp_err_t esp_timer_stop(esp_timer_handle_t timer) { timer->armed = false; return ESP_OK; }
int64_t esp_timer_get_time(void) { return 0; }

bool plug_submit_firmware(plug_work_fn work, void *context)
{
    (void) context;
    if (s_job) return false;
    s_job = work;
    return true;
}

static void run_jobs(void)
{
    while (s_job) {
        plug_work_fn work = s_job;
        work(NULL);
        s_job = NULL;
    }
}

/* Runs what is queued, then lets every armed timer fire, `rounds` times. */
static void settle(int rounds)
{
    run_jobs();
    for (int round = 0; round < rounds; round++) {
        for (int timer = 0; timer < s_timer_count && !s_restarts; timer++) {
            if (!s_timers[timer].armed) continue;
            s_timers[timer].armed = false;
            s_timers[timer].callback(NULL);
            run_jobs();
        }
    }
}

void panel_restart_planned(void) { s_restarts++; }
bool panel_wifi_is_connected(void) { return true; }
BaseType_t xTaskCreate(TaskFunction_t task, const char *name, uint32_t stack, void *argument, UBaseType_t priority, TaskHandle_t *out)
{
    (void) task, (void) name, (void) stack, (void) argument, (void) priority, (void) out;
    return pdFAIL;
}
void vTaskDelay(TickType_t ticks) { (void) ticks; }
void vTaskDelete(TaskHandle_t task) { (void) task; }
uint32_t esp_random(void) { return 0; }
esp_reset_reason_t esp_reset_reason(void) { return ESP_RST_SW; }
esp_err_t esp_crt_bundle_attach(void *config) { (void) config; return ESP_OK; }

static const esp_partition_t *const SLOT;
const esp_partition_t *esp_ota_get_running_partition(void) { return SLOT; }
const esp_partition_t *esp_ota_get_last_invalid_partition(void) { return NULL; }
esp_err_t esp_ota_get_partition_description(const esp_partition_t *partition, esp_app_desc_t *described)
{
    (void) partition, (void) described;
    return ESP_FAIL;
}
esp_err_t esp_ota_get_state_partition(const esp_partition_t *partition, esp_ota_img_states_t *state)
{
    (void) partition;
    *state = ESP_OTA_IMG_VALID;
    return ESP_OK;
}
esp_err_t esp_ota_mark_app_valid_cancel_rollback(void) { return ESP_OK; }
esp_err_t esp_ota_mark_app_invalid_rollback_and_reboot(void) { return ESP_OK; }

/* An empty NVS. */
esp_err_t nvs_open(const char *space, nvs_open_mode_t mode, nvs_handle_t *handle) { (void) space, (void) mode; *handle = 1; return ESP_OK; }
void nvs_close(nvs_handle_t handle) { (void) handle; }
esp_err_t nvs_commit(nvs_handle_t handle) { (void) handle; return ESP_OK; }
esp_err_t nvs_erase_key(nvs_handle_t handle, const char *key) { (void) handle, (void) key; return ESP_OK; }
esp_err_t nvs_get_str(nvs_handle_t handle, const char *key, char *out, size_t *length) { (void) handle, (void) key, (void) out, (void) length; return ESP_FAIL; }
esp_err_t nvs_get_u8(nvs_handle_t handle, const char *key, uint8_t *out) { (void) handle, (void) key, (void) out; return ESP_FAIL; }
esp_err_t nvs_get_i32(nvs_handle_t handle, const char *key, int32_t *out) { (void) handle, (void) key, (void) out; return ESP_FAIL; }
esp_err_t nvs_set_str(nvs_handle_t handle, const char *key, const char *value) { (void) handle, (void) key, (void) value; return ESP_OK; }
esp_err_t nvs_set_u8(nvs_handle_t handle, const char *key, uint8_t value) { (void) handle, (void) key, (void) value; return ESP_OK; }
esp_err_t nvs_set_i32(nvs_handle_t handle, const char *key, int32_t value) { (void) handle, (void) key, (void) value; return ESP_OK; }
bool panel_nvs_text_get(const char *space, const char *key, char *out, size_t size) { (void) space, (void) key, (void) out, (void) size; return false; }
void panel_nvs_text_set(const char *space, const char *key, const char *value) { (void) space, (void) key, (void) value; }
int panel_nvs_byte_get(const char *space, const char *key, int fallback) { (void) space, (void) key; return fallback; }
void panel_nvs_byte_set(const char *space, const char *key, int value) { (void) space, (void) key, (void) value; }
void panel_nvs_erase(const char *space, const char *key) { (void) space, (void) key; }
void panel_config_settle(void) {}

bool ota_screen_begin(void) { return false; }
void ota_screen_failed(const char *why) { (void) why; }
void ota_screen_progress(int percent) { (void) percent; s_reports++; }   /* each one restarts the screen's 120 s */
bool ota_screen_store_clears(const char *version, bool asked) { (void) version, (void) asked; return false; }

bool store_app_ok(const char *published, const char *mine) { (void) published, (void) mine; return true; }
bool store_build_number_ok(uint32_t offered, uint32_t running, uint32_t floor) { (void) offered, (void) running, (void) floor; return true; }
const char *store_pick_url(const char *key, int count, const char *const *digests, const char *const *urls, const char *fallback)
{
    (void) key, (void) count, (void) digests, (void) urls;
    return fallback;
}
bool store_table_ok(const char *table, const char *target, const char *mine) { (void) table, (void) target, (void) mine; return true; }
bool store_url_dev_build(const char *version) { (void) version; return false; }
bool store_url_host(const char *url, char *host, size_t size) { (void) url; snprintf(host, size, "store"); return true; }
bool store_version_older(const char *offered, const char *running) { (void) offered, (void) running; return false; }

typedef void (*first_boot_t)(void);

/* Runs `first` in a child and takes over the RTC record it left; true when it restarted the panel. */
static bool restarted_after(first_boot_t first)
{
    int ends[2];
    memset(&s_receive, 0xa5, sizeof s_receive);   /* RTC memory at power-on */
    fflush(stdout);
    if (pipe(ends)) return false;
    pid_t child = fork();
    if (!child) {
        panel_ota_receive_only();
        first();
        bool wrote = write(ends[1], &s_receive, sizeof s_receive) == (ssize_t) sizeof s_receive;
        _exit(wrote && s_restarts ? 0 : 1);
    }
    close(ends[1]);
    bool read_whole = read(ends[0], &s_receive, sizeof s_receive) == (ssize_t) sizeof s_receive;
    close(ends[0]);
    int status = 0;
    waitpid(child, &status, 0);
    return read_whole && WIFEXITED(status) && !WEXITSTATUS(status);
}

static void server_update_breaks(void)
{
    s_version = "2.0";
    s_transfer_breaks = true;
    panel_ota_watch_start(NULL);
    run_jobs();
    ctrl_update_offer("managed", NULL);
    ctrl_update_offer(SERVER_URL, NULL);
    settle(1);
}

static void offer_without_the_word_breaks(void)
{
    s_version = "2.0";
    s_transfer_breaks = true;
    panel_ota_watch_start(NULL);
    run_jobs();
    ctrl_update_offer(SERVER_URL, NULL);
    settle(1);
}

static void managed_push_breaks(void)
{
    ctrl_update_offer("managed", NULL);
    panel_ota_receive_restart("a push", "a push lost its broker session");
}

static void store_update_breaks(void)
{
    s_transfer_breaks = true;
    panel_ota_watch_start(NULL);
    settle(2);
}

/* The boot that follows: no plugin, so no broker word; three rounds of the watch's timers. */
static void receive_boot(void)
{
    panel_ota_watch_start(NULL);
    settle(3);
}

/* Each case needs fresh statics, so it runs in a child of its own. */
static void scenario(first_boot_t first, void (*checks_after)(void), const char *name)
{
    int ends[2], counts[2] = {0, 1};
    fflush(stdout);
    if (pipe(ends)) {
        ok(false, name);
        return;
    }
    pid_t child = fork();
    if (!child) {
        checks = fails = 0;   /* only this case's are sent back */
        ok(restarted_after(first), name);
        ok(panel_ota_receive_only(), "the next boot only receives");
        checks_after();
        counts[0] = checks, counts[1] = fails;
        fflush(stdout);
        _exit(write(ends[1], counts, sizeof counts) == (ssize_t) sizeof counts ? 0 : 1);
    }
    close(ends[1]);
    if (read(ends[0], counts, sizeof counts) != (ssize_t) sizeof counts) counts[0] = 0, counts[1] = 1;
    close(ends[0]);
    waitpid(child, NULL, 0);
    checks += counts[0], fails += counts[1];
}

static void server_retried(void)
{
    s_version = "2.0";
    receive_boot();
    ok(!s_store_requests, "a server's update: the receive-only boot does not ask the store");
    ok(s_server_requests == 1 && s_installs == 1 && s_restarts == 1, "it fetches the server's offer again and installs it");
}

static void server_gone(void)
{
    s_version = "2.0";
    s_server_gone = true;
    receive_boot();
    int heard = s_reports;
    settle(10);
    ok(s_server_requests == 2 && s_reports == heard, "with the server gone it asks twice, then says nothing more and the screen ends the boot");
    ok(!s_store_requests && !s_installs, "with the server gone the store is still not asked");
}

static void server_late(void)
{
    s_version = "2.0";
    s_server_misses = 1;
    receive_boot();
    ok(!s_store_requests && s_server_requests == 2 && s_installs == 1, "a server that misses one request is asked again");
}

static void push_waits(void)
{
    receive_boot();
    ok(!s_store_requests && !s_installs, "a managed panel awaiting a push does not ask the store");
}

static void store_retried(void)
{
    receive_boot();
    ok(s_store_requests && s_installs == 1, "a store update is fetched from the store again and installed");
}

int main(void)
{
    scenario(server_update_breaks, server_retried, "a broken server update restarts the panel");
    scenario(server_update_breaks, server_gone, "a broken server update restarts the panel");
    scenario(server_update_breaks, server_late, "a broken server update restarts the panel");
    scenario(offer_without_the_word_breaks, server_gone, "a broken offer restarts the panel");
    scenario(managed_push_breaks, push_waits, "a broken push restarts the panel");
    scenario(store_update_breaks, store_retried, "a broken store update restarts the panel");
    printf("test_ota_receive: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
