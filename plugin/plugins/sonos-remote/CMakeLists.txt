# The view is data, not code: it is the same LumiLang document lumilang/lumilangcheck.py
# validates in CI, embedded rather than pasted into a C string where nothing
# would ever check it.
idf_component_register(
    SRCS "sonos_remote.c"
    REQUIRES plug upnp_av
    EMBED_TXTFILES "sonos.lumi.json"
)
