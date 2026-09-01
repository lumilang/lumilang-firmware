# No REQUIRES: this component depends on nothing and is depended upon.
#
# The application registers its store with cap_store_provide() at boot and this
# forwards to what it was given. The other direction - a component reaching
# into `main` - does not link: IDF places main first, so its symbols are not
# reachable from a component, and naming main in REQUIRES is a cycle because
# main already depends on everything. Both fail silently at link time.
idf_component_register(
    SRCS "cap_store.c"
    INCLUDE_DIRS "include"
)
