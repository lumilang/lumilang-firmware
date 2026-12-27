# PLG-3 — Large code is shared by being linked once

## need

Everything large should be sharable between plugins. Under build-time
composition this needs no mechanism at all: mbedTLS, lwip, an HTTP client
and a shared library plugin appear in an image once however many plugins
require them. The claim is only worth making if it is measured, so it is
measured three ways — the image for A, the image for B, and the image for
both — and the saving is the difference.

## accepts

- size({A,B}) is materially less than size({A}) + size({B}) - size(base)
- the marginal cost of a second plugin sharing a library is reported
- the numbers come from built images, not from estimates
