# PLG-37 — A plugin in an image can be listed, stopped and started at runtime

## need

A panel's only answer to a misbehaving plugin is a whole-image OTA. The
operator needs three things that need no build: list what the image carries
and what the runtime does with each, stop calling one, and call it again. They
sit on LAB-13's control channel, so a broker, the console and the emulator
share one parser; they are core, as uncomposed images must answer too.

Boundaries: this is neither installation nor removal (PLG-1 links at build
time, a stopped plugin stays in flash, and PLG-12 is the architecture that
changes that). Nothing persists, so a reboot restores the composed set, no
remote sequence alters a panel, and nothing is spent against PLG-36's flash
budget. The app the set falls back to cannot be stopped, and that is not a
manifest field. A plugin is named by manifest id, not table position.

## accepts

- a running image can be asked what plugins it carries and answers one record per plugin - id, version, title, kind, state, where it came from, whether it is on screen and whether it may be stopped - plus a summary naming the set and how many of it is running
- a plugin can be taken out of the running set and put back, by id, over the same channel and with the same replies on a console, in the emulator and over a broker
- a stopped plugin is not opened, not ticked, not dispatched to, not chosen as the fallback app and not offered by a home screen; a stopped app that held the screen gives it up before it is torn down, and the back stack cannot navigate into it
- a plugin whose init() refused at boot is dropped from the running set rather than only announced as dropped
- when a plugin is stopped, or its init() refuses, the runtime closes every I2C and UART handle, BLE scan and BLE connection it still holds; stopping and starting a plugin that leaves its handles open, more times than a capability's handle table holds, never answers `full`, and another plugin's handles stay open
- the app the set falls back to cannot be stopped, and the refusal is derived from the composed set rather than declared by a plugin
- no path in this requirement writes to flash: a reboot restores the composed set exactly as the image defines it
- removing a plugin's code is answered as what it is, a different composed set over the update path, rather than implied by a verb that only stops it
- every verb is drivable in the emulator, and the state a listing reports is the state the runtime acts on

## note

Found on the way: a plugin whose init() failed was printed as dropped from the
running set, but nothing dropped it; the state added here makes that true.
Proven under QEMU and over a broker; nothing on glass. Two defects found only
over a broker: deferred verbs armed their flag before calling defer(), so a
preempted task lost the reply sink on about a third of stops (all now arm
last); and stopping the transport over itself panicked the board, because the
reply was published on a client stop() had torn down (the transport now clears
its client first). Residual: a set whose only way in is a transport plugin can
be told to stop it until the next boot. Stopping does not bound a running
plugin; under PLG-1 it is cooperative, and PLG-12 is the only enforced design.

