/* @req HW-1
 * @req PROV-1
 *
 * Wi-Fi that asks once.
 *
 * A panel on a wall cannot be asked for a password, so the only acceptable
 * number of times to ask is once, on the first boot, and never again unless
 * someone says to forget. Credentials go in NVS, which survives both a reboot
 * and an app update.
 *
 * With nothing stored it becomes an access point and serves a single page.
 * There is no captive-portal DNS trickery here: the SSID says what to do and
 * the page is at the gateway address, which is one instruction rather than a
 * mechanism that behaves differently on every phone.
 *
 * It also asks on the glass. A board with a working touchscreen has an input
 * device already attached to it, and telling someone standing in front of one
 * to fetch a phone, leave their own network, join an access point named after
 * a MAC address and type an IP is a worse instruction than a list of networks
 * and a keyboard. The two routes write the same two NVS keys and reboot the
 * same way, so neither is a special case of the other.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "nvs.h"

#include "hex_text.h"
#include "panel.h"
#include "panel_outputs_esp.h"
#include "power_sleep.h"

static const char *TAG = "wifi";

#define NS         "wifi"
#define RETRY_MAX  6
#define SSID_BYTES 32
#define PASS_BYTES 64
#define SERVER_LINE_BYTES 272   /* the longest line the capability keeps; test_wifi_portal.c sends it */

/* Ships with the capability; weak so an image without it links. The page passes the line on unread. */
__attribute__((weak)) bool cap_mqtt_server_line_keep(char *line);

static panel_wifi_cb_t s_cb;
static bool            s_connected;
static char            s_ssid[33];
static int             s_retries;
static httpd_handle_t  s_portal;
/* Whether this boot has credentials to use. Without it the station interface
 * - which exists unprovisioned only so the screen can scan - would answer its
 * own START event by trying to connect to nothing, fail, back off, and retry
 * for as long as the panel is on, with a scan competing for the radio the
 * whole time. */
static bool            s_have_creds;
static bool            s_hinted;   /* the join in progress names a channel and access point from before the sleep */

static bool creds_load(char *ssid, size_t ns, char *pass, size_t np)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    bool ok = nvs_get_str(h, "ssid", ssid, &ns) == ESP_OK
           && nvs_get_str(h, "pass", pass, &np) == ESP_OK;
    nvs_close(h);
    return ok && ssid[0];
}

esp_err_t panel_wifi_store(const char *ssid, const char *pass)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_str(h, "ssid", ssid);
    if (err == ESP_OK) {
        err = nvs_set_str(h, "pass", pass);
    }
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

void panel_wifi_forget(void)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_all(h);
        nvs_commit(h);
        nvs_close(h);
    }
}

#if PANEL_SIM
/* The emulator has no Wi-Fi peripheral, so panel_wifi_start() below - the
 * only place that ever moves s_connected off its default - is never called
 * for this build (see main.c) and the field above would read false for the
 * life of the board. The bench's own network is real: an OpenCores MAC
 * behind lwIP, brought up on demand by whichever capability first needs one
 * (cap_tcp_up(), plugin/caps/cap_tcp/cap_tcp.c) rather than announced by an
 * event this file could listen for. So this asks the netif directly instead
 * of trusting a flag nothing in a sim build would ever set - the same "ask
 * every time, do not cache" answer cap_tcp_up() itself gives, for the same
 * reason: a lease can come and go, and answering honestly is what lets
 * panel_ota.c's watch and manual check (OTA-3) mean something on the bench
 * rather than reporting "no network yet" on every boot regardless of what is
 * actually reachable. A set composed with no networking capability has no
 * netif to ask at all, which is reported as not connected rather than
 * dereferencing a null handle. */
bool panel_wifi_is_connected(void)
{
    esp_netif_t *eth = esp_netif_get_handle_from_ifkey("ETH_DEF");
    if (!eth) {
        return false;
    }
    esp_netif_ip_info_t ip;
    return esp_netif_get_ip_info(eth, &ip) == ESP_OK && ip.ip.addr != 0;
}
#else
bool panel_wifi_is_connected(void) { return s_connected; }
#endif

bool panel_wifi_have_creds(void)
{
    char ssid[64] = "", pass[80] = "";
    return creds_load(ssid, sizeof(ssid), pass, sizeof(pass));
}

/* ------------------------------------------------------------- scanning */

/* A scan takes seconds, so it runs on its own task and an LVGL timer picks the
 * answer up. The handover is one flag written last: `s_scanning` going false
 * publishes the result, nothing reads it while it is true, and the rows are
 * heap held only until the one read that takes them. @req PROV-3 */
static panel_wifi_ap_t *s_found;     /* NULL when there is none */
static int              s_found_n;
static bool             s_scanning;  /* __atomic: the screen and the console both start scans */

/* One access point into the rows: one row per name, the strongest signal, strongest first; a hidden name is none. */
static int row_add(panel_wifi_ap_t *rows, int count, const wifi_ap_record_t *record)
{
    const char *ssid = (const char *) record->ssid;
    bool open = record->authmode == WIFI_AUTH_OPEN;
    if (!ssid[0]) {
        return count;
    }
    int at = 0;
    while (at < count && strcmp(rows[at].ssid, ssid)) {
        at++;
    }
    if (at == count) {
        rows[count++] = (panel_wifi_ap_t) {.rssi = record->rssi, .open = open};
        strlcpy(rows[at].ssid, ssid, sizeof(rows[at].ssid));
    } else {
        rows[at].security_differs |= rows[at].open != open;
        rows[at].open &= open;
        rows[at].rssi = record->rssi > rows[at].rssi ? record->rssi : rows[at].rssi;
    }
    for (; at > 0 && rows[at].rssi > rows[at - 1].rssi; at--) {
        panel_wifi_ap_t swap = rows[at];
        rows[at] = rows[at - 1];
        rows[at - 1] = swap;
    }
    return count;
}

static void scan_task(void *arg)
{
    (void) arg;
    wifi_scan_config_t config = {0};
    esp_err_t outcome = ESP_FAIL;
    for (int tries = 0; tries < 5; tries++) {  /* a join in progress holds the radio */
        outcome = esp_wifi_scan_start(&config, true);
        if (outcome != ESP_ERR_WIFI_STATE) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(600));
    }
    uint16_t heard = 0;
    panel_wifi_ap_t *rows = NULL;
    int found = 0;
    if (outcome == ESP_OK && esp_wifi_scan_get_ap_num(&heard) == ESP_OK && heard) {
        rows = malloc(heard * sizeof(*rows));
        wifi_ap_record_t record;
        for (int index = 0; rows && index < heard && esp_wifi_scan_get_ap_record(&record) == ESP_OK; index++) {
            found = row_add(rows, found, &record);
        }
    }
    esp_wifi_clear_ap_list();   /* the records not read stay in the driver's heap until this */
    if (!found) {
        free(rows);
        rows = NULL;
    }
    s_found_n = found;
    s_found = rows;
    ESP_LOGI(TAG, "scan: %u heard, %d names%s", heard, found, heard && !rows ? ", no memory" : "");
    __atomic_store_n(&s_scanning, false, __ATOMIC_RELEASE);
    vTaskDelete(NULL);
}

bool panel_wifi_scan_start(void)
{
    bool idle = false;
    if (!__atomic_compare_exchange_n(&s_scanning, &idle, true, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        return false;
    }
    free(__atomic_exchange_n(&s_found, NULL, __ATOMIC_ACQ_REL));   /* a result nobody took */
    s_found_n = 0;
    if (xTaskCreate(scan_task, "wifiscan", 4096, NULL, 4, NULL) != pdPASS) {
        __atomic_store_n(&s_scanning, false, __ATOMIC_RELEASE);
        return false;
    }
    return true;
}

bool panel_wifi_scan_busy(void) { return __atomic_load_n(&s_scanning, __ATOMIC_ACQUIRE); }

int panel_wifi_scan_take(panel_wifi_ap_t **rows)
{
    *rows = panel_wifi_scan_busy() ? NULL : __atomic_exchange_n(&s_found, NULL, __ATOMIC_ACQ_REL);
    return *rows ? s_found_n : 0;
}

/* The screen's half of what the portal's POST handler does, and deliberately
 * the same half: the credentials are written, and the board restarts into
 * them. Changing mode in place with an access point up and a keyboard on the
 * screen has more ways to go wrong than it is worth, and a reboot proves the
 * credentials were stored rather than only that they were accepted. */
esp_err_t panel_wifi_provision(const char *ssid, const char *pass)
{
    esp_err_t err = ssid && ssid[0] ? panel_wifi_store(ssid, pass ? pass : "") : ESP_ERR_INVALID_ARG;
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "the network was not saved (%s)", esp_err_to_name(err));
        return err;
    }
    ESP_LOGI(TAG, "credentials stored - restarting");
    vTaskDelay(pdMS_TO_TICKS(300));
    panel_restart_planned();
    return ESP_OK;
}

void panel_wifi_ssid(char *out, size_t n) { strlcpy(out, s_ssid, n); }

/* ----------------------------------------------------------- the one page */

static const char PAGE[] =
    "<!doctype html><meta charset=utf-8><meta name=viewport content='width=device-width'>"
    "<style>body{font:16px system-ui;margin:2rem;max-width:22rem}"
    "input{width:100%;padding:.6rem;margin:.3rem 0 1rem;font-size:1rem}"
    "button{padding:.7rem 1.2rem;font-size:1rem}</style>"
    "<h2>Panel setup</h2><form method=post action=/save onsubmit=\""   /* an install link becomes the server line here */
    "try{let t=JSON.parse(atob(server.value.split('#t=')[1].replace(/-/g,'+').replace(/_/g,'/'))),m=t.mqtt;"
    "server.value=m.uri.replace('://','://'+m.id+':'+encodeURIComponent(m.pass||prompt('Broker password')||'')+'@')+'#'+(t.claim||'')}catch(e){}\">"
    "<label>Network</label><input name=ssid autofocus>"
    "<label>Password</label><input name=pass type=password>"
    "<label>Server or install link (optional)</label><input name=server autocapitalize=off placeholder='Broker address, port 1883'>"
    "<button>Connect</button></form>";

static esp_err_t get_root(httpd_req_t *r)
{
    httpd_resp_set_type(r, "text/html");
    return httpd_resp_send(r, PAGE, HTTPD_RESP_USE_STRLEN);
}

/* @req PROV-1 @req SEC-2. The form's values, decoded in place; false when one cannot be stored as it was sent. */
static bool form_read(char *body, const char **ssid, const char **pass, char **server)
{
    char *name = NULL, *key = NULL, *field;
    *server = NULL;
    while ((field = strsep(&body, "&")) != NULL) {
        for (char *plus = field; (plus = strchr(plus, '+')) != NULL;) {
            *plus = ' ';   /* before the escapes: %2B stays a plus */
        }
        if (!strncmp(field, "ssid=", 5)) {
            name = field + 5;
        } else if (!strncmp(field, "pass=", 5)) {
            key = field + 5;
        } else if (!strncmp(field, "server=", 7)) {
            *server = field + 7;
        }
    }
    if (!name || !percent_decode(name) || !name[0] || strlen(name) > SSID_BYTES) {
        return false;
    }
    if (key && (!percent_decode(key) || strlen(key) > PASS_BYTES)) {
        return false;
    }
    *ssid = name;
    *pass = key ? key : "";
    return true;
}

static esp_err_t post_save(httpd_req_t *r)
{
    enum { BODY_BYTES = sizeof "ssid=&pass=&server=" + 3 * (SSID_BYTES + PASS_BYTES + SERVER_LINE_BYTES) };   /* every byte escaped */
    char *body = malloc(BODY_BYTES);   /* the httpd task's stack is 4 KB */
    size_t received = 0, expected = r->content_len < BODY_BYTES ? r->content_len : 0;
    while (body && received < expected) {
        int piece = httpd_req_recv(r, body + received, expected - received);
        if (piece <= 0) {
            break;
        }
        received += (size_t) piece;
    }
    if (!body || received < expected) {
        free(body);
        return httpd_resp_send_500(r);
    }
    body[received] = '\0';

    const char *ssid, *pass;
    char *server;
    httpd_resp_set_type(r, "text/html");
    if (!form_read(body, &ssid, &pass, &server)) {
        free(body);
        return httpd_resp_send(r, "<p>The panel needs a network name of up to 32 bytes and a password of up to 64. "
                                  "<a href=/>Back</a>", HTTPD_RESP_USE_STRLEN);
    }
    if (server && server[0] && (!percent_decode(server) || !cap_mqtt_server_line_keep || !cap_mqtt_server_line_keep(server))) {
        free(body);
        return httpd_resp_send(r, "<p>The server line needs the server's address, such as 192.168.1.20. If it asks for a login, leave the line empty and tap MQTT on the panel. "
                                  "<a href=/>Back</a>", HTTPD_RESP_USE_STRLEN);
    }
    esp_err_t err = panel_wifi_store(ssid, pass);
    free(body);
    if (err != ESP_OK) {
        return httpd_resp_send(r, "<p>The panel could not save the network. <a href=/>Back</a>", HTTPD_RESP_USE_STRLEN);
    }
    httpd_resp_send(r, "<p>Saved. The panel is restarting and will join that "
                       "network.", HTTPD_RESP_USE_STRLEN);
    /* Restarting is the honest way to change mode: tearing down an AP with a
     * live HTTP connection on it while switching to station has more failure
     * modes than it is worth. */
    vTaskDelay(pdMS_TO_TICKS(800));
    panel_restart_planned();
    return ESP_OK;
}

static void portal_start(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    if (httpd_start(&s_portal, &cfg) != ESP_OK) {
        return;
    }
    httpd_uri_t root = {.uri = "/", .method = HTTP_GET, .handler = get_root};
    httpd_uri_t save = {.uri = "/save", .method = HTTP_POST, .handler = post_save};
    httpd_register_uri_handler(s_portal, &root);
    httpd_register_uri_handler(s_portal, &save);
}

/* --------------------------------------------------------------- the modes */

/* Printable inside a JSON string as it is: no quote, backslash or control byte. */
static bool json_word(const char *s)
{
    for (; *s; s++) {
        if (*s == '"' || *s == '\\' || (unsigned char) *s < 0x20 || *s == 0x7f) {
            return false;
        }
    }
    return true;
}

/* Why a join failed, in the words the install page shows. @req WEB-16 */
static const char *join_why(uint8_t reason)
{
    switch (reason) {
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_MIC_FAILURE:
        return "wrong password";
    case WIFI_REASON_NO_AP_FOUND:
        return "network not found";
    case WIFI_REASON_BEACON_TIMEOUT:
        return "out of reach";
    case WIFI_REASON_ASSOC_FAIL:
    case WIFI_REASON_CONNECTION_FAIL:
        return "the network did not answer";
    default:
        return "disconnected";
    }
}
static const char *s_join_why;   /* said once per change, not once per retry */

/* @req HW-88. A radio that did not come up: the panel runs on without Wi-Fi, and its Wi-Fi screen says why. */
static bool s_radio_down;
static const char *s_radio_why;

/* The back-off runs on a timer, which hands the join to the event task: on the P4 a join is a call to another chip and
 * may wait. A join or a post that is refused is tried again. @req HW-88 */
ESP_EVENT_DEFINE_BASE(JOIN_EVENT);
static esp_timer_handle_t s_join_timer;

static void join_later(void)
{
    int seconds = s_retries < RETRY_MAX ? ++s_retries : 30;
    esp_timer_start_once(s_join_timer, seconds * 1000000ULL);
}

static void join_due(void *unused)
{
    (void) unused;
    if (esp_event_post(JOIN_EVENT, 0, NULL, 0, 0) != ESP_OK) {
        join_later();
    }
}

static void join(void)
{
    if (esp_wifi_connect() != ESP_OK) {
        join_later();
    }
}

/* The link dropped or a join failed: said once per reason, then retried with
 * a back-off. */
static void on_disconnected(const wifi_event_sta_disconnected_t *d)
{
    if (!s_have_creds) {
        return;                     /* nothing to reconnect to */
    }
    if (s_hinted) {                 /* @req PWR-2: the hint missed once; the retry below scans */
        wifi_config_t config;
        s_hinted = false;
        power_join_failed();
        if (esp_wifi_get_config(WIFI_IF_STA, &config) == ESP_OK) {
            config.sta.bssid_set = false;
            config.sta.channel = 0;
            esp_wifi_set_config(WIFI_IF_STA, &config);
        }
    }
    const char *why = join_why(d ? d->reason : 0);
    if (why != s_join_why) {
        s_join_why = why;
        printf("{\"t\":\"wifi\",\"joined\":false,\"ssid\":\"%s\",\"why\":\"%s\"}\n",
               json_word(s_ssid) ? s_ssid : "?", why);
        fflush(stdout);
    }
    s_connected = false;
    if (s_cb) {
        s_cb(false);
    }
    /* Backing off matters on a panel: a router rebooting should not be met
     * with a device reconnecting as fast as it can for ten minutes. */
    join_later();
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (s_radio_down) {
        return;   /* what the driver said before it was given up */
    }
    if (base == JOIN_EVENT || (base == WIFI_EVENT && id == WIFI_EVENT_STA_START)) {
        if (s_have_creds) {
            join();
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
        esp_timer_stop(s_join_timer);   /* the P4 may refuse a join that its other chip still makes */
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        on_disconnected(data);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = data;
        ESP_LOGI(TAG, "joined as <Redact>" IPSTR "</Redact>", IP2STR(&e->ip_info.ip));
        wifi_ap_record_t access_point;
        if (esp_wifi_sta_get_ap_info(&access_point) == ESP_OK) {
            power_joined(access_point.bssid, access_point.primary);   /* @req PWR-2 */
        }
        s_hinted = false;
        esp_timer_stop(s_join_timer);
        s_retries = 0;
        s_join_why = NULL;
        s_connected = true;
        if (s_cb) {
            s_cb(true);
        }
    }
}

/* The first step that fails ends the start. */
#define TRY(step) do { esp_err_t result = (step); if (result != ESP_OK) return result; } while (0)

static esp_err_t start_ap(void)
{
    uint8_t mac[6] = {0};
    if (esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP) != ESP_OK) {   /* the P4 has none: its radio is another chip */
        esp_read_mac(mac, ESP_MAC_EFUSE_FACTORY);
    }
    wifi_config_t cfg = {.ap = {.max_connection = 2,
                                .authmode = WIFI_AUTH_OPEN}};
    /* The SSID is the instruction. Somebody standing in front of a blank panel
     * with a phone should not need to be told anything else. */
    snprintf((char *) cfg.ap.ssid, sizeof(cfg.ap.ssid),
             "panel-setup-%02X%02X", mac[4], mac[5]);
    cfg.ap.ssid_len = strlen((char *) cfg.ap.ssid);

    /* Both interfaces, not just the access point. The station side is what
     * makes a scan possible, and a scan is what turns the on-screen setup
     * from a text field into a list of the networks that are actually here.
     * It never connects on its own - see s_have_creds. */
    esp_netif_create_default_wifi_ap();
    esp_netif_create_default_wifi_sta();
    TRY(esp_wifi_set_mode(WIFI_MODE_APSTA));
    TRY(esp_wifi_set_config(WIFI_IF_AP, &cfg));
    TRY(esp_wifi_start());
    portal_start();
    strlcpy(s_ssid, (char *) cfg.ap.ssid, sizeof(s_ssid));
    ESP_LOGI(TAG, "no credentials stored - join the panel-setup network and open http://192.168.4.1");
    return ESP_OK;
}

const char *panel_wifi_unavailable(void) { return s_radio_why; }

#if CONFIG_ESP_HOSTED_HOST
#include "esp_hosted.h"
#include "esp_hosted_transport_config.h"

static bool hosted_link(const int pins[7])
{
    struct esp_hosted_sdio_config link = esp_hosted_get_default_sdio_config();
    int *wired[7] = {&link.pin_clk.pin, &link.pin_cmd.pin, &link.pin_d0.pin, &link.pin_d1.pin,
                     &link.pin_d2.pin, &link.pin_d3.pin, &link.pin_reset.pin};
    for (int line = 0; line < 7; line++) {
        *wired[line] = pins[line];
    }
    esp_hosted_transport_err_t set = esp_hosted_sdio_set_config(&link);
    ESP_LOGI(TAG, "coprocessor on sdio clk %d cmd %d d0-d3 %d %d %d %d reset %d: %s", pins[0], pins[1],
             pins[2], pins[3], pins[4], pins[5], pins[6], esp_err_to_name((esp_err_t) set));
    int init = esp_hosted_init();
    int status = init == 0 ? esp_hosted_connect_to_slave() : init;
    if (status != 0) {
        ESP_LOGE(TAG, "the Wi-Fi chip did not answer (code %d) - no Wi-Fi this boot", status);
    }
    return status == 0;
}

/* @req HW-88. esp_hosted starts here rather than in its constructor (sdkconfig.defaults.esp32p4), only on the pins the
 * board's configuration names, after the display has powered the coprocessor through any expander. */
bool panel_wifi_coprocessor(const panel_config_t *config)
{
    s_radio_down = !panel_coprocessor_bring_up(config, hosted_link, &s_radio_why);
    return !s_radio_down;
}
#else
bool panel_wifi_coprocessor(const panel_config_t *config)
{
    (void) config;
    return true;
}
#endif

static esp_err_t radio_start(void)
{
    const esp_timer_create_args_t timer = {.callback = join_due, .name = "join"};
    if (!s_join_timer) {
        TRY(esp_timer_create(&timer, &s_join_timer));
    }
    TRY(esp_netif_init());
    /* Tolerated, not checked, and cap_tcp.c:115 makes the same allowance for
     * the same reason: the default event loop is process-wide and whoever
     * reaches it first creates it. plug_start_all() runs fifteen lines above
     * this call, so a set whose plugins bring the network up in init() has
     * already created the loop by the time the panel starts Wi-Fi.
     * ESP_ERROR_CHECK on the second call aborts, and the board reboot-loops
     * before it draws anything.
     *
     * Which plugins those are is deliberately not stated here: the core walks
     * a generated table and does not know what is in it. That it can happen
     * at all is a property of the ordering above, not of any one set.
     *
     * Invisible on the bench, which is why it survived: the whole of
     * panel_wifi_start() is inside #if !PANEL_SIM, so the emulator never runs
     * this line and the ordering never bites. Only a set composed for silicon
     * that carries a network plugin hits it, and it hits every time. */
    esp_err_t loop = esp_event_loop_create_default();
    if (loop != ESP_OK && loop != ESP_ERR_INVALID_STATE) {
        return loop;
    }
    wifi_init_config_t ic = WIFI_INIT_CONFIG_DEFAULT();
    TRY(esp_wifi_init(&ic));
    TRY(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL, NULL));
    TRY(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL, NULL));
    TRY(esp_event_handler_instance_register(JOIN_EVENT, ESP_EVENT_ANY_ID, on_event, NULL, NULL));

    char ssid[64] = "", pass[80] = "";
    if (!creds_load(ssid, sizeof(ssid), pass, sizeof(pass))) {
        s_have_creds = false;
        return start_ap();
    }
    s_have_creds = true;

    esp_netif_create_default_wifi_sta();
    wifi_config_t cfg = {0};
    /* No terminator at full length: a 32-byte name and a 64-digit key fill the driver's fields. */
    memcpy(cfg.sta.ssid, ssid, strnlen(ssid, sizeof(cfg.sta.ssid)));
    memcpy(cfg.sta.password, pass, strnlen(pass, sizeof(cfg.sta.password)));
    strlcpy(s_ssid, ssid, sizeof(s_ssid));
    uint8_t channel;
    s_hinted = power_join_hint(cfg.sta.bssid, &channel);   /* @req PWR-2: no scan on a wake that knows its access point */
    if (s_hinted) {
        cfg.sta.bssid_set = true;
        cfg.sta.channel = channel;
    }
    TRY(esp_wifi_set_mode(WIFI_MODE_STA));
    TRY(esp_wifi_set_config(WIFI_IF_STA, &cfg));
    TRY(esp_wifi_start());
    ESP_LOGI(TAG, "network join started");
    return ESP_OK;
}

esp_err_t panel_wifi_start(panel_wifi_cb_t on_change)
{
    if (s_radio_down) {
        return ESP_ERR_INVALID_STATE;
    }
    s_cb = on_change;
    esp_err_t err = radio_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Wi-Fi did not start (%s) - the panel runs on without it", esp_err_to_name(err));
        s_radio_down = true;
        s_radio_why = "Wi-Fi did not start. Restart the panel to try again.";
        esp_wifi_stop();
        esp_wifi_deinit();   /* what it took goes back to the rest of the panel */
        return err;
    }
    return s_have_creds ? ESP_OK : ESP_ERR_NOT_FOUND;
}
