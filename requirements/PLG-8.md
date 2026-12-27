# PLG-8 — The build service is the trusted component

## need

Composing images on demand moves the whole security question from the
device to the builder. The device is better off — it runs only images we
compiled and can sign, so there is no downloaded native code and no
sandbox to write. What replaces it is a supply chain: who may request a
build, which plugin sources are admitted, and the fact that a hostile
plugin is now a build-time compromise of every image containing it rather
than a runtime compromise of one panel.

Nothing here is built. It is recorded so that "sandboxing is not needed"
is a consequence of a decision rather than an omission.

## accepts

- a build request is authenticated and attributable
- plugin sources are admitted deliberately, not by being present
- an image names the exact plugin revisions it was built from
- images are signed, and the device refuses one that is not

## note

"There is no downloaded native code and no sandbox to write" is true of
PLG-1's path and false of PLG-12's, which is the main one. A module is
downloaded code - not native, and bounded by the runtime rather than by
the build service - so the trusted component is not the same component
and the questions are not the same questions. What signs an image and
what signs a module are both unanswered; this records that the second one
exists.
