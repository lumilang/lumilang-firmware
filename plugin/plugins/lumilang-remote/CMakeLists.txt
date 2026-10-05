# The placeholder is a LumiLang document lumilangcheck validates, embedded.
idf_component_register(
    SRCS "lumilang_remote.c"
    REQUIRES plug cap_control cap_https cap_time mqtt_link esp_timer
    EMBED_TXTFILES "wait.lumi.json"
)
