#!/bin/sh
# Each planted slip in $SOURCE (named in $TSV) must turn $CASES red; CC FLAGS OBJECTS MAIN BUILD come from the Makefile. @req HW-111 @req HW-117
work="$BUILD/mut/$LABEL"
mkdir -p "$work"
survivors=0
while IFS='	' read -r name edit; do
    case "$name" in '#'*|'') continue;; esac
    sed "$edit" "$MAIN/$SOURCE" > "$work/$SOURCE"
    if cmp -s "$MAIN/$SOURCE" "$work/$SOURCE"; then echo "$LABEL mutant '$name' changes nothing"; exit 1; fi
    $CC $FLAGS -c "$work/$SOURCE" -o "$work/mutant.o" && $CC -o "$work/backtest" "$work/mutant.o" $OBJECTS -lm || exit 1
    if sh "$CASES" "$work/backtest" >/dev/null 2>&1; then echo "$LABEL mutant '$name' survives"; survivors=1; fi
done < "$TSV"
[ $survivors = 0 ] && echo "$LABEL mutants: all caught"
exit $survivors
