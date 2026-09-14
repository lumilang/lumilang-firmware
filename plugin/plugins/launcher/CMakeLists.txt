# No EMBED_TXTFILES. Every other plugin ships its view as a constant, because a
# view that cannot change is free at runtime; this one cannot, because what it
# has to draw is the contents of the set it was composed into and that is not
# known until the composer has run. It builds the document instead - see the
# note in launcher.c about why that is not a licence for every plugin to.
# esp_app_format is what carries esp_app_desc.h, and the launcher needs it
# because the home screen's title is the build's own date and time read out of
# esp_app_desc_t rather than a set id nobody can read. The manifest declares
# the header in `uses`; this is the other half, and without it the host builds
# fine - the harness shims that header - and the target does not, which is how
# it reached CI.
idf_component_register(
    SRCS "launcher.c"
    REQUIRES plug cap_plugins
    PRIV_REQUIRES esp_app_format
)
