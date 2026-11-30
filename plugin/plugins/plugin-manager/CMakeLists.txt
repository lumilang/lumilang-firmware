# Like launcher/, no EMBED_TXTFILES: what this draws is a catalogue fetched at
# runtime, so there is no document to write down. Unlike launcher/, it also
# needs a network and the store, and says so in plugin.json rather than here -
# the composer resolves capabilities from the manifest and refuses a set it
# cannot satisfy (PLG-4), which is a build failing instead of a panel failing.
idf_component_register(
    SRCS "plugin_manager.c"
    # json_stream reads apps.json as it arrives and device.json whole (json_pick.h, PLG-133).
    REQUIRES plug cap_https cap_store cap_plugins json_stream
)
