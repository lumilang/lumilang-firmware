# The remote is data, not code: the same LumiLang document lumilang/lumilangcheck.py
# validates in CI, embedded rather than pasted into a C string.
#
# nvs_flash and json are IDF components, not capabilities: the pairing of a
# TV to this panel (its address, MAC and name) has to outlive a boot, and the
# device info the TV returns is JSON. Neither is a network or hardware surface,
# which is what the capability list is for.
idf_component_register(
    SRCS "samsung_tv.c"
    REQUIRES plug cap_ssdp cap_https cap_tcp cap_wol nvs_flash json
    EMBED_TXTFILES "samsung_tv.lumi.json"
)
