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
- Set only what changed. The screen draws again only what depends on it.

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

Use the same names again for whatever is shown, here `name0` to `name3`. One function can set only so many different names
([memory and limits](memory.md)).
