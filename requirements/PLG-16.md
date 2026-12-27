# PLG-16 — A plugin has no unhandled failure path

## need

On PLG-1's path a set is linked into one image, so a plugin's fault is a fault
in the core's address space and graceful cannot mean contained. Every call
that can fail needs a stated behaviour, allocation failure included (PLG-15).

The behaviour is decided elsewhere: DEV-9 says the panel is never blank and
PLG-9 that one app owns the screen, so a failed plugin must neither vanish nor
present a stale screen. Degrade, say so, and say how old what is shown is. The
failure is also reported to an agent operator as a structured
statement of what failed and what would have to change, as HW-7 imposes on the
probe.

PLG-12, the main line: a module's trap can be caught, the module unloaded
and memory returned. Nothing has shown that yet, and its host capabilities can still fail, so the behaviours must exist host-side.

## accepts

- every fallible call in a plugin has a stated behaviour, and a plugin that discards a failure return fails the boundary test
- allocation failure is one of those paths, and a test exercises it
- a plugin that cannot reach what it needs shows the last value it had and how old it is, and never presents a stale value as live
- a failing plugin neither blanks the panel nor holds a screen it has stopped updating
- a failure emits a structured report naming what failed and what would have to change, readable with nobody at the panel
