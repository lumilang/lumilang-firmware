# cap_uart.c is the logic a host test runs unchanged; uart_backend_esp.c is UART_NUM_1 on the board's exposed pins.
# cap_uart_python.c is compiled by cap_python, which carries MicroPython's headers (capability.json `python_source`).
idf_component_register(
    SRCS "cap_uart.c" "uart_backend_esp.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES esp_driver_uart
)
