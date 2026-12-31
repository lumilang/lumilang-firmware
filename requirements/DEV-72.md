# DEV-72 — A screen the panel has no memory for says so

## need

A person who taps an app on a panel without PSRAM sees something happen. Today a build refused for memory leaves the
screen as it was, and tapping again does nothing.

## accepts

- an app opened whose view is refused for memory (`ESP_ERR_NO_MEM`) replaces the screen with "Not enough memory to show
  this" for 4 s, then home is drawn; a second refusal before any render succeeds says nothing more, so it cannot loop
- a document the app already on the glass could not take keeps that app's screen (DEV-9)
- a settings sheet refused for memory: the pill says it is opening, the app stays on the glass, and it is tried again for 10 s, longer than an update check holds its memory; a press or another document ends that; then the pill says there is not enough memory, and the app is still there
- while a board settings trial asks the glass (HW-73) there is no notice and no pill, and a wait for Settings ends
- while an update has the glass (OTA-14) the notice's end leaves it alone
- the screen an app leaves is freed before the next app's view is asked for, so the two never share the heap; a next view
  that is refused leaves "This screen could not be shown." on the glass, never a black one
  (`panel/test/test_screens_free_first.py`)
