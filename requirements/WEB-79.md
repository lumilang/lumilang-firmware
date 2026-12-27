# WEB-79 — The install page warns that it erases what a board runs now, and offers a copy of the flash first

## need

A board bought with its own firmware loses it at the first install. The person must be told when that happens, and may keep a copy of the whole flash first, with the time it takes said up front.

## accepts

- a full install onto a board whose partition table is not the build's, or cannot be read, always shows the question, never the named-board shortcut, with a warning that what it runs now is erased and cannot be brought back from the page (`tools/test_page_gate.js`)
- that question offers `Save a copy of the flash first` when the flash size is measured, with the size and an upper bound of minutes from the baud (`backupMinutes`); an update over the same layout offers neither
- the copy is read in 1 MiB calls, only read from the board (`writes` stay empty), shown as progress and offered as a file download; a failed read says why and leaves install and stop available
- a gate test fails when the shortcut skips the warning for a foreign board; the minutes are inferred from the baud, not measured on a board
