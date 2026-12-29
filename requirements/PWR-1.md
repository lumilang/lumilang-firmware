# PWR-1 — A battery panel sleeps unless a lease holds it awake, and wakes on the keys its chip can wake on

## need

A battery e-paper panel that never sleeps empties its cell in days, yet one that sleeps blindly breaks an update in flight, a setup screen or the console. Today no sleep state exists: UI-13's off only stops updating. The panel needs three power states, a rule for when sleeping may begin, a ceiling on staying awake, and the set of sources that can wake it, which the board declares (HW-173) and the chip's capabilities confirm.

## accepts

- the states are active, light sleep and deep sleep, and the sleep mode `off` keeps a panel in active at all times, so a panel on mains behaves as it does today (host test)
- sleep begins only when no lease is held, and a lease is named for each of the unconfirmed image, a transfer, a board-settings trial, a characterisation, the console, a `hold` request, the interaction window and the first boot (host test)
- a stuck awake panel is put to sleep after `awake_max` seconds, 90 by default, unless a lease holds it; each lease has its own bound: a transfer 5 minutes, an unconfirmed image and a first boot 10 minutes, a trial 60 s, a hold 30 minutes, a key window 20 s idle (host test)
- the sleep interval is clamped to 60-86400 s for deep sleep and 10-86400 s for light sleep, and the battery report count to 1-100 (host test)
- the wake sources armed for deep sleep are the board's declared sources the chip can wake from (PWR-9, HW-173); a board that declares none keeps its keys on RTC-capable pins (esp32s3 GPIO 0-21, esp32c3 GPIO 0-5), and with none only the timer wakes the panel (host test)
- a key wake is consumed, then keys work until 20 s have passed without a press; each press renews the 20 s, and a key held down renews it at every poll, so the 10 s settings hold of UI-116 never loses the window (host test of the lease rule; the polling call in `panel_keys.c` is a real build only)
- the `HOLD <seconds>` control verb takes the hold lease, at most 30 minutes, and `HOLD 0` lets go; the lease is taken on the next pass of the LVGL task (host test of the lease; the verb is a real build only)

## note

2026-10-16: the maintainer decided on sleep with wake-up, a configurable mode and interval, and a battery report every X updates; X counts check-ins (default 4), sleep is `off` until enabled, a key wake is consumed and opens the 20 s window. Concept in reports/epaper-battery/concept.md. Slice 1 is the pure logic; entry into deep sleep is PWR-2.
