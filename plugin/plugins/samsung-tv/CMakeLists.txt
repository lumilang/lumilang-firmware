# The remote is data, not code: the same LumiLang documents lumilang/lumilangcheck.py
# validates in CI, embedded rather than pasted into a C string.
#
# Three of them, one per state, because view() picks one on every render
# instead of handing the renderer all five pages and asking it to hide four
# (#46). gen_lumilang.py writes them; the file names here are also the asm symbols
# samsung_tv.c reaches for, because both IDF's EMBED_TXTFILES and the host
# harness's .incbin stub derive `_binary_<name>_start` from the file name.
#
# samsung_proto.c is not here any more. The half with no socket in it is the
# samsung-proto library plugin, because samsung-tv-wasm needs it too and a
# plugin may not include another plugin's header - `requires` is where a
# shared half goes, so the resolver can refuse a set that is missing it.
#
# What is NOT here any more is nvs_flash. The pairing has to outlive a boot,
# and it now does that through cap_keep, which gives this plugin a namespace
# out of the id below instead of letting it name one - including the panel's.
idf_component_register(
    SRCS "samsung_tv.c"
    REQUIRES plug cap_ssdp cap_https cap_tcp cap_wol cap_ws cap_keep cap_control https_json samsung_proto
    EMBED_TXTFILES "samsung_tv_keys.lumi.json"
                   "samsung_tv_pairing.lumi.json"
                   "samsung_tv_offline.lumi.json"
)

# The namespace cap_keep will file this plugin's keys under. It is here, in
# the build, rather than in the C, so the plugin does not carry a string it
# could change; test_boundaries.py checks it against the `id` in plugin.json.
target_compile_definitions(${COMPONENT_LIB} PRIVATE CAP_KEEP_ID="samsung-tv")
