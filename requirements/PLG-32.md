# PLG-32 — A plugin author needs to know the plugin API and nothing else

## need

The plugin API is the product, for the only person who ever sees it, and it is the sum of what was needed at the time. Five plugins own a worker task and each hand-rolls the same four things: a worker, a way to be woken early, a lock around a snapshot, and a dirty flag `tick()` reads. sonos-remote and samsung-tv differ only in which semaphore their author reached for, which is why one could not run on a host until now.

It is not only concurrency. `cap_https_get()` hands the caller a buffer-sizing problem, so every caller writes the same guess-and-retry dance, and a failure arrives as an `esp_err_t` that tells the author nothing about what to do instead. A plugin author should write a good plugin knowing this API and nothing else: no scheduler, allocator or transport. Where that fights PLG-2, the capability absorbs the awkwardness.

## accepts

- no plugin names a concurrency primitive - no task, semaphore, critical section or queue - and a manifest declaring one fails a test
- one call shape per kind of work, documented in one place, so a capability an author has not used reads like the ones they have
- a refusal names the fix and not only the failure
- fetching a document and putting it on screen is a handful of lines

## note

PLG-31 is the first and largest instance of this - the runtime taking
ownership of concurrency so that a plugin has somewhere else to go - and
the boundary check in the first `accepts` line can only be turned on once
it lands. This requirement outlives that fix: the standard is what the
next capability is held to.
