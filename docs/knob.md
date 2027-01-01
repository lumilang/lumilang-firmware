# A knob

<!-- @req HW-42 @req UI-100 -->

A rotary encoder on two GPIOs, and its press. A design made for touch works with it unchanged. Supported on the ESP32-S3, C3 and P4;
the images for the plain ESP32 carry no driver. An encoder behind an I2C expander is not read.

## Add one to a board

In the board file (`boards/<id>.yml`):

```yaml
buses:
  encoder: {a: 41, b: 40, edges_per_click: 4}
  button: 42
keys:
  - {pin: button, role: act}
```

| field | is |
|---|---|
| `a`, `b` | the GPIOs of the two contacts; turned clockwise, `a` changes before `b` |
| `edges_per_click` | how often the two contacts change, both counted, from one click to the next: 4 (also when left out), 2 or 1; 0 for a knob that closes one switch per direction |
| `role: act` | the press, to ground; a second key beside it may be `back` |

The chip's pull-ups are switched on, so a board needs none. A panel already set up takes the same by its setup line, over the cable:
`setup knob=41,40,4 keys=42`. The panel asks whether it still shows and answers,
as for every pin; a GPIO of its flash is refused.

Find the values on the board, with a design that shows a number (the one below): turn ten clicks clockwise.

| you see | change |
|---|---|
| 10 steps up | nothing |
| 10 steps down | swap `a` and `b` |
| 5 steps | halve `edges_per_click` (4 to 2, 2 to 1) |
| 20 steps | double it |
| nothing, or now and then a step | a wrong GPIO; where the log says at start `1 keys` and not `1 keys and a knob`, none was opened |

An encoder's data sheet states pulses and detents a turn: changes a click are 4 × pulses ÷ detents. A bounce needs no setting: it
goes forth and back and counts nothing.

## Design for one

Nothing to add: a slider, an arc or a `drag` node that works under a finger works with the knob.

- The first control of a screen, or the only one, has the knob at once: each click is one `step` of it, or a twentieth of its range
  when it states none.
- While a turn would change a control, it wears a ring, before the first click too (its state is `edited`).
- A press lets go of it. Turning then moves the focus; a press on a button taps it, a press on another control takes that one.
- Held, the press is back.
- A knob without a press turns the first control, or moves the highlight; choosing and going back are done by touch.
- While the panel's keyboard is open, turning chooses a key and the press types it.

```json
{"lumilang": 1, "id": "thermostat", "classes": {"dial": {"border-radius": "60mm"}},
 "root": {"type": "box", "id": "ring", "class": "dial", "width": "fill", "height": "fill",
  "drag": {"angle": {"set": "target", "min": 16, "max": 30, "step": 0.5}}, "on": {"drag-end": "target.set"},
  "children": [{"type": "arc", "width": "fill", "height": "fill", "value": {"$": "target", "min": 16, "max": 30}},
               {"type": "label", "text": "{target}", "font": "display", "at": {"x": 50, "y": 50}}]}}
```

## What the host receives

The message a finger on the same control sends, so Home Assistant, an MQTT server or a script sees no difference:

```
disp/<id>/up/lumilang/emit   {"doc":"thermostat","v":"target.set","from":"target","value":21.5}
```

It is sent once, 600 ms after the last click, or at the press; not at every click. A press on a button sends that button's `tap`. A
turn on a screen with nothing to turn or focus sends nothing.
