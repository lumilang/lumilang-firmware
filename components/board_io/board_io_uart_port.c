/* @req HW-215 @req HW-273. See board_io_uart_port.h. */
#include "board_io_uart_port.h"

#include "driver/uart.h"
#include "soc/soc_caps.h"
#include "esp_log.h"
#include "sdkconfig.h"

bool board_io_uart_port_open(const char *tag, const board_io_uart_wiring_t *wiring, size_t receive_bytes)
{
    int port = wiring->port;
#if CONFIG_ESP_CONSOLE_UART
    if (port == CONFIG_ESP_CONSOLE_UART_NUM) {
        ESP_LOGE(tag, "UART%d is the console", port);
        return false;
    }
#endif
    if (port < 0 || port >= SOC_UART_HP_NUM) {
        ESP_LOGE(tag, "UART%d is not a port this chip has", port);
        return false;
    }
    if (uart_is_driver_installed(port)) {
        ESP_LOGE(tag, "UART%d is already in use", port);
        return false;
    }
    const uart_config_t config = {
        .baud_rate = wiring->baud, .data_bits = UART_DATA_8_BITS, .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1, .flow_ctrl = UART_HW_FLOWCTRL_DISABLE, .source_clk = UART_SCLK_DEFAULT,
    };
    esp_err_t result = uart_driver_install(port, (int)receive_bytes, 0, 0, NULL, 0);
    if (result == ESP_OK && (result = uart_param_config(port, &config)) == ESP_OK) {
        result = uart_set_pin(port, wiring->tx, wiring->rx, wiring->rts, wiring->cts);
    }
    if (result != ESP_OK) {
        ESP_LOGE(tag, "UART%d tx %d rx %d rts %d cts %d at %d baud did not open: %s", port, wiring->tx, wiring->rx, wiring->rts,
                 wiring->cts, wiring->baud, esp_err_to_name(result));
        if (uart_is_driver_installed(port)) {
            uart_driver_delete(port);
        }
    }
    return result == ESP_OK;
}
