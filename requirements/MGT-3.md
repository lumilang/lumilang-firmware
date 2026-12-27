# MGT-3 — What is on the screen is a name the panel already has

## need

The owner's ask for display content contains two very different requests. The cheap half should not wait on the expensive one: PLG-9 already decides which app owns the screen (exactly one does), so "showing the clock" is a fact the panel holds and reporting it costs a string, resolved against the set identifier without a per-panel lookup. Against that, one 800x480 frame is 768,000 bytes.

The name answers which app has the screen, whether the panel is instead on a screen of its own waiting for a network, and whether either changed: most of what someone wanting to know their panel is fine wants. It does not say the glass is lit (DEV-9: a blank panel is indistinguishable from a dead one), that the layout is right (the screenshot regression check: layout regressions are invisible to assertions on widget names), or that anything is physically in front of the panel.

## accepts

- which app owns the screen is reportable as a name, with no image sent
- the name resolves against the set the image was composed from, so a fleet interprets it without a per-panel lookup
- the report distinguishes an app owning the screen from the panel sitting on a screen of its own
- what the name cannot establish, that the glass is lit and that the layout is right, is stated where the capability is described
