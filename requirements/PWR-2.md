# PWR-2 — A woken panel reconnects fast, draws only what changed, and goes back to sleep with the rails held

## need

A deep-sleeping panel loses RAM, Wi-Fi and the broker session, and only the e-paper glass keeps its image. A wake must therefore find its state again, reach the broker in about a second, draw only if the content changed, and return to sleep without leaving a rail floating or the controller powered. A brown-out or a bad record must never leave a ghost or a partial refresh on a controller that lost its old image.

## accepts

- a record kept across deep sleep holds the glass hash, revisions, partials since the last full refresh, check-ins since the last battery report, the Wi-Fi channel and BSSID and a failure count, with a magic and CRC; an invalid record takes the first-wake path with a full refresh (host test)
- the first refresh after a deep-sleep wake is full unless the board is recorded as keeping its old image; a full refresh follows ten partials and at least once in 24 h (host test)
- before sleeping the controller is off with BUSY clear, the `hold:` and panel power pins are latched, and `up/status` is retained `sleeping` before a clean disconnect (QEMU boot log for the order; the latch itself only on glass)
- a wake connects with the cached channel and BSSID without a scan, a session kept across sleeps, and every subscription renewed; one failed connect falls back to a scan, then to a sleep of twice the interval, at most four times (host test)
- a timer wake whose `dn/lumilang/rev` carries the document and state hashes the record holds draws nothing and subscribes to neither; any other wake, a different hash or no `rev` within three seconds subscribes to both (host test over lumilang-remote and the core; the glass itself only on a board)
- the record's document and state hashes are noted only once the frame carrying them has been built (the `built` report, or a state drawn), never when they are received; a wake that received but did not draw leaves the record to differ, so the next wake fetches again (host test over lumilang-remote)
- a frame whose hash the record holds for the glass is not sent, and a timer wake draws nothing until the link has settled (every subscription answered, 0.8 s without a message); key and first wakes wait up to 20 s (PWR-7) (host test; the draw only on glass)
- every frame LVGL offers a woken panel is counted with its hash, its kind (full, partial or dropped as already shown), its start and its duration, in `up/power` (host test of the report; the counts only on a board)
- capability `control` 1.13 carries the link's progress, the retained `dn/config/power` text, the sleep kind and the core's goodbye between the core and mqtt-link: a sleeper keeps its session and subscribes at QoS 0, a resumed wake leaves its retained announce alone, and `power` and `sleeping` are retained before a stop that keeps the will unsaid (host test over mqtt-link)
- a timer wake answers every LVGL flush at once while it gathers its screen, so the main loop never waits for the glass, reaches the liveness tick and the link release, and the retained screen is rendered once it is in (esp32s3 build compiles and links; unverified on glass)

## note

2026-10-18: a timer wake hung 300 s until the liveness watchdog because a flush held unanswered made LVGL's next single-buffered render spin before the release could run; an invalidation resumes the refresh timer, so pausing it cannot hold. Seen on a TRMNL OG 7.5; the fix is unverified on glass.

2026-10-17: slice 4 lands everything above except the `dn/lumilang/rev` line, which waits for Home Assistant to publish that topic (HA-88). The line is built in the revision-hash slice; a theme published alone does not reach a skipped wake until a hash differs or a key wakes the panel.

2026-10-16: slices 3 and 4 of the e-paper battery work. Sleep current, wake-source behaviour, held rails, partial refresh after sleep and reconnect time need a current meter and a board; none is claimed.
