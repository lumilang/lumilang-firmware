# cap_i2c.c is the logic a host test runs unchanged; i2c_backend_esp.c is the panel's bus. cap_i2c_python.c is
# compiled by cap_python, which carries MicroPython's headers (capability.json `python_source`).
idf_component_register(
    SRCS "cap_i2c.c" "i2c_backend_esp.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES esp_driver_i2c
)
