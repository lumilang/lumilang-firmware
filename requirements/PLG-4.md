# PLG-4 — A set that cannot work never becomes an image

## need

Two ways a set can be wrong, and both must fail on the build machine
rather than on a panel. A plugin needing a capability nothing provides,
or needing a version of one that is not in the tree, is refused with both
sides named. A set that does not fit the target board's app slot is
refused with the budget, the size and the overage.

The budget is per target and comes from a file, not from a constant: the
small board's slot is 1.94 MB against the medium board's 3 MB, and a set
that fits one may not fit the other.

## accepts

- a missing capability is refused, naming the plugin and the capability
- a version that does not match is refused, naming what the tree publishes
- a set larger than the target's app slot is refused before it is built and again after it is linked
- partition geometry is an input, not a constant
