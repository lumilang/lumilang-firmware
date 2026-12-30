# DEV-72 — A screen the panel has no memory for says so

## need

A person who taps an app on a panel without PSRAM sees something happen. Today a build refused for memory leaves the
screen as it was, and tapping again does nothing.

## accepts

- an app opened whose view is refused for memory (`ESP_ERR_NO_MEM`) replaces the screen with "Not enough memory to show
  this" for 4 s, then home is drawn; a second refusal before any render succeeds says nothing more, so it cannot loop
- a document the app already on the glass could not take keeps that app's screen (DEV-9)
- a settings sheet refused for memory says the same
- the settings sheet drawn again while it is up (a turn, a theme) is retried once with the old sheet closed
- while an update has the glass (OTA-14) the notice's end leaves it alone
