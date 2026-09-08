# A test plugin, composed into an image only when a conformance run is wanted.
# It compiles the host harness's own runtime driver (host_plug.c) unchanged -
# that is the point, not a convenience - plus the calculator's test source
# once per calculator in the tree: the native plugin, the shim written for it,
# and the generic module host running the same module.
# plugc composes a set by symlinking each component into the set directory, so
# CMAKE_CURRENT_LIST_DIR is the link and a relative path out of it lands inside
# the set rather than in the repository. REALPATH follows the link back to the
# plugin's real home, which is the only place ../../host is a real directory.
get_filename_component(HERE "${CMAKE_CURRENT_LIST_DIR}" REALPATH)
set(HOSTCORE "${HERE}/../../host/core")

idf_component_register(
    SRCS "conformance.c" "conf_native.c" "conf_wasm.c" "conf_host.c"
         "conf_pushed.c" "host_clock.c"
         "host_tasks_device.c"
         "${HOSTCORE}/host_plug.c"
    INCLUDE_DIRS "." "${HOSTCORE}"
    REQUIRES plug esp_timer)
