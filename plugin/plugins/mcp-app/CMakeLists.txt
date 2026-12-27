idf_component_register(
    SRCS "mcp_app.c"
    REQUIRES plug cap_control cap_time mcp_link esp_timer
    EMBED_TXTFILES "mcp_app.lumi.json"
)
