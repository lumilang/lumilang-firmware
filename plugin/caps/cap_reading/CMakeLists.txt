# cap_reading.c is the logic a host test runs unchanged; the readings are the panel's own list. @req PLG-184
idf_component_register(
    SRCS "cap_reading.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES reading
)

# Build-wide: mqtt-link reads it to send up/env on change.
idf_build_set_property(COMPILE_DEFINITIONS "-DPANEL_READINGS=1" APPEND)
