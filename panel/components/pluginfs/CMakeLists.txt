# PluginFS - a contiguous-block allocator for persistent plugin storage.
# See include/pluginfs.h for what this is and why it exists. Pure C with no
# ESP-IDF dependency of its own: the block-device and digest seams are what a
# real caller wires esp_partition_*/mbedtls into, not something this
# component reaches for itself.
#
# Not yet required by anything - no lab/board wiring lands in this change
# (see the file header's "What is out of scope here"). This CMakeLists.txt
# exists so the component is ready to be REQUIREd once that wiring does.
idf_component_register(
    SRCS "pluginfs.c"
    INCLUDE_DIRS "include"
)
