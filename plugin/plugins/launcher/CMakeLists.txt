# No EMBED_TXTFILES. Every other plugin ships its view as a constant, because a
# view that cannot change is free at runtime; this one cannot, because what it
# has to draw is the contents of the set it was composed into and that is not
# known until the composer has run. It builds the document instead - see the
# note in launcher.c about why that is not a licence for every plugin to.
idf_component_register(
    SRCS "launcher.c"
    REQUIRES plug
)
