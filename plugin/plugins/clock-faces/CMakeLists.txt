# classical.lumi.json is in no image: benchmarks/ceiling-set.json measures it, and that set is frozen by its bytes.
idf_component_register(
    SRCS "clock_faces.c"
    REQUIRES plug cap_keep cap_time
    EMBED_TXTFILES "time.lumi.json" "dial.lumi.json"
)
target_compile_definitions(${COMPONENT_LIB} PRIVATE CAP_KEEP_ID="clock-faces")
