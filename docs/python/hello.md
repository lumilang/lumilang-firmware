# Hello

An app is two files: a screen and a script. The screen says what is shown and what a finger sends. The script is Python and runs on the
panel. They meet in two places:

- **Values**: the script sets `n`, and a label with the text `{n}` shows it.
- **Events**: a button sends a name such as `count.more`, and the script runs the function it gave for that name.

`hello.lumi.json`, the screen:

```json
{"lumilang": 1, "id": "hello",
 "classes": {"key": {"background-color": "accent", "color": "on-accent", "border-radius": "2mm"}},
 "root": {"type": "col", "width": "fill", "height": "fill", "align": "center", "justify": "center", "gap": "3mm", "children": [
  {"type": "label", "id": "number", "text": "{n}", "width": "20mm", "text-align": "center"},
  {"type": "button", "id": "more", "class": "key", "text": "More", "width": "24mm", "height": "10mm", "on": {"tap": "count.more"}}]}}
```

`hello.py`, the script:

```python taps="count.more count.more" screen="n = 2"
import lumilang

count = 0

def more():
    global count
    count += 1
    lumilang.set(n=count)

lumilang.set(n=count)
lumilang.on("count.more", more)
```

After two taps the panel shows 2.

The script runs from top to bottom once. After that the app goes on as long as something is registered, here the function for the button.
Keep the top level short: set the first values, register, done.
