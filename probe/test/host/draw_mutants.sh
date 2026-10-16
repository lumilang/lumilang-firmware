#!/bin/sh
# HW-111: each planted slip in lamp.c's draw code must turn draw_cases.sh red; CC FLAGS OBJECTS MAIN BUILD come from the Makefile.
mkdir -p "$BUILD/mut"
survivors=0
while IFS='	' read -r name edit; do
    case "$name" in '#'*|'') continue;; esac
    sed "$edit" "$MAIN/lamp.c" > "$BUILD/mut/lamp.c"
    if cmp -s "$MAIN/lamp.c" "$BUILD/mut/lamp.c"; then echo "draw mutant '$name' changes nothing"; exit 1; fi
    $CC $FLAGS -c "$BUILD/mut/lamp.c" -o "$BUILD/mut/lamp.o" && $CC -o "$BUILD/mut/backtest" "$BUILD/mut/lamp.o" $OBJECTS -lm || exit 1
    if sh draw_cases.sh "$BUILD/mut/backtest" >/dev/null 2>&1; then echo "draw mutant '$name' survives"; survivors=1; fi
done < draw_mutants.tsv
[ $survivors = 0 ] && echo "draw mutants: all caught"
exit $survivors
