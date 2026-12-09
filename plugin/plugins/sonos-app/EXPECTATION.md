# sonos-app: what a person sees

The Sleeve screen on 1280x720 (Tab5), 480x480 (86 box) and 320x240, any colour theme, German words.

## Starting

- At the first open the panel asks "Allow network access?" and says what the app could then reach (PLG-150).
  "Deny" shows the panel's note "This app has no network access" in place of the player, and the next open asks
  again. After "Allow" it does not ask again.
- For about three seconds: "Suche Lautsprecher", the word "Suche …", no room pill name, the sleeve pulsing.
- Then the player for the first room by name: its title, artist and, on 1280x720, album and times; the volume
  in the fader; play shows pause bars while it plays.
- No speaker answers: dot red and breathing, "Offline", "Keine Lautsprecher gefunden"; it searches again every
  ten seconds and shows the player as soon as one answers.

## What plays

- Title, artist and album as the speaker names them: an apostrophe, an ampersand or an umlaut reads as written, a radio
  shows the song and its station, a grouped room shows what its group plays, a track with no title says "Ohne Titel".
- On a phone held upright the sleeve is over the titles, the title one line across the phone, cut with an ellipsis; the
  Android app shows the track's cover in the sleeve (JPEG or PNG) and the drawn sleeve while there is none. A board shows
  the drawn sleeve only.

## Taps

- **Play/pause**: the glyph flips in the frame of the tap; within a second the speaker's state confirms it.
- **Previous / next**: the title changes within a second.
- **Room pill**, then a tile: the pill names the new room at once, "Wechsle …" and the titles fade until that room's
  title arrives.
- **Room list pulled down** past about 2 cm of finger and let go: a spinner turns beside "Welcher Raum?" for about three
  seconds, then the list names every room that answered, the room shown still marked "Hier aktiv". A shorter pull, or
  another pull while the spinner turns, does nothing.
- **Volume fader**: the knob follows the finger; lifting it sets the speaker's volume once, and the next refresh
  shows the speaker's value.
- **The speaker stops answering**: "Offline", "<room> antwortet nicht", keys and fader faded and dead; it comes back
  by itself within a second of the speaker answering.

## A wrong build

"{track}" or any brace on the glass; the old room in the pill after a tile tap; the volume jumping back while the
finger is on the fader; a frozen screen while a speaker is slow (the calls run off the UI task).
