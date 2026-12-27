# DEV-71 — A panel with a presence sensor on a GPIO tells the server whether someone is there, and lights its screen when someone comes

## need

A user whose board has a socket for a motion sensor (a PIR module on one GPIO, as on the Adafruit FunHouse) wants the
screen to light when someone walks up and the server to know whether someone is in the room, for automations. The wake
class `presence` existed with nothing behind it.

## accepts

- the setup line's `wake=` row of class `presence` names the sensor: pin, active level (low, else high), pull (`external`
  or `none` where the board has its own resistor) and action (`display_on` or `ignore`); the first such row is read, a
  line without one reads nothing (`panel/test/test_presence.c`)
- the reading table (DEV-67) carries `presence`: at boot as the output stands, true at the first motion, false 60 s after
  the last, so someone sitting still between a PIR's short pulses still counts; a change reaches the broker at once (host
  test; the at-once path is DEV-18's)
- the reading says a sensor is configured, never that one answers: an empty socket reads as nobody there (note)
- an interrupt latches each active edge, so a pulse that ends while the UI task is busy still counts (host test of the
  latch rule)
- an arrival lights a dark screen when the row says `display_on`; someone still sensed keeps a lit screen lit and never
  lights one put out (host test against the display's idle machine)
- the row wakes deep sleep as a pad at its active level, under PWR-9's rules (registry checks)
- the switch `CONFIG_PANEL_SENSOR_PRESENCE` is on in exactly the image classes with a board whose file declares a presence
  wake source (`tools/test_boards.py`), so other images keep their size
- hypothesis: on a FunHouse with Adafruit's mini PIR (product 4871) the screen lights as a person walks up and `presence`
  follows them (glass)

## note

FunHouse: net PIR_SENSE is ESP32-S2 GPIO16, held low by R14 (1 MΩ) with nothing plugged, socket powered from 3.3 V
(https://github.com/adafruit/Adafruit-FunHouse-PCB/blob/4d8cb249c480c1fc4cf6891359cfbdf1c264d2a9/Adafruit%20FunHouse.sch);
its row would be `pir.p.16.h.x.od.d`. The module holds its output about 2 s after the last motion and then ignores motion
for about 2 s (https://cdn-shop.adafruit.com/product-files/4871/4871_C15784.pdf). No image class builds for the ESP32-S2
yet, and no board file declares a presence source, so no shipped image carries the switch today.
