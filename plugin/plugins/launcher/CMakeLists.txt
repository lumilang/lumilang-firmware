# No EMBED_TXTFILES: the view is built from the composed set (launcher.c).
# esp_app_format carries esp_app_desc.h; the host shims it, so only a target build misses it.
idf_component_register(
    SRCS "launcher.c"
    REQUIRES plug cap_plugins
    PRIV_REQUIRES esp_app_format
)
