# LAB-30 — A fresh clone runs the panel on Linux and a document in a browser without ESP-IDF

## need

ESP-IDF is a download of several gigabytes, and most changes to a screen, an app or the panel's logic do not need it. Someone who
clones the repository on a plain Linux machine, or in WSL 2 on Windows, must see and press a screen with the distribution's
compiler and Python alone.

## accepts

- on a plain Ubuntu with `git`, `python3`, `python3-yaml` and `build-essential`, `tools/light_build.py panel` builds the panel's own code and serves it on a local page whose clicks and drags reach the panel; a changed source is built and shown without a restart by hand
- `tools/light_build.py browser` serves a LumiLang document drawn by the engine as WebAssembly in the page, and draws it again when the file changes
- `tools/light_build.py test` runs the plugins' tests
- neither ESP-IDF, a private repository nor a token is needed, and every library comes from a pin in this repository; the pinned mbedTLS is the commit of the recorded ESP-IDF (`tools/test_idfcheck.py`)
- `DEVELOPING.md` holds the steps, what each way cannot show, and what it downloads; README.md and CONTRIBUTING.md link to it
- a pull request that touches these builds or the guide, and the nightly run, start the guide's own commands and follow an edit (`tools/light_build/test_light_build.py`)
