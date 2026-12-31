idf_component_register(
    SRCS "clock_faces.c"
    REQUIRES plug cap_keep cap_time
    EMBED_TXTFILES "time.lumi.json" "dial.lumi.json"
)
target_compile_definitions(${COMPONENT_LIB} PRIVATE CAP_KEEP_ID="clock-faces")
