# No REQUIRES, for the reason cap_store/CMakeLists.txt states in full: the
# application registers with cap_plugins_provide() at boot and this forwards to
# what it was given; a component reaching back into `main` does not link.
idf_component_register(
    SRCS "cap_plugins.c"
    INCLUDE_DIRS "include"
)
