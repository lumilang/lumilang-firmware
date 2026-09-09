# Real esp_partition_* backend for PluginFS's pluginfs_backend_t seam
# (panel/components/pluginfs/include/pluginfs.h). @req PLG-44 — see
# include/pluginfs_esp.h and ~/research/pluginfs-esp-partition-backend.md
# for what this checked against real hardware behavior and on which tier.
#
# Depends on `pluginfs` (REQUIRES: include/pluginfs_esp.h and
# include/pluginfs_esp_digest.h publicly include pluginfs.h) for the types
# they implement, `esp_partition` (PRIV_REQUIRES: used only by
# pluginfs_esp.c, never in a public header) for the calls
# pluginfs_esp_backend() makes, and `mbedtls` (PRIV_REQUIRES, same reason
# panel/main/CMakeLists.txt names it: psa/crypto.h) for
# pluginfs_esp_digest.c's SHA-256, used only there.
#
# pluginfs_esp_digest.c exists so a PSA-backed pluginfs_digest_ops_t (@req
# PLG-44) is written once rather than in every real caller:
# panel/main/pluginfs_esp_selftest.c and panel/main/panel_plug_mqtt.c (@req
# PLG-46) both mount PluginFS against real flash and both need one.
# panel/main/pluginfs_esp_selftest.c is still the debug-only entry point
# that makes a real target build actually link this whole component when
# nothing shipped references it otherwise (same note as before, PLG-43).
idf_component_register(
    SRCS "pluginfs_esp.c" "pluginfs_esp_digest.c"
    INCLUDE_DIRS "include"
    REQUIRES pluginfs
    PRIV_REQUIRES esp_partition mbedtls
)
