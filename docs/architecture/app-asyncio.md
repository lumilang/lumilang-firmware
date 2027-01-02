# Why an app's asyncio is MicroPython's own, unchanged

Decided 2027-01-01. The requirements are PLG-135 (MicroPython stays unpatched), PLG-191 and PLG-202.

The question: does an app's asyncio (PLG-191) come from MicroPython, with or without changes, or is it a smaller scheduler of our own?

| | flash against the choice, bytes: S3 / S3 with 4 MB / P4 | a task switch | what it costs |
|---|---|---|---|
| **chosen: MicroPython's files unchanged, the panel's clock, waiting and error report around them** | 0 | 1 | the most flash and the slowest switch |
| the same files with 30 edits | -3,764 / -3,768 / -4,055 | 2.5 to 3.5 times faster | the edits are made again at each update; three no longer fit MicroPython's newest source; no `asyncio.run()` |
| our own loop file, the other files unchanged | -2,550 / -2,530 / -2,855 | 1.4 times faster | we maintain the loop |
| our own scheduler in C | -6,479 / -6,487 / -6,509 | 2.5 to 3.5 times faster | 704 lines that only we test and document; no `asyncio.run()`; it differs from MicroPython where no one expects it |

Measured 2027-01-01: flash as the linked image's code and constants, a switch as instructions counted on a 32-bit host build.

The reason: about 4 KB more flash buys code that MicroPython maintains, documents and tests, and that people and AI models already know,
so a program written for it runs (PLG-202). Twenty tasks that each wake ten times a second take 15 to 19 % of the interpreter's time,
and drawing is not in that.

What follows: the files are never patched. An update is a change of the pin, after which the checks of PLG-135 and
MicroPython's own tests (PLG-202) say whether it fits. What the panel needs stands around the files (`panel_asyncio.py`, `python_dev_async.c`). How the unchanged files
are stored is open and not part of this: leaving out their line numbers saves 642 bytes on each chip, was weighed, and is left alone for now.

Reopen it when a fault in MicroPython's files hurts an app and no release mends it, when an update no longer fits without a patch, or
when an app that people use cannot keep its pace because of the switch.
