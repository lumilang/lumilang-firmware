#!/usr/bin/env bash
# The Samsung remote as something a panel can get: the store loop, with the
# `remote` set on offer and a panel that follows it.
#
# plugin/test/test_store_loop.sh proves the loop itself - fetch, list,
# follow - with two sets that exist for the purpose. This is the same loop
# with the set a person would actually want, and it is here because "a
# plugin that builds" and "a plugin a panel can get" are different claims
# (PLG-1: no dynamic loading, so downloadable means a composed image down
# the OTA path, with the set identifier in the app version string). What
# it adds to the store loop: the remote set resolves and is published, the
# device catalogue still fits the panel's 2 KB buffer with it in, its
# channel names the plugin at the version in the tree, and a panel running
# the home set sees it and follows it. Nothing here is a second delivery
# mechanism; it is the one that already existed, exercised with this set.
#
#   bash plugin/test/test_samsung_store.sh
#
# Runs in the esp32-lab pod, takes a few minutes, composes two sets
# (panel/sets/esp32c3/loop-home and panel/sets/esp32c3/remote - delete the
# build trees when done) and leaves the store under /tmp.
# @req PLG-19
# @req PLG-1
set -uo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
SITE=/tmp/samsung-store/site
ART=/tmp/samsung-store/img
PORT=${STORE_PORT:-8098}
ORIGIN="http://10.0.2.2:${PORT}/q3wnp/"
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
cd "$ROOT"

echo "== the set is in the store's admission list and resolves"
python3 - <<'PY' && ok "store.json lists samsung-tv and the remote set" \
                   || bad "store.json does not admit the plugin or its set"
import json
s = json.load(open("plugin/store/store.json"))
assert "samsung-tv" in s["listed"]
r = [x for x in s["sets"] if x["name"] == "remote"]
assert r and "samsung-tv" in r[0]["plugins"] and "plugin-manager" in r[0]["plugins"]
PY
REMOTE_ID=$(python3 plugin/plugc.py --target esp32c3 resolve \
            launcher plugin-manager samsung-tv 2>/dev/null | awk '/^version /{sub(/.*\+/, "", $2); print $2}')
HOME_ID=$(python3 plugin/plugc.py --target esp32c3 resolve \
          launcher plugin-manager calculator 2>/dev/null | awk '/^version /{sub(/.*\+/, "", $2); print $2}')
[ -n "$REMOTE_ID" ] && ok "the remote set resolves to $REMOTE_ID" || { bad "the remote set does not resolve"; exit 1; }
echo "   home=$HOME_ID remote=$REMOTE_ID"

echo "== composing the two images the store will publish"
# The home set is what the panel boots; it is also published, so the panel
# can see which set it is running. The remote set is the one it follows.
# The store origin is compiled in, so the home image is built pointing at
# the store served below. Order matters: plugc points panel/build at the
# last set it built, and the emulator boots whatever panel/build is - so
# the remote is composed first and home last.
PANEL_STORE_ORIGIN="$ORIGIN" \
    python3 plugin/plugc.py --target esp32c3 build --name remote \
    launcher plugin-manager samsung-tv >/dev/null 2>&1 || {
    echo "  FAIL could not compose the remote set"; exit 1; }
PANEL_STORE_ORIGIN="$ORIGIN" PLUG_LINK=openeth \
    python3 plugin/plugc.py --target esp32c3 build --name loop-home \
    launcher plugin-manager calculator >/dev/null 2>&1 || {
    echo "  FAIL could not compose the home set"; exit 1; }
ok "composed home and remote"
rm -rf /tmp/samsung-store; mkdir -p "$ART"
cp panel/sets/esp32c3/loop-home/build/panel.bin "$ART/set-$HOME_ID.bin"
cp panel/sets/esp32c3/remote/build/panel.bin "$ART/set-$REMOTE_ID.bin"
REMOTE_BYTES=$(wc -c < "$ART/set-$REMOTE_ID.bin")

echo "== generating the store"
python3 tools/mkstore.py "$SITE" --images "$ART" >/dev/null 2>&1 || {
    echo "  FAIL mkstore refused"; exit 1; }
SZ=$(wc -c < "$SITE/q3wnp/device.json")
[ "$SZ" -lt 2048 ] && ok "device.json is ${SZ}B with the remote set in, under the 2048B buffer" \
                   || bad "device.json is ${SZ}B: the remote set pushed it over the panel's 2048B buffer"
python3 - "$SITE/q3wnp" "$REMOTE_ID" "$REMOTE_BYTES" <<'PY' && ok "the catalogues offer the remote set as published, and its channel names the plugin" \
                                                    || bad "the generated store does not offer the remote set as expected"
import json, sys
d, sid, size = sys.argv[1], sys.argv[2], int(sys.argv[3])
dev = json.load(open(f"{d}/device.json"))
row = [s for s in dev["sets"] if s["id"] == sid]
assert row and row[0]["state"] == "published" and row[0]["name"] == "remote", row
cat = json.load(open(f"{d}/catalogue.json"))
full = [s for s in cat["sets"] if s.get("set_id") == sid][0]
assert full["state"] == "published" and full["image"]["bytes"] == size
assert full["budget"]["fits"] in (True, None), full["budget"]
assert any(p.startswith("samsung-tv@") for p in full["resolved"]["plugins"])
assert "websocket@" in " ".join(full["resolved"]["capabilities"])
assert "wol@" in " ".join(full["resolved"]["capabilities"])
ch = json.load(open(f"{d}/sets/{sid}/firmware.json"))
assert ch["app"] == "panel" and ch["set"] == sid and ch["version"].endswith("+" + sid)
assert any(p.startswith("samsung-tv@") for p in ch["plugins"])
# BIZ-9: the plugin's catalogue row carries what it was tested against.
pl = [p for p in cat["plugins"] if p["id"] == "samsung-tv"][0]
assert pl["state"] == "listed", pl
prov = pl["provenance"]
assert "plugin/test/test_samsung_loop.sh" in prov["tested_against"]
assert prov.get("conformance"), "no conformance result recorded"
PY

python3 tools/storeserve.py "$SITE" "$PORT" >/tmp/samsung-store/serve.log 2>&1 &
SRV=$!
sleep 2
curl -sf -o /dev/null "http://127.0.0.1:$PORT/q3wnp/device.json" \
    && ok "store answers locally" || { bad "store did not come up"; exit 1; }

echo "== a panel on the home set follows the remote"
# panel/build points at the home set (it was built last).
espsim restart >/dev/null 2>&1
espsim wait-boot --timeout 120 >/dev/null 2>&1 || { bad "did not boot"; exit 1; }
ok "booted the home set"
espsim click open_plugin-manager >/dev/null 2>&1
for _ in $(seq 1 20); do
    NOTE=$(espsim text pm_note 2>/dev/null | tail -1)
    case "$NOTE" in *sets*) break ;; esac
    sleep 1
done
has "the catalogue was fetched" "$NOTE" "sets"
grep -q "device.json" /tmp/samsung-store/serve.log \
    && ok "the guest actually asked the store" || bad "no request reached the store"
TREE=$(espsim tree 2>/dev/null)
has "the remote set is offered on the glass" "$TREE" "set_$REMOTE_ID"
espsim click "set_$REMOTE_ID" >/dev/null 2>&1
sleep 2
AFTER=$(espsim text pm_note 2>/dev/null | tail -1)
has "following the remote set" "$AFTER" "following"
has "the one that was tapped" "$AFTER" "${REMOTE_ID:0:8}"
# From here the image arrives down the OTA path the panel already has; the
# store loop test says why nothing more is asserted about that here.
BOOTS=$(espsim logs -n 600 2>/dev/null | grep -c "@@READY")
check "the panel did not reboot: following is not a second update path" "$BOOTS" "1"

echo
if [ "$fail" -eq 0 ]; then
    echo "samsung store: $pass checks, 0 failures"
    exit 0
fi
echo "samsung store: $pass passed, $fail FAILED"
exit 1
