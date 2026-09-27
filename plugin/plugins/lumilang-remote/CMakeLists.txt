# The placeholder is a LumiLang document lumilangcheck validates, embedded.
idf_component_register(
    SRCS "lumilang_remote.c"
    REQUIRES plug cap_control mqtt_link
    EMBED_TXTFILES "wait.lumi.json"
)
