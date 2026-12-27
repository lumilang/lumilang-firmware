# LAB-1 — Build, boot, screenshot and interact headlessly

## need

UI work has to be verifiable without hardware, by a person or an agent,
including what the panel actually looks like.

## accepts

- one command goes from source to a booted, screenshot-able emulator
- widgets can be addressed by name rather than pixel coordinates
- a widget tapped by name is pressed on the visible part of it, its scrolling ancestors moved first; one whose centre cannot be brought into view is refused, not tapped
