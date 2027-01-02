# The screen and its events

## Values

`lumilang.set(name=value)` writes values that the screen shows. `lumilang.get("name")` reads one, also one that a slider or a switch on
the screen has written.

```python
import lumilang

lumilang.set(room="Kitchen", temperature=21.5)
print(lumilang.get("room"), lumilang.get("temperature"))
print(lumilang.get("window"))
```
```text
Kitchen 21.5
None
```

- A value is a number or a text. For on and off set 1 and 0, so that the screen can calculate with it.
- Set values that belong together in one call: they appear together.
- Set only what changed. The rest of the screen stays as it is.

## Taps

`lumilang.on(event, function)` runs the function when the screen sends that event. The function gets no argument. It reads what it needs
with `lumilang.get()`.

```python taps="light.toggle light.toggle light.toggle" screen="on = 1 | label = On"
import lumilang

on = False

def toggle():
    global on
    on = not on
    show()

def show():
    lumilang.set(on=1 if on else 0, label="On" if on else "Off")

show()
lumilang.on("light.toggle", toggle)
```

`lumilang.emit("light", 1)` sends an event of your own to the server the panel is connected to, for example Home Assistant.

## While a finger is down

A button sends its event when the finger lifts. For a talk button the app must know that the finger is still there. A node with
`"drag": {"pressed": "talking"}` holds the value `talking` at 1 for as long. No event comes with it, so look at the value often:

```python taps="talking=1 150 talking=0 150" screen="note = Released after a hold"
import lumilang

talking = False

def follow():
    global talking
    held = lumilang.get("talking") == 1
    if held != talking:
        talking = held
        lumilang.emit("talk.start" if held else "talk.stop")
        lumilang.set(note="Listening" if held else "Released after a hold")

lumilang.every(50, follow)
```

- A press shorter than the 50 ms can go unseen. One that has ended is never read as held.
- When the app is closed it sends nothing more. What receives `talk.start` needs a time limit of its own.

## Timers

`lumilang.every(milliseconds, function)` runs the function again and again.

```python taps="400" screen="left = 0"
import lumilang

left = 3

def tick():
    global left
    if left:
        left -= 1
        lumilang.set(left=left)

lumilang.set(left=left)
lumilang.every(50, tick)
```

Take the longest period that still looks right: a second for a clock, minutes for the weather.

## Every frame

`lumilang.on_frame(function)` calls `function(ms)` before each frame the panel draws. `ms` is the time since the frame before, 0 the first
time. Only an app without the network has it.

```python frames="200" screen="x = 100"
import lumilang

x = 0

def step(ms):
    global x
    if x < 100:
        x = min(100, x + ms * 0.05)   # 50 a second, however fast the panel draws
        lumilang.set(x=x)

lumilang.on_frame(step)
```

- A frame in which the function changes a value is followed by the next. When nothing changes, the calls stop, and the app costs nothing.
- While the screen is hidden nothing is drawn. The `ms` after such a pause is long: put a bound on it where that matters.
- There is one such function. A second call replaces it, and `lumilang.on_frame(None)` ends it.

Most movement needs no Python: the screen can move a value to its new place by itself.

## Lists

A list on the screen reads numbered values. Give it a fixed number of rows and say how many are in use:

```python
import lumilang

ROWS = 4

def show(names):
    values = {"rows": min(len(names), ROWS)}
    for row in range(ROWS):
        values["name%d" % row] = names[row] if row < len(names) else ""
    lumilang.set(**values)

show(["Bread", "Milk"])
print(lumilang.get("rows"), lumilang.get("name1"))
```
```text
2 Milk
```

Use the same names again for whatever is shown, here `name0` to `name3`. An app can set 64 different names in all; one more raises
`MemoryError` ([memory and limits](memory.md)).
