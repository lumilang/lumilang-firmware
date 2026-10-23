# cap_network_python.c is compiled by cap_python, which carries MicroPython's headers (capability.json `python_source`).
idf_component_register(
    SRCS "cap_network.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES esp_netif
)
