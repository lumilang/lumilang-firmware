# PLG-9 — Which app owns the screen

## need

Apps are opened and closed rather than all resident, so exactly one owns
the screen. Today the one shown at boot is whichever sorts first in the
generated table, which is alphabetical and therefore an accident — the
emulator test was written expecting the plugin named first on the command
line and caught it. A panel needs a defined home, and a defined place to
return to when an app closes.

Related and undecided: whether a clock is a full-screen app or a widget
on a home screen. A widget means several modules drawing into one screen,
which is a compositing problem this design does not currently have.

## accepts

- the app shown at boot is chosen, not sorted
- closing an app returns to a defined screen
- the home screen offers every app the board can open, not only the set it was composed with: one tile per app in the set, plus one per plugin on the board's storage that the set does not carry (PLG-49), titled by its id and listed through the `plugins` capability
- tapping one opens it the same way as a composed app
- a stored plugin that has been removed (PLG-48) has no tile the next time the home screen is shown
- the home screen's title names the running image: the commit of its version string and the date of that commit, as `e7faa9d 24 Nov`, and it changes with every published image; a stamped image (PLUG_BUILD set) carries that commit's date and time in its esp_app_desc_t, not the compile time of an object a build cache reused (host: `plugin/plugins/launcher/test_launcher.c`, `tools/test_store.py`)

## note

A descriptor's date and time can be the compile time of a cached object, not the commit's.
