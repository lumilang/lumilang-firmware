# A test plugin, composed into an image only when the module numbers are
# wanted. It does not carry a module of its own: it opens the ones wasm-add
# and calculator-wasm embed, through the same symbols they use, which is why
# the set has to contain both and why plugc will refuse one that does not.
idf_component_register(
    SRCS "wasm_bench.c"
    REQUIRES plug cap_wasm esp_timer esp_system wasm_add calculator_wasm)
