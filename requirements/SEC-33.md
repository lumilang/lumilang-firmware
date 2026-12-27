# SEC-33 — The flashing and install pages write a board one line at a time, and refuse an outside setup line that holds a network

## need

A board runs every line it is sent as a command. A line break inside a value of the board service, or a setup line that
names a Wi-Fi network, would make the page configure somebody's panel for whoever answered.

## accepts

- a line holding a control character is not written to the port, and the page's log says so (`tools/test_page_line.js`)
- a setup line of the board service that holds `mac`, `ssid`, `pass`, `share`, `fp`, `devpy` or a word named like a secret, is longer than a setup line or holds anything but printable ASCII is refused before anything is written, on the pick (`tools/test_page_line.js`)
- a setup line of the board service that is not the panel's grammar whole (a key outside the setup table, a value the key does not take, no `id`, a repeated key) is refused the same way (`tools/test_page_line.js`)
- a detection answer whose candidate or step carries such a line is a failed answer of the service, offered again, and neither is offered nor sent (`tools/test_page_line.js`)
- an imported board record carrying such a line is not taken (`tools/test_page_line.js`)
