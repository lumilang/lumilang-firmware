# DEV-36 — A panel loads a bundle it was sent, kept in flash across a reboot, and renders from it with no copy of what it can read in place

## need

FMT-14 defines the bundle; this is the panel's side: receiving it, keeping it where a reboot finds it, and drawing
its document and pictures from the mapped bytes. Design: the bundle design study, §B.5. Its
transport, signer and partition are owner decisions there (§D).

## accepts

- a bundle reaches the panel by the transport the owner chose, is written as it arrives into a PluginFS entry with its size and sha256 announced first, and replaces the last one only when whole and checked; a torn transfer leaves the last one up
- the panel opens it with lumibundle_open() and its device class's limits, parses the document entry and renders it through lumilang_load_parsed(); a refusal is reported on `up/lumilang/report` with the reason and the figure
- a `sha256:` image source is drawn from the bundle's entry in place when it is stored uncompressed
- after a reboot with no server, the panel renders the last bundle (DEV-6)
- QEMU: a bundle sent over the broker renders, and a corrupted one is refused and reported while the screen up stays

## note

Next; not built (stopped for the owner decisions). Building it drops `LUMILANG_LAZY=0` from `lumilang/ports/esp-idf/lumilang/CMakeLists.txt`: until then a panel image carries no reach hook (FMT-15).
