# Real esp_partition_* backend for PluginFS's pluginfs_backend_t seam
# (panel/components/pluginfs/include/pluginfs.h). @req PLG-44 — see
# include/pluginfs_esp.h and ~/research/pluginfs-esp-partition-backend.md
# for what this checked against real hardware behavior and on which tier.
#
# Depends on `pluginfs` (REQUIRES: include/pluginfs_esp.h publicly includes
# pluginfs.h) for the pluginfs_backend_t type it implements, and on
# `esp_partition` (PRIV_REQUIRES: used only by pluginfs_esp.c, never in the
# public header) for the calls it implements it against. Neither this
# component nor `pluginfs` is REQUIREd by anything shipped yet (same as
# `pluginfs` itself, PLG-43) — panel/main/pluginfs_esp_selftest.c is a
# debug-only entry point, gated on PLUGINFS_ESP_SELFTEST, that references
# both so a real target build actually compiles and links this component
# rather than it sitting unreferenced.
idf_component_register(
    SRCS "pluginfs_esp.c"
    INCLUDE_DIRS "include"
    REQUIRES pluginfs
    PRIV_REQUIRES esp_partition
)
