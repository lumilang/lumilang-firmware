# Testing an app

## The screen, on your computer

On a Linux machine, in a copy of this repository:

```sh
python3 tools/light_build.py browser hello.lumi.json
```

Your browser shows the screen as a panel draws it, and draws it again when you save the file. Values for it stand in
`hello.state.json` beside it, for example `{"n": 2}`.

## The thinking part, with your own Python

Keep what calculates apart from what talks to the panel. Such functions run anywhere, so you can try them with the Python on your
computer:

```python
def until(minutes):
    """'2 h 05 min' of 125."""
    hours, rest = divmod(minutes, 60)
    return "%d h %02d min" % (hours, rest) if hours else "%d min" % rest

for minutes, text in ((5, "5 min"), (125, "2 h 05 min")):
    assert until(minutes) == text, until(minutes)
print("ok")
```
```text
ok
```

Try what hurts: nothing at all, the longest text, an answer that is cut off, a number where you expect a text. What the panel's Python
does differently is in [Python here and Python on a computer](differences.md).

## The app, on a panel

Open it on the smallest panel you want to support, and try this list:

1. Tap every button twice, quickly.
2. Switch the router off and on again. The app says what is wrong and recovers by itself.
3. Leave it open for a night.
4. Close it and open it again.

`print()` goes to the panel's log. An error that nobody catches stands there too, with its line.
