/* @req OTA-11
 * @req HW-1
 *
 * One way onto the network: the station credentials the panel stored (NVS
 * `wifi`, keys `ssid`/`pass`, panel_wifi.c), or QEMU's OpenCores MAC.
 */
#include <string.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "nvs.h"
#ifdef LOADER_LINK_OPENETH
#include "esp_eth.h"
#include "esp_eth_mac_openeth.h"
#include "esp_system.h"
#else
#include "esp_wifi.h"
#endif

#include "loader.h"

static const char *TAG = "network";
static EventGroupHandle_t s_events;
#define GOT_IP BIT0

static void on_ip(void *argument, esp_event_base_t base, int32_t id, void *event_data)
{
    xEventGroupSetBits(s_events, GOT_IP);
}

#ifdef LOADER_LINK_OPENETH
/* QEMU does not reset open_eth on a software CPU reset: a running MAC DMAs packets into the next image's RAM. */
static esp_eth_mac_t *s_mac;

static void link_quiet(void)
{
    s_mac->stop(s_mac);
}

static esp_err_t interface_start(void)
{
    esp_netif_config_t interface_config = ESP_NETIF_DEFAULT_ETH();
    esp_netif_t *interface = esp_netif_new(&interface_config);
    eth_mac_config_t mac_config = ETH_MAC_DEFAULT_CONFIG();
    eth_phy_config_t physical_config = ETH_PHY_DEFAULT_CONFIG();
    physical_config.autonego_timeout_ms = 100;
    physical_config.reset_gpio_num = -1;
    esp_eth_mac_t *mac = s_mac = esp_eth_mac_new_openeth(&mac_config);
    esp_eth_phy_t *physical = esp_eth_phy_new_generic(&physical_config);
    esp_eth_handle_t driver = NULL;
    esp_eth_config_t driver_config = ETH_DEFAULT_CONFIG(mac, physical);
    esp_err_t result = esp_eth_driver_install(&driver_config, &driver);
    if (result != ESP_OK) {
        return result;
    }
    uint8_t address[6] = { 0x02, 0x00, 0x00, 0x12, 0x34, 0x58 };   /* openeth has no eFuse MAC */
    esp_eth_ioctl(driver, ETH_CMD_S_MAC_ADDR, address);
    esp_netif_attach(interface, esp_eth_new_netif_glue(driver));
    esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, on_ip, NULL);
    esp_register_shutdown_handler(link_quiet);
    return esp_eth_start(driver);
}
#else
static void on_wifi(void *argument, esp_event_base_t base, int32_t id, void *event_data)
{
    if (id == WIFI_EVENT_STA_START || id == WIFI_EVENT_STA_DISCONNECTED) {
        esp_wifi_connect();   /* forever: a loader with no network has nothing else to do */
    }
}

static esp_err_t interface_start(void)
{
    wifi_config_t wifi_config = {0};
    nvs_handle_t handle;
    size_t ssid_size = sizeof(wifi_config.sta.ssid), password_size = sizeof(wifi_config.sta.password);
    if (nvs_open("wifi", NVS_READONLY, &handle) != ESP_OK) {
        say("no Wi-Fi credentials in NVS: this board was never provisioned");
        return ESP_ERR_NOT_FOUND;
    }
    esp_err_t result = nvs_get_str(handle, "ssid", (char *) wifi_config.sta.ssid, &ssid_size);
    if (result == ESP_OK) {
        result = nvs_get_str(handle, "pass", (char *) wifi_config.sta.password, &password_size);
    }
    nvs_close(handle);
    if (result != ESP_OK || !wifi_config.sta.ssid[0]) {
        say("no Wi-Fi credentials in NVS: this board was never provisioned");
        return ESP_ERR_NOT_FOUND;
    }
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t init_config = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init_config));
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_ip, NULL);
    esp_wifi_set_mode(WIFI_MODE_STA);
    esp_wifi_set_config(WIFI_IF_STA, &wifi_config);
    ESP_LOGI(TAG, "joining %s", (const char *) wifi_config.sta.ssid);
    return esp_wifi_start();
}
#endif

bool network_up(int timeout_seconds)
{
    if (!s_events) {
        s_events = xEventGroupCreate();
        esp_netif_init();
        esp_event_loop_create_default();
        if (interface_start() != ESP_OK) {
            return false;
        }
    }
    return xEventGroupWaitBits(s_events, GOT_IP, pdFALSE, pdTRUE, pdMS_TO_TICKS(timeout_seconds * 1000)) & GOT_IP;
}
