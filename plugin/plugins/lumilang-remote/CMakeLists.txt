# The placeholder and the demo are LumiLang documents lumilangcheck validates, embedded.
idf_component_register(
    SRCS "lumilang_remote.c"
    REQUIRES plug cap_control cap_https cap_tcp cap_time mqtt_link esp_timer json_stream image_decode
    EMBED_TXTFILES "wait.lumi.json" "demo.lumi.json" "demo.state.json"
)
