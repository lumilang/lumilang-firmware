# CI-1 — Every push produces flashable images

## need

Firmware that only builds on one developer's machine is firmware nobody
else can try. CI builds one image per silicon family (and, for a 4 MB module whose header and table differ from the
chip's, per flash size: HW-54), merged to a single file at offset zero so flashing needs no offsets, and refuses the push
if a LumiLang document or the requirement trace fails.

## accepts

- a push to main produces a flashable image per silicon family
- and one per 4 MB class (silicon family and flash size), published as `panel-<class>` and offered to every board file of that chip and flash size (HW-54)
- an invalid LumiLang document fails the build
- an untraceable requirement fails the build
