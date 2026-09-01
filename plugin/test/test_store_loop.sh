#!/usr/bin/env bash
# The store loop, end to end, against a store served next to the emulator.
#
# What this covers that nothing else does: the plugin manager's success path.
# The store's origin is compiled in and https, so on the bench there is no
# certificate and no published catalogue - which left the manager assertable
# only in its failure path, where an unreachable store must not crash the
# panel. That is worth knowing and it is not the loop.
#
# So this generates the real store with tools/mkstore.py, serves it on the host
# end of the guest's link, composes a panel against it, and drives the panel
# through fetch -> list -> follow. The thing under test is the generator as
# much as the plugin: a fixture would pass while mkstore's output drifted.
#
#   bash plugin/test/test_store_loop.sh
#
# Runs in the esp32-lab pod, takes a couple of minutes, and leaves nothing
# behind - the store, its images and the composed set are all under /tmp.
set -uo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
SITE=/tmp/store-loop/site
ART=/tmp/store-loop/img
PORT=${STORE_PORT:-8099}
ORIGIN="http://10.0.2.2:${PORT}/q3wnp/"
SET=store-loop
export SIM_PROJECT="$ROOT/panel"

pass=0; fail=0
ok()   { pass=$((pass+1)); printf '  ok   %s\n' "$1"; }
bad()  { fail=$((fail+1)); printf '  FAIL %s\n' "$1"; }
check(){ if [ "$2" = "$3" ]; then ok "$1"; else bad "$1: expected '$3', got '$2'"; fi; }
has()  { case "$2" in *"$3"*) ok "$1" ;; *) bad "$1: '$2' does not contain '$3'" ;; esac; }

cleanup() {
    [ -n "${SRV:-}" ] && kill "$SRV" 2>/dev/null
    espsim stop >/dev/null 2>&1
}
trap cleanup EXIT

echo "== composing the sets the store will offer"
cd "$ROOT"
# Two images, so the catalogue has something to publish and the panel has
# somewhere to move to. The ids come from plugc, which is the same computation
# mkstore uses, so they cannot disagree.
python3 plugin/plugc.py --target esp32c3 build --name loop-home \
        launcher plugin-manager calculator >/dev/null 2>&1 || {
    echo "  FAIL could not compose the home set"; exit 1; }
python3 plugin/plugc.py --target esp32c3 build --name loop-calc \
        calculator >/dev/null 2>&1 || {
    echo "  FAIL could not compose the calculator set"; exit 1; }
# And the Sonos set, because a plugin that only exists in the tree is not a
# plugin anybody can get. This is the third image only so that the catalogue
# has it to offer: following it is a manifest the panel starts tracking, not
# an image it runs here.
python3 plugin/plugc.py --target esp32c3 build --name loop-sonos \
        launcher sonos-remote >/dev/null 2>&1 || {
    echo "  FAIL could not compose the sonos set"; exit 1; }

HOME_ID=$(python3 plugin/plugc.py --target esp32c3 resolve \
          launcher plugin-manager calculator 2>/dev/null | awk '/^set /{print $2}')
CALC_ID=$(python3 plugin/plugc.py --target esp32c3 resolve \
          calculator 2>/dev/null | awk '/^set /{print $2}')
SONOS_ID=$(python3 plugin/plugc.py --target esp32c3 resolve \
          launcher sonos-remote 2>/dev/null | awk '/^set /{print $2}')
echo "   home=$HOME_ID calc=$CALC_ID sonos=$SONOS_ID"

rm -rf /tmp/store-loop; mkdir -p "$ART"
cp "panel/sets/esp32c3/loop-home/build/panel.bin" "$ART/set-$HOME_ID.bin"
cp "panel/sets/esp32c3/loop-calc/build/panel.bin" "$ART/set-$CALC_ID.bin"
cp "panel/sets/esp32c3/loop-sonos/build/panel.bin" "$ART/set-$SONOS_ID.bin"

echo "== generating and serving the store"
python3 tools/mkstore.py "$SITE" --images "$ART" >/dev/null 2>&1 || {
    echo "  FAIL mkstore refused"; exit 1; }
[ -f "$SITE/q3wnp/device.json" ] && ok "device.json written" \
                                 || bad "device.json missing"
# The device catalogue must stay small enough for a panel to hold - the human
# one is an order of magnitude larger and was refused by the first panel to ask.
SZ=$(wc -c < "$SITE/q3wnp/device.json")
[ "$SZ" -lt 2048 ] && ok "device.json is ${SZ}B, under the panel's buffer" \
                   || bad "device.json is ${SZ}B, over the 2048B buffer"
# The device catalogue is the one a panel reads. A set that is only in the
# human catalogue is a set no panel can be told about, so this asks the small
# file by name rather than trusting that both were written from one structure.
grep -q "$SONOS_ID" "$SITE/q3wnp/device.json" \
    && ok "the sonos set is in the device catalogue, not only the human one" \
    || bad "the sonos set is missing from device.json"

python3 tools/storeserve.py "$SITE" "$PORT" >/tmp/store-loop/serve.log 2>&1 &
SRV=$!
sleep 2
curl -sf -o /dev/null "http://127.0.0.1:$PORT/q3wnp/device.json" \
    && ok "store answers locally" || { bad "store did not come up"; exit 1; }

echo "== composing a panel that follows this store"
PANEL_STORE_ORIGIN="$ORIGIN" PLUG_LINK=openeth \
    python3 plugin/plugc.py --target esp32c3 build --name "$SET" \
    launcher plugin-manager calculator >/dev/null 2>&1 || {
    echo "  FAIL could not compose the panel"; exit 1; }

echo "== booting"
espsim restart >/dev/null 2>&1
espsim wait-boot --timeout 120 >/dev/null 2>&1 || { bad "did not boot"; exit 1; }
ok "booted"

echo "== the loop"
espsim click open_plugin-manager >/dev/null 2>&1
# The fetch runs on its own task and tick() picks it up, so the answer arrives
# a moment after the tap rather than during it.
for _ in $(seq 1 20); do
    NOTE=$(espsim text pm_note 2>/dev/null | tail -1)
    case "$NOTE" in *sets*) break ;; esac
    sleep 1
done
has "the catalogue was fetched" "$NOTE" "sets"
has "the panel knows its own set" "$NOTE" "${HOME_ID:0:8}"

grep -q "device.json" /tmp/store-loop/serve.log \
    && ok "the guest actually asked the store" \
    || bad "no request reached the store - a green screen with no fetch is a cache"

TREE=$(espsim tree 2>/dev/null)
has "the published home set is offered" "$TREE" "set_$HOME_ID"
has "the published calculator set is offered" "$TREE" "set_$CALC_ID"
has "the published sonos set is offered" "$TREE" "set_$SONOS_ID"

espsim click "set_$CALC_ID" >/dev/null 2>&1
sleep 2
AFTER=$(espsim text pm_note 2>/dev/null | tail -1)
has "following the chosen set" "$AFTER" "following"
has "following the one that was tapped" "$AFTER" "${CALC_ID:0:8}"

# And the same for the Sonos set, which is the whole point of admitting it:
# a panel in the field can be pointed at it without anybody building anything.
espsim click "set_$SONOS_ID" >/dev/null 2>&1
sleep 2
AFTER=$(espsim text pm_note 2>/dev/null | tail -1)
has "the sonos set can be followed too" "$AFTER" "following"
has "following the sonos set that was tapped" "$AFTER" "${SONOS_ID:0:8}"
curl -sf "http://127.0.0.1:$PORT/q3wnp/sets/$SONOS_ID/firmware.json" \
    | grep -q "sonos-remote@" \
    && ok "the sonos channel names the plugins in the image" \
    || bad "the sonos channel does not name sonos-remote"

# Nothing above should have restarted the board. A store that installs by
# rebooting has grown a second update path, which is the mistake PLG-1 exists
# to avoid.
BOOTS=$(espsim logs -n 600 2>/dev/null | grep -c "@@READY")
check "the panel did not reboot" "$BOOTS" "1"

echo
if [ "$fail" -eq 0 ]; then
    echo "store loop: $pass checks, 0 failures"
    exit 0
fi
echo "store loop: $pass passed, $fail FAILED"
exit 1
