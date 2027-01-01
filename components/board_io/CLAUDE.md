# components/board_io/ — the code that drives a board's hardware

**Changes here are risky. Make one only when the task asks for it explicitly.** Nothing in this directory is changed as
part of other work: no clean-up, no saving of flash or RAM, no shared helper, no newer or replaced driver component. The
same holds for the display and touch start code in `panel/main/panel_display.c` and `probe/main/display.c`, and for the
display and touch entries in `idf_component.yml`.

A task asks for it when it names the board, part or driver to change, or cannot be done without changing it, such as a
dead touch or a new controller; say so before you start. Saving memory, cleaning up or a version bump from a bot is not
such a task. If you notice a fault here during other work, leave it as it is, report what you found and ask; carry on with
the rest of your task.

Why: a mistake here turns a working screen black or a touch dead, on every board with that part, and panels install a
release by themselves. The roll-back after an update does not help: it notices a crash or a lost connection, not a black
screen. The host tests and the emulator do not see what a real display shows.

When a change was asked for:
- **Small:** one controller or one part per pull request, nothing else in it.
- **Cross-checked:** the data sheet (name, version, page) and at least one other project known to show a picture on that
  part; if one of them does not exist, say which. Say where they disagree. A component's function may mean the opposite of
  its name: check the commands that reach the display, not the call.
- **Compared:** the commands that reach the display, with their data bytes and waits, before and after, every difference
  explained in the pull request. `tools/lcdgolden.py` does not show this: it records driver calls with stand-in start tables.
- **Reviewed** by someone who did not write it, against the same sources.
- **Seen:** start, colours, orientation, picture edges and touch on a real board with that part; name the board and what was
  seen. Without that, say "not seen on a real board" in the first line of the pull request and ask before it is released.

`README.md` lists drivers that look alike and what sharing them would save. It is a record, not a to-do list.
