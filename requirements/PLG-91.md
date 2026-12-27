# PLG-91 — A plugin's host-tier compile runs under ASan/UBSan by default, not as an ad hoc extra

## need

`-fsanitize=address,undefined` finds a wrong-sized buffer, an out-of-bounds
write, an unaligned access or a leak in seconds on the machine that already
runs a plugin's host-tier test, the cheapest tier (~4 s in a tinylab). Run ad
hoc it catches only what somebody remembered to run it against; as the default
it catches it on every push, as `-Wall -Wextra` does for what a warning can
see.

Two places compile a plugin's own C at host tier with plain `cc`: `harness.py
test <id>` (`cmd_test`) and `plugin/test/host_tests.sh`. Both default to
`-fsanitize=address,undefined -fno-omit-frame-pointer`; `HOST_SANITIZE=0`
turns it off to chase a sanitizer-only false positive, never to wave off a
real one. Tier 2 (LVGL rendering) and tier 2b (the booted OS) are not covered:
a much larger compile whose latent findings are separate work.

## accepts

- `plugin/host/harness.py cmd_test`'s compile and link both carry
  `-fsanitize=address,undefined -fno-omit-frame-pointer` unless
  `HOST_SANITIZE=0`
- `plugin/test/host_tests.sh`'s `CC` variable carries the same flags under
  the same env var, so every test line in that file gets them for free
- in `host_tests.sh` UBSan does not recover (`-fno-sanitize-recover=undefined`): the first undefined
  behavior ends the test with a failure instead of printing beside a pass
- every existing test in both files passes clean under the new default
  (verified by a real run, not assumed)
- a synthetic, real bug (a wrong array bound in a magic-packet frame
  builder) is shown to be caught by the new default, then reverted
- the one real latent leak the new default surfaced
  (`cap_control_replies_to()`) is named to LSan's own suppressions
  mechanism (`plugin/host/lsan-suppressions.txt`), not suppressed by
  disabling the sanitizer, skipping the test, or annotating the source
  under test with sanitizer-conditional code
- `HOST_SANITIZE=0` exists as the documented way to turn the default off,
  for a sanitizer-only false positive, and is not itself exercised to hide
  a real failure
## note

Verified: every test in `host_tests.sh` and every `harness.py test` suite
passes clean under the new default, and the sanitizers engage (a synthetic
stack overrun aborts with `AddressSanitizer: stack-buffer-overflow`, and an
off-by-one reintroduced in `plugin/caps/cap_wol/wol_frame.c`'s magic-packet
loop is caught by `test_wol_frame`, then reverted). One real latent finding:
`cap_control_replies_to()` binds a task's `stdout` through `fopencookie()` and
never frees the cookie, by design, since a real task never exits and the bind
happens once; LeakSanitizer cannot see the pointer glibc keeps inside the
`FILE*`, so it reported a leak on every host run that binds a sink. Suppressed
through LSan's out-of-source mechanism, `plugin/host/lsan-suppressions.txt`
(`leak:cap_control_replies_to`, reasoning beside it), wired via `LSAN_OPTIONS`
in both runners, not an in-source `__lsan_ignore_object()`: that would be the
first sanitizer-specific code in production capability source, and every
future case would copy an `#ifdef` block into the file under test.
