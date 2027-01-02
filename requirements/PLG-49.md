# PLG-49 — PLUGLIST also names what PluginFS holds beyond this image's own set

## need

PLUGLIST (PLG-37, extended by PLG-41) answers what this image's own composed set carries and what it is doing about each one. PLG-46's header names a case it cannot see: an id the linked set does not carry is still written to PluginFS for a future loader. A board can hold a plugin's bytes on persistent storage that PLUGLIST says nothing about, which is what a fleet tool asking "what is installed on this board" needs, and the gap behind the owner's ask that the plugin store list all installed plugins. PluginFS has no enumeration call beyond what `pluginfs_find()` exposes per id, and its manifest table is a public field nothing outside `panel_plug_mqtt.c` walks. Extending PLUGLIST, already composed everywhere, rather than adding a verb keeps "what plugins does this board have" one word on the channel every tier reaches (LAB-13).

## accepts

- PLUGLIST emits one additional line per PluginFS entry whose id is not already in this image's own composed set (plug_find() returns NULL for it), each carrying its id, version, stored length, and "state":"installed"/"origin":"pushed" rather than a runtime state that does not apply to bytes nothing has loaded
- an id present in both the composed set and PluginFS is reported once, by the existing per-set loop, not twice
- a board with no persistent plugin storage mounted contributes nothing extra - PLUGLIST's shape on such a board is unchanged
- `plug_open(<id>)` for an id PluginFS holds and this image's set does not carry opens it as an app: its bytes are mapped read-only off the storage partition (no copy in RAM), lent to the first running app whose `reload()` accepts them, and that app is put on screen
- the home screen shows a stored app's tile, or drops it, within two seconds of an install or a removal by any path (`plugin/plugins/launcher/test_launcher.c`)
- when it leaves the screen (`plug_home()`, back, another app) the loan ends and the host runs its own bytes again
- bytes no app accepts are refused by name - `@@OPEN {"id":...,"refused":...}` - and nothing on screen changes
- while a stored app is open its blocks are pinned: removing it (`dn/plug/remove` or the panel's own remove) or pushing over its id is refused by name, and a defrag leaves it where it is
- while a stored app is open, pushing over or removing the id of any app in the set that has `reload()` - the host running it - is refused by name too, and the stored app stays on screen; once it has closed the same push is accepted
- the pin is enforced inside PluginFS: `pluginfs_write_begin()`, `pluginfs_write_begin_set()`, `pluginfs_write_resume()` and `pluginfs_remove()` ask the same per-entry hook a defrag does and return `PLUGINFS_ERR_PINNED` for a refused id, so a second writer cannot bypass it
- a stored app is not opened while any push is in progress, so a push that began before the loan cannot finish into the host during it
- opening a stored app costs no more internal RAM than opening the same module from the image, apart from the flash mapping itself, and the figure is recorded with its tier

## note

A stored app's title is its id. The id is what PluginFS stores, at most
15 characters, and it is already what PLUGLIST and plugin-manager show.
The home screen reads it as a name: `sonos-app` stands there as Sonos.
A title carried inside the module (a custom section, say) would mean
parsing untrusted bytes and escaping the result for every tile on every
home-screen render. That was not worth building for a first stored app.
