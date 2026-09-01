# The view is data, not code: it is the same LumiLang document lumilang/lumilangcheck.py
# validates in CI, embedded rather than pasted into a C string where nothing
# would ever check it.
#
# cap_https is here as well as upnp_av: album art is a plain GET, not a UPnP
# action, and routing it through the library would make the library know
# about pictures.
idf_component_register(
    SRCS "sonos_remote.c" "sonos_parse.c"
    REQUIRES plug upnp_av cap_https
    EMBED_TXTFILES "sonos.lumi.json"
)
