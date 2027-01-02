# A coding agent at a panel

What an agent needs is on the panel itself: `curl http://PANEL/` names the board and its size, `curl --compressed http://PANEL/agents.md`
([source](../plugin/plugins/local-edit/agents.md)) has the access, the calls and the design format. This page holds what does not fit there.

## Send a large design compressed

`POST /api/try` takes a gzip body too, if its window is 4 KB and its head holds no file name; one made by plain `gzip` is refused. What is stored
compressed is sent back compressed.

    python3 -c 'import sys,zlib;c=zlib.compressobj(9,8,28);sys.stdout.buffer.write(c.compress(sys.stdin.buffer.read())+c.flush())' <s.json >s.json.gz

`POST /api/check` takes the plain text only. A Python app is sent as plain text too: in a compressed design the script is not run.
While an upload is on its way, 30 seconds at most, no other stored design opens.

## What is on the screen

`GET /api/tree` lists it, a JSON object a line: type, id, text, box in px, the event a tap sends. Only a firmware built with `PANEL_TREE_DUMP=1` has it (a release answers 404). No panel sends a
picture: that would take a second copy of the frame.

## Reading the log and the events

The log is a ring: 2 KB, or 16 KB on a board with PSRAM. `X-Next` names where the answer ended. What went between `since` and now, or while an answer
is sent, is marked in its place, `[120 bytes lost here]`; `[the log before this is lost]` comes first when `since` is of a log that is gone, as after a restart.
A line over 159 characters ends in `...`. What taps sent is not in the log but in `events` of the status: the last eight, numbered `n`; a gap in the
numbers is what was missed, `"cut":true` a value that was longer.

Log, status and tree come in pieces. One that breaks off has no closing chunk, which HTTP clients report; the panel never ends it as if it were whole.

## What the panel left out

`made.ignored_props` in the answer of `try` counts it. The log of a board names it as a number, such as
`F184`: the text stands beside `LUMILOG(W, 184,` in the engine's source.

## Examples

[lumilang-engine/lumilang/examples](https://github.com/lumilang/lumilang-engine/tree/main/lumilang/examples)
