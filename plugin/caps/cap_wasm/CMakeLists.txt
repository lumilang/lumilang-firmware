idf_component_register(
    SRCS "cap_wasm.c"
    INCLUDE_DIRS "include"
    REQUIRES espressif__wasm-micro-runtime pthread
)
