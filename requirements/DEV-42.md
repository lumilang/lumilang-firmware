# DEV-42 — A panel drives the relays and RGB LED its setup line declares, starts each in its stated boot state and reports their state on up/out

## need

A relay or an LED the board carries is useless to a home until Home Assistant can switch it. Some owners want an output to return as it was after a power cut, others want it dark; the boot state is their per-output choice, off unless they say otherwise. A relay restored into a crash loop, or a command channel that can force any pin, can switch a load nobody asked for.

## accepts

- each output starts in its setup-line boot state, `off` unless the line says `on` or `restore`, applied before the display and Wi-Fi start, its level set before the pin turns to an output so no pulse reaches the load; a lost broker changes nothing (host test with a fake pin driver; QEMU boot log shows the levels)
- `restore` returns the last commanded state kept in NVS, and only after a power-on, a deep-sleep wake or a restart the panel itself planned (update, user, setup); after a panic, a watchdog, a brownout, the EN pin or any unknown reset the output starts off (host test over every reset reason with a fake NVS; mutants turn it red)
- `restore` writes NVS only when the state changed, at most once in 60 s per panel with the last state winning, and never for an output on `off` or `on`; 1000 commands in an hour make at most 60 writes, and the PR states writes per day and years to the erase rating (host test, write counter)
- an unknown boot word reads as `off` and is counted in the boot report; an output on `on` or `restore` starts off below the battery floor and says so, and a HOLD lease changes no output (host test)
- the restart and watchdog paths never write an output; a soft restart returns a pin to its chip reset state, a deep sleep holds the level where the chip can, and the gap from reset to the policy applied is measured on a board and stated (source grep test; tester test)
- `up/out` members carry `boot` (the policy) and `start` (`off`, `on` or `restored`, or `off` with a `why` of `crash`, `battery` or `bad_policy`) (host test)
- an output is named `led` for the RGB LED and `relay1`, `relay2` for the relays in line order, and a name is `[a-z0-9_]{1,12}` (host test)
- a command is read tolerantly: a member it does not know is ignored, a wrong type or a value out of range refuses the whole command, and each refusal is counted and reported (host test)
- a command arrives on `disp/<device id>/dn/out/<name>`; a retained message there is ignored and logged once, and a command for an undeclared name changes nothing (host test)
- the state is retained JSON on `disp/<device id>/up/out`, one member per declared output with its kind and level, published after the pin changed; a panel with no output publishes nothing (host test in mqtt-link's tests)
- an RGB output takes red, green, blue and a brightness of 0 to 255, written as PWM of at least 4 kHz at the board's active level, on a channel and timer the backlight does not use (host test; a real esp32 and esp32s3 link build)
- a relay changes at most once in 500 ms; faster commands settle on the last (host test)
- no topic outside `disp/<device id>/` is used, never `disp/admin`; the control channel of a published image has no verb that drives an output, and a test build that has one is not publishable (source grep test)
- on glass the LED shows each colour and brightness, and the relay clicks, then follows its policy after a power cycle and starts off after a forced watchdog restart (tester test, issue labelled owner-test)

## note

2026-10-20: no plugin capability is added; the import surface of PLG-12 stays as counted. Boards without a declared output are untouched. 2026-10-20: the maintainer decided the boot state is configurable per output (off by default, on, or restore); high-power loads start off unless the owner set `on` or `restore` for that output, so no composer emits either word by default. Decision DEC-183.
