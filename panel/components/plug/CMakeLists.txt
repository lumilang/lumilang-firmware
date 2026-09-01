# The core plugin runtime. Plugins depend on this component and on the
# capability components they declare; they never depend on `main`, so a plugin
# cannot reach into the application it happens to be linked with.
idf_component_register(
    SRCS "plug.c"
    INCLUDE_DIRS "include"
)
