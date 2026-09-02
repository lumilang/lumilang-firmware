# No REQUIRES: this component depends on nothing and is depended upon.
#
# The application registers its clock with cap_time_provide() at boot and this
# forwards to what it was given. The other direction - a component reaching
# into `main` - does not link: IDF places main first, so its symbols are not
# reachable from a component, and naming main in REQUIRES is a cycle because
# main already depends on everything. Both fail silently at link time. Same
# shape as cap_store, and for the same reason.
idf_component_register(
    SRCS "cap_time.c"
    INCLUDE_DIRS "include"
)
