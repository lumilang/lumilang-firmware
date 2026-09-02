# The core plugin runtime. Plugins depend on this component and on the
# capability components they declare; they never depend on `main`, so a plugin
# cannot reach into the application it happens to be linked with.
set(PLUG_SRCS "plug.c")

# The table the runtime walks belongs to the composer: plugin/plugc.py writes a
# `plugin_set` component into the set it is building. An image built without
# the composer has no such component, and rather than failing to link on four
# generated symbols it carries the empty set — see plug_empty.c, which also
# explains why this is decided here instead of with a weak definition.
idf_build_get_property(plug_build_components BUILD_COMPONENTS)
if(NOT "plugin_set" IN_LIST plug_build_components)
    list(APPEND PLUG_SRCS "plug_empty.c")
    message(STATUS "plug: no composed set in this build — the image carries no plugins")
endif()

# esp_timer, because the runtime owns the wakeups now (PLG-31) and a wakeup
# needs a monotonic clock. It is the only thing this component asks for beyond
# the common requirements; FreeRTOS is one of those already.
idf_component_register(
    SRCS ${PLUG_SRCS}
    INCLUDE_DIRS "include"
    REQUIRES esp_timer
)
