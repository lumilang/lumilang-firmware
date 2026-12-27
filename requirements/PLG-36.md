# PLG-36 — What a plugin keeps is bounded in space, in provenance and in rate

## need

cap_keep bounds how much a plugin may keep and nothing about how often it
writes, and flash endurance is a write-rate problem. A plugin inside its
512-byte allowance that rewrites one key every second erases the hottest
sector of the shipped 24 KB nvs partition in 55.6 days (16.3 days at 71%
occupancy, benchmarks/nvs-wear-esp32.yml). That is a permanent hardware kill,
and an honest tick() loop does it as fast as a hostile plugin, because PLG-1
links plugins into the core.

The same measurements found three more holes: the quota counts bytes while NVS
allocates 32-byte entries (a sixteen-fold amplification); nothing is
reclaimed, so about 26 plugin ids fill the partition and block the panel's own
writes; and a 256-byte value limit leaves a client certificate or key nowhere
sanctioned to live.

## accepts

- a cap_keep write from init(), view(), or a tick() not delivering a job result is refused with a distinct error and writes nothing; a test exercises each of the three
- a write from a permitted call always succeeds and a read returns it whether or not it has reached flash; a value overwritten within the coalescing window reaches flash once, and one ending the window byte-identical to flash not at all
- a key the plugin declares durable reaches flash before the call that wrote it returns, and is charged against the same budget as any other
- the write allowance for one dispatched call does not survive that call: two events each writing the allowance both succeed, and one event writing twice the allowance is refused partway with nothing written by the refused half
- a plugin's keep is bounded in NVS entries, not bytes: a plugin writing 128 one-byte values is refused where the same plugin writing its allowance in entries is not
- a plugin exceeding its flush budget over any trailing hour has its flush deferred rather than its write refused, and the budget is a sliding window: spending it in the last five minutes of one hour leaves nothing for the first five of the next
- a plugin can read, before it is throttled, how much of its space and flush budget remains; the panel reports estimated sector erases since boot per plugin and for the partition, and holds no counter that survives a reboot
- the panel states total, used, reserved and usable entries for the whole nvs partition, and usable never counts the page NVS holds back
- the host fake reports how many flushes and estimated erases a run cost, and a plugin's test asserts against the budget its manifest declares; sonos-remote's first-run setup costs no more flushes than it declares and a warm run costs zero
- the nvs partition is at least 0x14000 bytes in every partition table this project ships, and no app partition moved to make room
- a keep namespace absent from three distinct set identifiers is erased at boot and one absent from two is not; a set naming a plugin as retired erases its keep at the first boot after it arrives
- a plugin whose declared keep schema is newer than the one on flash reads as if nothing were kept; one whose declared schema is older is refused rather than handed data it cannot interpret
- a plugin may keep a value larger than CAP_KEEP_VALUE_MAX only by declaring the entries it needs in its manifest, and a set whose declared keeps exceed a quarter of the target's nvs partition is refused before it is built, naming the target, the partition and the overage
- no partition table declares a filesystem partition and no source in panel/ or plugin/ mounts one; a key beginning with the capability's reserved character is refused from a plugin
- the plugin skill states which of the three stores each kind of thing goes in, which entry points may write, what a plugin does with each refusal, and that shared state is reached by calling the component that owns it

## note

Decided: a write always succeeds into a RAM copy, and only the flush is bounded: coalesced, permitted only inside a dispatched call, and held to a sliding one-hour budget derived from the benchmark (50 flushes an hour per plugin). Sharing is by ownership of a library plugin, not a cap_keep grant; no sharing mechanism is held in reserve. No filesystem is wanted (LittleFS if one ever is). A static check that tick() cannot reach a keep write is conservative, not sound, so it is not an accepts line. The 100,000-cycle endurance is a datasheet family minimum; no board identifies its flash part. When this becomes done it carries a provisional block (phase production; due when a flash part is identified or a plugin needs a client certificate) revisiting plaintext private keys and that figure.

