#!/bin/sh
# reg.sh <repo-root> <render.wasm> <outfile>: every host-side tap/touch/drag harness that takes a render.wasm, output captured.
ROOT=$1; WASM=$2; OUT=$3; : > "$OUT"
cd "$ROOT" || exit 2
for t in $(ls lumilang/examples/*/test_tap*.mjs lumilang/examples/thermostat/test_thermostat.mjs lumilang/examples/room_scene/test_room.mjs lumilang/examples/animations/test_animations.mjs panel/test/test_tap_zone.mjs panel/test/test_hit_shape.mjs panel/test/test_drag_gesture.mjs panel/test/test_scroll_keep.mjs 2>/dev/null); do
  echo "=== $t" >> "$OUT"
  timeout 600 node "$t" "$WASM" >> "$OUT" 2>&1; echo "exit $?" >> "$OUT"
done
grep -c "^ok" "$OUT" | sed 's/^/ok lines: /'; grep -c "FAIL" "$OUT" | sed 's/^/FAIL lines: /'; grep -B1 "^exit [^0]" "$OUT" | head -20
