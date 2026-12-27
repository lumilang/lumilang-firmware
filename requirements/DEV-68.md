# DEV-68 — A panel with a motion sensor reports to the server how it is held and whether it is being moved

## need

A user who takes a panel off the wall, carries a handheld one or turns a picture frame wants the server to know: to send a
picture that fits the way the frame stands, or to run an automation when the panel is picked up. The motion sensor a board
carries already wakes the screen, and nothing else hears it.

## accepts

- the reading table (DEV-67) carries `orientation` (portrait, landscape, portrait_flipped, landscape_flipped, face_up or face_down) once a way up held one second, and `moved` (true from a motion past DEV-44's threshold until five seconds without one), so `up/env` sends them; a panel without a motion sensor sends neither (host test)
- either change reaches the broker at once, not at the next health interval, and a still panel sends nothing new (host test of the logic; the transport's at-once path is DEV-18's)
- the names follow the screen as wired: a quarter turn clockwise from upright is landscape on a screen wired taller than wide and portrait on one wired wider; tilted between two ways up, or shaken, keeps the last (host test)
- the readings come from one sample in thousandths of gravity per chip axis, so every motion chip row gets them by giving that sample (host test feeds one with no chip)
- the sensor is read while the screen is lit too; motion then is a reading and never a touch, and DEV-44's wake on a resting screen is unchanged (host test)
- hypothesis: on each board the names match how a person holds it (glass)

## note

The sensor stays in its low-power mode (25 Hz, four samples averaged) while the screen is lit; the screen's own draw is far
larger. Axes follow the sensor as mounted: where a board's sensor is turned against its screen, its board data has to say
so before its names can be right. The reading names are those the server-side integration turns into entities.
