# components/board_io/ — the code that drives a board's hardware

**Changes here are risky. Make one only when the task asks for it explicitly.** Nothing in this directory is changed as
part of other work: no clean-up, no saving of flash or RAM, no shared helper, no newer or replaced driver component. The
same holds for the code that uses it to start a display (`panel/main/panel_display.c`, `probe/main/display.c`) and for the
display and touch entries in `idf_component.yml`. If other work seems to need a change here, or you find a fault, write
down what you found, stop and ask.

Why: a mistake here turns a working screen black or a touch dead, on every board with that part. Panels fetch a release by
themselves within about an hour. The roll-back after an update does not help: it notices a crash or a lost connection, not
a black screen. The host tests and the emulator compare commands, they do not see a picture.

When a change was asked for:
- **Small:** one controller or one part per pull request, nothing else in it.
- **Cross-checked:** the data sheet (name, version, page) and at least one other project known to show a picture on that
  part. Say where they disagree with us or with each other. A component's function may mean the opposite of its name: check
  the commands that reach the display, not the call.
- **Compared:** the command trace before and after (`tools/lcdgolden.py`), every difference explained in the pull request.
- **Reviewed** by someone who did not write it, against the same sources.
- **Seen:** start, colours, orientation, picture edges and touch on a real board with that part, named in the pull request
  with what was seen. Without that it may be written and reviewed, but it does not go into a release; say "not seen on a
  real board" in the first line.

`README.md` lists drivers that look alike and what sharing them would save. It is a record, not a to-do list.
