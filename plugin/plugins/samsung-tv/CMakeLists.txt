# The remote is data, not code: the same LumiLang document lumilang/lumilangcheck.py
# validates in CI, embedded rather than pasted into a C string.
#
# samsung_proto.c is the half with no socket in it - key names, the wire
# messages, the replies, the token lifecycle - and the half that
# plugin/test/test_samsung_proto.c compiles on a host with cc.
#
# nvs_flash and json are IDF components, not capabilities: the pairing of a
# TV to this panel (its address, MAC, name, token and pinned certificate)
# has to outlive a boot, and everything the TV says is JSON. Neither is a
# network or hardware surface, which is what the capability list is for.
idf_component_register(
    SRCS "samsung_tv.c" "samsung_proto.c"
    INCLUDE_DIRS "include"
    REQUIRES plug cap_ssdp cap_https cap_tcp cap_wol cap_ws nvs_flash json
    EMBED_TXTFILES "samsung_tv.lumi.json"
)
