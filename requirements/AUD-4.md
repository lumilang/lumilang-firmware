# AUD-4 — While the speaker plays, the wake word still works and the device's own voice does not trigger it

## need

A device that answers aloud hears itself. With the speaker on, the word spoken from across a room has to be heard at nearly the quiet rate, and the speaker's own speech or chime has to count as nothing. How well that works depends on the cabinet and the room, so the figures come from the board.

## accepts

- with speech playing at the owner's volume, the word from 1 m is detected within 10 points of the quiet rate, and the playback alone never triggers it in an hour (tester test; figures set by it)
- the chime is played with the engine reset, or cancelled from the loopback channel, and a detection inside the chime's own time is dropped (the first half: the listener resets the detector after every detection, a host test in AUD-2)
