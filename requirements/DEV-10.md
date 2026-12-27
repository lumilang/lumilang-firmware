# DEV-10 — Transport behind a port

## need

The link is the one thing the emulator cannot provide, so it must be
substitutable. Everything above it is written once.

## accepts

- swapping the link implementation requires no change above the port it sits behind: one header declares the link, and nothing above it names a transport
- the emulator runs the full protocol over its serial channel

## note

`ui-client/` was deleted on 2026-09-04 and this entry's three markers (`link.h`, `link_sim.c`, `sim_control.c`) went with it. It is re-anchored and stays `done`, because `panel/main/ctrl_channel.h` is this requirement in the panel's own words: the verbs live behind a header that "answers lines and opens nothing", and nothing in that file knows what a UART is. Both accepts lines hold against that split. Swapping the implementation requires no change above the port: on the bench `sim_control.c`'s console reader feeds `ctrl_feed()`, and on a board a composed transport plugin does, through `cap_control_feed()`, with no verb changing. The emulator runs the whole vocabulary over its serial channel, which is what `sim_control.c` is. The first accepts line names the port instead of the gone `link.h`. LAB-13 and PLG-37 assert consequences of the same split and are anchored in the same file: three constraints on one piece of code.

