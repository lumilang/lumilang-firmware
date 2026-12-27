# PLG-31 — A plugin never blocks the UI thread, and never creates a task

## need

A plugin must not block the UI thread: the panel keeps drawing while an HTTPS
round trip takes a second and a half. What was assumed without following is
that each plugin should therefore own a scheduler-shaped piece of the OS. Five
do, each hand-rolling a worker, a way to be woken early, a lock around a
snapshot and a dirty flag `tick()` reads, and `panel/main` three more times.
The runtime already owns the screen and lifecycle; concurrency belongs there.

It is structural: samsung-tv runs on a host and sonos-remote could not,
because one author chose a mutex and the other a semaphore. So the runtime
offers work that may block (refused while one is in flight, result dropped if
the app has left the screen), wakeups delivered as `tick()` on the UI thread,
and a published snapshot whose handoff it owns. Blocking code stays
straight-line inside a submitted job.

## accepts

- a plugin declaring a freertos header in its manifest fails a test
- a blocking capability entry point refuses to run on the UI task, on the device and on the host alike
- a view(), event() or tick() over its budget in virtual time fails the host suite
- a job whose plugin has been stopped never delivers its result
- what a composed set spends on task stacks is measured before and after the change, not asserted

## note

The last accepts line is there because the arithmetic is tempting and not
evidence: five declared stacks come to 27,648 bytes against a shared 8 KB
pool, but a set pays by which plugins it carries (PLG-15 is the budget).
Landed in parts: the mechanism (`plug_submit`/`plug_working`,
`plug_every`/`plug_after`, `plug_publish`/`plug_take`) with sonos-remote
migrated (host render unchanged pixel for pixel at four geometries), then the
other four plugins and the boundary check refusing `freertos/*` in a manifest
(`test_boundaries.py`). Three of five accepts are met, including the
measurement: a composed set of four apps went from three tasks and 19,456 B of
stack to one task and 8,192, measured before and after on one driver, for
1,920 B of flash. What keeps this `next`: the UI-task assertion in the
blocking capability entry points, and the harness's virtual-time budget on
`view()`, `event()` and `tick()`. `panel/main`'s own three are a later pass.
