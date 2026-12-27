# MEA-21 — A row measured before from the same inputs is read from a store every lab shares, and never stands in for other inputs

## need

Labs measure the same base again and again, and every repeat costs CPU that other labs wait for. A row measured once from the same binary, document and environment can be
read back at once in any lab, but only if a stored row can never be served for an input it was not measured with: a
wrong figure that looks measured is worse than the CPU it saves.

## accepts

- `lvbase.py make|compare`, `benchset.py bench|profile|replay|variants` and `pixelbench.py run` look every row up in the store before running it ($BENCH_CACHE_DIR, else /root/.ccache/benchcache); a hit prints `from the cache: <row>: measured <UTC> in <lab>, key <short>` and is returned without running anything
- `--no-cache` measures every row fresh and writes nothing to the store
- every invocation ends with one line naming hits, misses, verified hits, rows measured fresh, stored rows, the hit rate and the CPU-seconds saved from the stored runs' own cost
- a row's key holds the binary's digest, the exact command and environment, the working directory's path length (a worktree at another path of that length shares the row), the shared objects loaded, the host CPU's flags, valgrind's or QEMU's files and the scripts that read its figures
- a row's key also holds the digest of every file the run opened or looked up that the key does not pin (tools/benchcache_reads.c); `python3 tools/test_benchcache.py` shows that changing any input misses; CI's logic job runs it when a pull request changes the cache or a measuring tool
- a build's key holds its exact directory, the tracked tree as `git write-tree` of a temporary index (uncommitted edits included, docs/ and requirements/ left out), its environment, and every untracked, ignored, submodule or outside file it read, those two directories included
- `lvbase.py` names a ref's worktree by that tree, so a commit that changes only docs/ or requirements/ builds at the path of the one before and its build hits; the tests show an edit in each hits with the figures a fresh build gives, and an edit anywhere else, or of a docs file the build reads, misses
- the test shows a one-byte uncommitted edit misses and its revert hits, two commits of one tree share a key, an untracked file nobody reads and a picture the build writes before reading it hit, and an edited compiled-in icon, tracked or not, misses
- a row is stored only when two fresh runs of one key on one site gave identical figures with status ok; failures, wall time and glass are never stored; an entry carries a checksum and is published by link and never rewritten, and a truncated or edited entry reads as a miss
- one hit in 20, and the first hit of an entry measured on another lab kind, image, kernel or CPU, is measured again; a difference turns the tool's cache off, denies the key family and every entry sharing the differing site field, and prints an alarm; `benchcache.py deny FIELD=VALUE` hides entries by any manifest field
- the test removes each guard in turn (the read trace, the tracked tree, the two-run rule, measuring again) and shows a false hit
- the store moves its least recently used entries to a trash it empties after a day, keeping it under 2 GiB
- a `benchset.py profile` of the whole corpus needs `--ready` and refuses a second sweep of the same tracked tree and renderer; a full sweep with function profiles stores the coverage map of its tracked tree
- `benchset.py affected BASE..HEAD` names at most `--limit` (10) documents whose profiled functions the diff's hunks fall in, heaviest first, from BASE's coverage map
- it falls back to the benchmark tier for a header, build input or library change, a change outside every function body and a function no profiled document runs; `python3 tools/test_benchset.py` shows each

## note

Hand-rolled read tracer: the lab image has no strace (checked 2026-11-28), and an LD_PRELOAD logger runs where valgrind
cannot. A row's tracer run is a separate plain run for callgrind rows, whose Ir it would move. A host build enters the
store only when it ran from empty build directories, so an incremental build's stale objects never stand for a key.
