# PLG-7 — A 4 MB partition table for the small board

## need

panel/partitions.csv declares 7.04 MB and therefore does not fit the
classic ESP32 with 4 MB of flash at all. On 4 MB the two app slots come
out at 0x1F0000 each with no room for a storage partition, which puts the
whole plugin budget at roughly half a megabyte above the current 1.49 MB
application. The composer already carries that geometry; the panel does
not yet have a table to match it.

## accepts

- panel builds for a 4 MB part with two app slots and rollback intact
- the composer's budget for that target matches the table that ships

## note

Retired rather than amended, because the first accepts line is the part
that changed and it is not cosmetic: this asked for two app slots with
rollback intact, and PLG-27 deliberately trades rollback for a recovery
image that can itself be updated. Editing the line in place would have
quietly changed what this promised. The half-megabyte figure was also
optimistic - measured, the budget is 448,608 bytes, because the base
application is 1,583,008 and not the 1,496,416 targets.json carried.
