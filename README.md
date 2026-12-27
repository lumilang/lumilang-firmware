# LumiLang

One firmware, any screen, changed centrally without a reflash.

An ESP32 display that ships with **no UI compiled in**. It knows how to parse a
UI description, hold named state, report interactions, and keep working when
the server is gone. What is on screen is the server's business.

To try it on your own computer in a few minutes, without a board: [`DEVELOPING.md`](DEVELOPING.md).

## The register is the source of truth

`requirements.yml` defines the shape of the software. Code carries markers
back to it, and `tools/reqtrace.py` enforces the link in both directions:

```sh
python3 tools/reqtrace.py check       # every requirement traced, every marker resolvable
python3 tools/reqtrace.py map         # the whole matrix
python3 tools/reqtrace.py show DEV-6  # one requirement and its code
python3 tools/reqtrace.py impact D2   # what to revisit if this requirement is retired
python3 tools/reqtrace.py cost        # measured penalties, not estimates
python3 tools/reqtrace.py projects    # the projects, and where they couple
python3 tools/reqtrace.py project probe   # one project's whole constraint set
python3 tools/reqtrace.py driver acceptance   # one driver, and what serves it
```

This tree is several projects, not one, and a constraint binds some of them and
not others. The `projects:` block at the top of the register names each project
once and every requirement says which it binds — `projects: all` written out
where a constraint binds everything, because that is a strong claim and worth
seeing. Before that field existed there was no way to ask what a given project
was actually under, so a new one inherited everything or nothing depending on
who was reading.

The register also carries `drivers:` — the guiding ideas the products are meant
to grow towards, kept vague on purpose and deliberately *not* held to the
well-formedness bar the requirements are. Requirements cite the drivers they
serve, and the relation is many to many in both directions: one driver is
served by several properties, and one property serves several drivers.
`reqtrace driver <name>` reads it the other way, which is how "why does this
exist" gets an answer as well as "what did it put in the tree".

`impact` is the point of the exercise: when a constraint stops being true, it
names every region that exists only because of it, so the code can shrink back
instead of accreting. Add or amend the requirement first, then the code.

Every mechanical check that can fail a PR — what it catches, why, and where
it's enforced — is catalogued in `QUALITY-GATES.md`.

## Layout

    requirements.yml      the constraints, with rationale, acceptance criteria and measured cost
    tools/reqtrace.py     traceability both ways
    probe/                board identification firmware - works out what a panel is
    panel/                the application a board runs once the probe has identified it
    plugin/               the plugin architecture: format, composer, capabilities, plugins
    plugin-labs/          a container in which a plugin gets developed and tested (design only)
    lumilang/                the panel description format and its validator
    netscout/, mcp/       host-side network tooling, reachable as agent tools
    boards/               the supported boards, one file each, pins traced from schematics
    boards/reference/     ESP32 display boards harvested from other projects, each with
                          the URL it was read from. INDEX.md is the readable table;
                          corpus.yaml and boards/<id>.yaml are what the tools consume.
    .claude/skills/       the emulator workflow, wired for agents

`ARCHITECTURE.md` maps the runtime this layout produces — FreeRTOS tasks,
LVGL, the plugin composer, capabilities and the WASM/WAMR module host.

`panel/` takes `esp_lcd_qemu_rgb` as a managed dependency
(`panel/main/idf_component.yml`) as of PR #467, not a vendored copy under
`components/` as before; see LAB-9 for the QEMU-timing requirement this
driver has to meet regardless of how it's distributed.

That list is a reading aid and it is not the answer to "what do we ship?" — it
names eleven of eighteen top-level directories and it has drifted before.
The answer is in `requirements.yml`'s `trees:` block, which classifies *every*
top-level directory as `ships`, `supports`, `neither` (not shipped and not
needed) or `unclear`, with the evidence written beside each and, for anything
in `neither`, what has to happen before it can go. `python3
tools/treecheck.py show` prints it; `check` fails when a directory belongs to
no classification, so the list above can go stale but that one cannot. REG-2.

## Working on it

[`DEVELOPING.md`](DEVELOPING.md) is the start: the panel as a Linux program or a screen in your browser, clickable, with one
command and without ESP-IDF or a board.

```sh
python3 tools/light_build.py panel      # the panel's own code, on http://localhost:8765/
python3 tools/light_build.py browser    # a LumiLang document, drawn by the engine in the page
```

The whole firmware also boots in an emulator, in the `esp32-lab` pod:

```sh
espsim run           # compose, build, boot, wait for ready  (~40 s cold, ~8 s warm)
espsim tree          # what is on screen, with tap coordinates
espsim click home_title
espsim shot ui.png   # screenshot the emulated panel
```

The widget names come from the LumiLang document a plugin's view puts on screen,
so `espsim tree` is how you find out what to click rather than a list to
memorise.

See `.claude/skills/esp32-sim/SKILL.md` for the full workflow and the gotchas
that cost real time.

## Status

Proof of concept. Production concerns — security hardening, OTA, provisioning,
fleet management — are deliberately parked and listed as such in the register.

Two open questions shape everything downstream: how layout adapts across panel
sizes (`SRV-6`), and moving the wire format off the LVGL XML Specification,
which carries its own restrictive licence separate from LVGL's MIT core
(`LIC-1`).
