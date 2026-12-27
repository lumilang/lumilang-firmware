# PLG-48 — A plugin pushed over MQTT is deletable from persistent storage

## need

PLG-46's receiver writes a plugin's bytes into PluginFS and has no counterpart that takes them back off: `pluginfs_remove()` (PLG-43) has existed since the allocator core landed, used only by its own tests. The original ask for persistent plugin install (display-fleet#325) named it: "Plugins must be deletable." A board that only grows PluginFS's manifest has eight slots (`PLUGINFS_MAX_ENTRIES`) and no way back to seven once one is wrong, stale or unwanted short of a full reflash, which PLG-46 exists to avoid.

The verb lives on the `disp/<id>/dn/plug/` subtree begin/data/end already use, not on the control channel (`dn/ctrl`), which display-fleet#437 found reaches every composed image through whichever transport plugin feeds it: `dn/ctrl` can be fed from a task other than the one owning PluginFS's `pluginfs_t`, which has no lock, while every `dn/plug/` verb runs serialized inside the one MQTT client callback. Putting remove there needed no new synchronization; `dn/ctrl` would have.

## accepts

- publishing `{"id":"..."}` to disp/<id>/dn/plug/remove drops that id from PluginFS - `pluginfs_find()` afterward returns NULL - and says so on up/plug
- refused, by name, exactly like a begin - no storage partition mounted, this board not approved as a deployment target, a push already in flight, or no such id installed
- an id that is also a plugin in this image's linked set with a live runtime override (PLG-50) is handed back to its own linked-in bytes before its storage is dropped, best-effort - a refusal there does not block the remove
