# CI-5 — The end-to-end run is a CI check, and its screens are artefacts

## need

A scenario that runs when somebody remembers is documentation of an intention
(CI-3's argument applied to the last suite that had not caught up). The
end-to-end run boots the OS, opens the store, follows a set, takes the update,
restarts into it, uses an app and comes back; until it ran on every push, the
most valuable test here was the one nobody was made to run. Its eleven
screenshots and tree dumps come out of a green run as artefacts named for
their step, so reviewing a screen change means looking at it.

It must stay cheap to survive: gcc, python3, jsonschema, LVGL's source,
wasi-sdk and a host WAMR, all cacheable on a runner, with no ESP-IDF, QEMU or
display. And it compiles the one configuration nothing else does (`PANEL_SIM`,
the emulator's board backend), catching a missing declaration or a file added
to one branch of the `if` only.

## accepts

- the end-to-end scenario runs on every push, with no ESP-IDF container and no emulator, and a change that breaks the launcher, the plugin manager's install path, the calculator or the Samsung remote's first screen fails it
- the host suite - tier 1, the capability contract, the module conformance run and the plugin boundary - runs on every push
- every step's screenshot and tree dump is downloadable from a green run on main, and from a failing pull request run (CI-9), under a name that says which step it is
- the panel is compiled in both board configurations, and a failure names which one
- the mandatory suite stays inside a couple of minutes, and what it cannot reach is written down rather than inferred from a green run

## note

Knowingly unmet: this job runs the tinylab's contents on a runner, not the
tinylab image, so the lab-based CI rule stays `next`. The Samsung remote is not shown because
there is no television on the bench, so it correctly draws its `offline`
document; an `ssdp:` block in the runner would close that. It was once refused
at every geometry; re-measured 2026-09-06 on `main`, it opens at a pool
high-water of 35,448 B of about 91,200 usable (39%), 58 widgets, with a 96 KB
pool (display-fleet#77, CAP-1) and a per-kind charge. The calculator readout
once failed to change because a redraw held two screens; display-fleet#144
deletes the screen first, and the `sum` step asserts `calc_readout: "15"`. The
evidence is now a ratchet: `panel/test/lvglcmp` carries `shipped-remote`, its
redraw and multiclass cases, and `shipped-keypad` with its redraw (added
2026-09-06: redraw `pool_max` 26,496 B, equal to the build's), so the
two-screen peak returning fails.

