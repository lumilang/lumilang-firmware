idf_component_register(
    SRCS "dlna_renderer.c"
    REQUIRES plug upnp_av
    EMBED_TXTFILES "dlna.lumi.json"
)
