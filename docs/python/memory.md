# Memory and limits

<!-- generated: limits -->
| | At most |
|---|---|
| The script | 16,384 bytes |
| Memory for an app | 64 KB |
| Memory for an app with the network | 128 KB |
| The top level | 200 ms |
| One function for a tap or a timer | 20 ms |
| With the network: each of these, or one step of a task | 10 s |
| The shortest period of a timer | not below 33 ms |
| Timers | 8 |
| Events the app listens for | 64 |
| Different names one function sets | 64 |
| One text on the screen | 1,024 bytes |
| Events one function sends | 8 |
| One `read()` of an answer | 1,024 bytes |
<!-- end -->

An app that passes a limit gets an error that names it, or ends with that text in the panel's log. The rest of the panel goes on.

## Use little

**Go through things one at a time.** This sum never holds more than one number:

```python
print(sum(n * n for n in range(1000)))
```
```text
332833500
```

With square brackets inside, `sum([...])`, the whole list would be in memory first.

**Build a long text in parts** and join it once. `text += part` in a loop copies everything again each time.

```python
parts = []
for day in ("Mon", "Tue", "Wed"):
    parts.append(day + " 21")
print(", ".join(parts))
```
```text
Mon 21, Tue 21, Wed 21
```

**Keep what you show, not what you read.** From an answer of 200 KB take the five titles on the screen and let the rest go
([the web](web.md)).

**Put a bound on everything that grows**, such as a history:

```python
history = []

def add(value):
    history.append(value)
    if len(history) > 3:
        del history[0]

for value in range(6):
    add(value)
print(history)
```
```text
[3, 4, 5]
```
