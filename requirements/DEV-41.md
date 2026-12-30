# DEV-41 — A panel restarts itself when an agent that took control of it has not controlled it for five minutes

## need

An agent that drives a panel (taps, screens it opens, an image it holds) can leave it in a state a user cannot leave, or crash it and walk away. Nobody is there to recover it, so a panel an agent controlled returns itself to a clean state once the agent has been silent for five minutes.

A panel in plain operation has no such agent and is never restarted by this: it is not a check of the network or the broker, and the panel's own traffic (log lines, the minute-by-minute alive publish, update checks, retained messages) is not control.

## accepts

- Control starts with the first control verb, on the console or dn/ctrl: TAP, DOWN, MOVE, UP, SWIPE, NEXTAPP, TREE, SCROLL, SCROLLTO, PLUGSTART, PLUGSTOP and FOLLOW HOLD, and each message of a firmware push on dn/ota; queries (ALIVE, INFO, HEALTH, MEM, PLUGLIST, a bare FOLLOW, FOLLOW STABLE) neither start nor extend it (test_control_lapse.c)
- An image built without the tree dump refuses `TREE`, and that `TREE` neither starts nor extends the period (test_control_lapse.c, built with `LUMILANG_TREE_DUMP=0`)
- Every further control verb restarts the five-minute period; nothing else does, in particular none of the panel's own traffic
- A lumilang-remote document or state publish is not control: a server drives a panel that way in plain operation
- FOLLOW RELEASE ends control: no restart follows
- A control verb stamped on another task after the display task read its clock is not a lapse, across the 32-bit clock wrap too; the period runs from that verb (test_control_lapse.c, two threads racing; display-fleet#2618)
- A line of an AI agent a person let in on the panel (SEC-29) neither starts nor extends the period: that panel is in use and never restarts because the agent went quiet. The console and dn/ctrl keep the recovery in every image, test images included (provisional, 2026-12-27; test_mcp_app.py)
- Five minutes after the last control verb the panel restarts itself, and up/health says why (fault kind restart, cause agent control lapsed); it is a decided restart, not a crash (DEV-21)
- A panel no agent has controlled since boot is not restarted by this, whatever the network or the broker does (QEMU, six minutes of queries)
- Proved in QEMU as far as QEMU can: control, then silence, restarts at the period and records the cause; the panel's own alive publish does not extend it

## note

2026-10-20: the maintainer decided that the liveness reset belongs to agent control only. DEV-27 had made it fire on broker silence in every dev build and kept the task watchdog at 300 s (display-fleet#2618, display-fleet#2676). A restart rather than a return to the launcher is the clean state: it also covers a wedged panel. Decided the same day: a lumilang-remote publish never counts, since Home Assistant pushes documents and is not an agent.
