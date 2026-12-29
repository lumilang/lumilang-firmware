# DEV-26 — A board that can protect its key from a flash dump does

## need

DIY boards ship without secure boot or flash encryption, so a flash dump yields the key. Chips with eFuse-held keys could encrypt NVS, but the burn is irreversible, so it is parked until the maintainer decides it (concept T3).

## accepts

- on a board with the feature, a dumped NVS partition yields no key (glass)
- a build for a chip without the feature does not claim it (host test)

## note

Does not defend a reflashed image: there is no secure boot. SEC-1's second accept stays unmet and is named so.
