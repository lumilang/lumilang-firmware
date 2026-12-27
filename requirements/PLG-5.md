# PLG-5 — A panel knows which plugin set it is running

## need

A fleet where a panel cannot say what is on it is a fleet nobody can
debug. The set identifier is a hash of the canonical, sorted,
version-pinned set plus target and base firmware version, and it travels
in the app version string — so the hourly manifest check in
panel/ (OTA-3) compares plugin sets with the comparison it already does,
and a changed set looks exactly like a changed version. No second update
path.

## accepts

- the set identifier is readable from the running firmware
- the same set always hashes the same way
- a changed set changes the app version string
