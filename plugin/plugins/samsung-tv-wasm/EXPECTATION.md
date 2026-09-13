# What samsung-tv-wasm's screen looks like

<!-- @req PLG-72 -->

What a person sees, in words, so that a render can be read against it. This is
the record of what was agreed about this screen: changing a sentence here is
a change to the product and needs the user's approval, and changing the
screen without changing this file is the drift this file exists to make
visible.

Written against the bench geometry — 320x240, rectangular, 167 dpi,
`hearth-dark`, gesture navigation, which is what the manifest's
`designed_for` asks for.

    python3 plugin/host/harness.py render samsung-tv-wasm --size 320x240,480x320

---

## Two documents, never a third thing layered under either

Nothing on this screen is tappable — there is no button here yet, because
there is no capability behind one: waking the TV and searching the network
need `cap_wol`/`cap_ssdp` wired into the module, and the interactive key grid
needs `send_key` wired to real widgets, neither of which this plugin imports.
So this is a status readout, not a remote, and `lumilang/TOUCH.md`'s
target-sizing rules have nothing to grade here — every rule about a tap
still holds (nothing here scrolls, nothing draws a way out, two renders of
the same state are identical), there is just no target for the size rules to
measure.

Both documents are the same shape: a state word, large, centred, and a
quieter note below it, centred and up to three lines. Nothing else — no
icon, no border, no reference to WAMR, asyncify, or any other detail of how
the channel is hosted. A person in front of the panel is told what is
happening and, where there is one, what to do about it; they are never told
how this plugin is built.

## The status document — nothing running

Shown at boot, and again the moment a channel or key job settles.

- **Never opened**: `Not connected` / `Waiting to be told which TV to
  connect to.` A fresh boot has no button to press either — the IP arrives
  over the control channel (`TVW OPEN <ip>`), from whatever told the panel
  which TV this is — so the note says what the panel is waiting *for*
  rather than implying a tap that does not exist.
- **Paired**: `Paired` / `This panel can now send keys to the TV.`
- **Not paired**: `Not paired` / the TV's own reason, when chan.c had one
  (`the TV refused this panel - choose Allow on its screen and pair again`,
  `certificate changed - pair again to trust it`, and the others chan_hello()
  and chan_open_seq() already produce) — never a second, vaguer guess at the
  same fact.
- **Key sent**: `Key sent` / `Delivered to the TV.`
- **Key not sent**: `Key not sent` / the channel's own reason, the same way.
- **Channel unavailable**: reached once, permanently, if the module never
  publishes an unwind buffer or traps mid-call. `Channel unavailable` /
  `The channel is not available. Reopening or restarting the panel may
  help.` — a sentence a person can act on, not just a report that it broke.

What is gone, on purpose: the old screen's one status line read the same
whichever of these it was ("module stopped" and a settled result both a
single centred label) and its subtitle — `samsung-tv's channel, hosted under
WAMR` — was correct and told nobody anything they could use. Also gone: the
suspension count PLG-64's own state machine kept (`"%s (%d suspensions)"`).
It is still in the `@@TVWASM` log line, which is where a number about how
this ran, rather than what happened, belongs.

## The busy document — a job in flight

Shown the instant a channel or key job starts, before the module is asked
anything, and held until it settles — which, for a real pairing wait, is up
to 30 s (`chan.c`'s `PAIR_WAIT_MS`).

- **Opening a channel**: `Connecting to the TV` / a live line, updated as
  chan_hello's own wait produces one — `allow this panel on the TV screen -
  27s left`, then `the TV is asking again - choose Allow on its screen, 22s
  left`, and so on down to zero. Before the first one arrives (rare — it is
  usually already there within the same tick that started the job): `Opening
  the channel...`.
- **Sending a key**: `Sending a key` / `Sending...`. A clean key delivery
  calls no note of its own — the channel proving itself quiet is the whole
  point of `g_open` — so this is what a person sees for as long as the send
  and its 30 ms drain take, then the status document's `Key sent`.

## What a wrong build would look like

- The busy document's note truncated mid-word — `lines: 3` on a `w: fill`
  label is what wrapping the longest line chan_hello produces (`the TV is
  asking again - choose Allow on its screen, 30s left`, or the timeout
  sentence, both the widest chan.c writes) depends on; fewer lines or no
  `w: fill` is where this breaks first.
- A settled result still naming a suspension count, or the WAMR/asyncify
  subtitle back on either screen — both are the exact regression this
  document exists to catch.
- The busy screen never appearing at all for a key send that settles within
  one tick on a real device (it does here, under the fake capability, only
  because nothing suspends) — see
  `plugin/plugins/samsung-tv-wasm/test_samsung_tv_wasm_busy.c`'s own header
  for what this fake can and cannot show, and `plugin/test/test_qemu.py`'s
  `samsungwasm_pairing` case for where a real suspension is checked instead.

## What this screen is checked against, and what is not

**The document's shape and content** is
`plugin/plugins/samsung-tv-wasm/test_samsung_tv_wasm*.c` — one scenario per
file (each its own process; the header of `test_samsung_tv_wasm.c` says why),
asserting on `hp_doc()` for every state above.

**A real emulator boot** is `plugin/test/test_qemu.py`'s `samsungwasm` case
(the existing settled-pairing assertion, unchanged) and its new
`samsungwasm_pairing` case (the busy document, caught mid-wait, before the
mock TV answers).

**What neither can see**: `lumilang/uicheck.py`'s graded pass needs a real
target build (`wasi-sdk` and, because this module imports two blocking
verbs, `wasm-opt`, PLAB-23) — this document carries no touch target for that
pass to grade in any case. The busy document's *live* note stream (chan.c's
own `tv_note` text, as opposed to the fixed defaults) is real module code
under a real interpreter; the host tier's fake `wasm` capability answers a
call synchronously and never runs the module's own lines, which is why the
QEMU case above is what actually shows the pairing-wait text rather than the
host tests.
