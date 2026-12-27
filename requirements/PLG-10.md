# PLG-10 — Images are cached on the canonical set

## need

A build is minutes, so adding a plugin is not instant and the number of
possible sets is combinatorial. Both are answered by caching on the
canonical key the composer already computes — sorted, version-pinned set,
plus target, plus base firmware version. Popular sets are warm; a set
nobody has built before costs one build and is warm afterwards.

## accepts

- the same canonical set never builds twice
- a request for an unbuilt set is answered with a build, not an error
