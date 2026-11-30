#!/usr/bin/env bash
# The Sonos remote, end to end, against the reference mock and the captures.
#
# What this covers that nothing else does: everything the README in
# OWNER/reference-implementations/sonos says a Sonos does that a
# UPnP renderer does not, exercised in the order a panel meets it. A remote
# that boots into an empty segment, finds a speaker when asked again, drives
# it, follows it into a group, loses it, and is then handed the real captures
# - the 9.6 KB description, the escaped DIDL, the 402 envelope at HTTP 500 -
# and must read them the same way. The thing under test is as much the
# upnp.av library as the plugin, because the captures are where 1.x broke.
#
#   bash plugin/test/test_sonos_loop.sh
#
# Runs in a lab pod with the reference repo at $SONOS_REF (default
# /root/ref/sonos), takes a few minutes, composes the set named `sonos` -
# the one name this lab reuses, because a set's build tree is 230 MB - and
# leaves the mock and the emulator stopped. SONOS_SET_READY=1 skips the
# compose when the set was just built.
set -uo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
REF=${SONOS_REF:-/root/ref/sonos}
RECORDING="$ROOT/plugin/host/fixtures/sonos-remote"
# One DIDL field of the recorded GetPositionInfo reply.
recorded() { sed -n "s/.*&lt;$1&gt;\([^&]*\)&lt;.*/\1/p" "$RECORDING/AVTransport.GetPositionInfo.xml"; }
RECORDED_TITLE=$(recorded dc:title)
RECORDED_ARTIST=$(recorded dc:creator)
[ -n "$RECORDED_TITLE" ] && [ -n "$RECORDED_ARTIST" ] || { echo "  FAIL no title or artist in $RECORDING"; exit 1; }
SET=sonos
LOG=/tmp/sonos-loop
export SIM_PROJECT="$ROOT/panel"

pass=0; fail=0
ok()   { pass=$((pass+1)); printf '  ok   %s\n' "$1"; }
bad()  { fail=$((fail+1)); printf '  FAIL %s\n' "$1"; }
check(){ if [ "$2" = "$3" ]; then ok "$1"; else bad "$1: expected '$3', got '$2'"; fi; }
has()  { case "$2" in *"$3"*) ok "$1" ;; *) bad "$1: '$2' does not contain '$3'" ;; esac; }
lacks(){ case "$2" in *"$3"*) bad "$1: '$2' contains '$3'" ;; *) ok "$1" ;; esac; }

SRV=
stop_server() { [ -n "$SRV" ] && { kill "$SRV" 2>/dev/null; wait "$SRV" 2>/dev/null; }; SRV=; sleep 1; }
cleanup() {
    stop_server
    espsim stop >/dev/null 2>&1
}
trap cleanup EXIT

# Wait until `espsim text <id>` contains a string, up to N seconds.
wait_text() {  # id needle seconds
    local t
    for _ in $(seq 1 "$3"); do
        t=$(espsim text "$1" 2>/dev/null | tail -1)
        case "$t" in *"$2"*) echo "$t"; return 0 ;; esac
        sleep 1
    done
    echo "$t"; return 1
}
boots() { espsim logs -n 2000 2>/dev/null | grep -c "@@READY"; }

[ -f "$REF/mock_sonos.py" ] || { echo "  FAIL no reference at $REF"; exit 1; }
rm -rf "$LOG"; mkdir -p "$LOG"
cd "$ROOT"

if [ "${SONOS_SET_READY:-0}" != "1" ]; then
    echo "== composing the panel"
    # SSDP goes to the host end of the guest's link: the bench has no
    # multicast, so the mock's responder is addressed directly.
    SSDP_TARGET=10.0.2.2:1900 PLUG_LINK=openeth \
        python3 plugin/plugc.py --target esp32c3 build --name "$SET" \
        launcher sonos-remote >"$LOG/build.log" 2>&1 || {
        echo "  FAIL could not compose the panel (see $LOG/build.log)"; exit 1; }
fi

echo "== booting into an empty segment"
espsim restart >/dev/null 2>&1
espsim wait-boot --timeout 120 >/dev/null 2>&1 || { bad "did not boot"; exit 1; }
ok "booted"
TREE=$(espsim tree 2>/dev/null)
has "the launcher offers the remote" "$TREE" "open_sonos-remote"
espsim click open_sonos-remote >/dev/null 2>&1
NOTE=$(wait_text sonos_note "tap to retry" 12)
has "no speaker is said, not hidden" "$NOTE" "no Sonos in 3 rounds"
has "the failure is reported for an operator with no panel" \
    "$(espsim logs -n 400 2>/dev/null)" '@@FAIL {"id":"sonos-remote","what":"no ZonePlayer answered SSDP"'
check "no reboot from an empty segment" "$(boots)" "1"

echo "== the mock arrives, two zones"
python3 "$REF/mock_sonos.py" --ip 10.0.2.2 --ssdp-drop 0 --offline-art \
    --zones Testzimmer:1400,Zweitzimmer:1401 >"$LOG/mock.log" 2>&1 &
SRV=$!
sleep 2
# A mock that could not take port 1400 leaves an *older* one answering, and
# then every panel-side check passes while every check that reads this log
# fails - which reads exactly like a plugin that stopped sending its actions.
# An hour went into that once.
kill -0 "$SRV" 2>/dev/null || { echo "  FAIL the mock did not start:"; \
    sed -n "1,5p" "$LOG/mock.log"; exit 1; }
grep -qi "address already in use" "$LOG/mock.log" && {
    echo "  FAIL something else is already on port 1400"; exit 1; }
espsim click btn_play >/dev/null 2>&1          # any tap is "look again"
ZONE=$(wait_text sonos_title "Testzimmer" 15)
check "the room name comes from GetZoneAttributes, not friendlyName" "$ZONE" "Testzimmer"
TITLE=$(wait_text sonos_track "" 5)
[ -n "$TITLE" ] && [ "$TITLE" != "..." ] && ok "a track title is shown: $TITLE" \
                                          || bad "no track title ('$TITLE')"
ARTIST=$(espsim text sonos_artist 2>/dev/null | tail -1)
has "artist and album on one line" "$ARTIST" " - "
VOL=$(wait_text sonos_vol_txt "23" 5)
check "the volume is read" "$VOL" "23"
ART=$(wait_text sonos_art "baseline JPEG" 8)
has "Spotify art is sniffed as baseline and named, not drawn" "$ART" "baseline JPEG"
PLAY=$(espsim text btn_play 2>/dev/null | tail -1)
has "the play button shows pause while playing" "$PLAY" $''

echo "== driving it"
espsim click btn_play >/dev/null 2>&1
NOTE=$(wait_text sonos_note "Pause: ok" 8)
has "play/pause toggles what the speaker is doing" "$NOTE" "Pause: ok"
grep -q "\[Testzimmer\] Pause" "$LOG/mock.log" && ok "Pause reached the mock" \
                                               || bad "Pause did not reach the mock"
espsim click btn_next >/dev/null 2>&1
NOTE=$(wait_text sonos_note "Next: ok" 8)
has "next is acknowledged" "$NOTE" "Next: ok"
sleep 3
TITLE2=$(espsim text sonos_track 2>/dev/null | tail -1)
[ "$TITLE2" != "$TITLE" ] && ok "the title moved on: $TITLE2" \
                          || bad "the title did not change after Next"
espsim click btn_vol_up >/dev/null 2>&1
VOL=$(wait_text sonos_vol_txt "27" 8)
check "volume up is relative and shows the speaker's answer" "$VOL" "27"
grep -q "SetRelativeVolume" "$LOG/mock.log" && ok "volume went as SetRelativeVolume" \
                                            || bad "no SetRelativeVolume in the mock log"
lacks "volume never went as SetVolume" "$(grep -o '\] SetVolume' "$LOG/mock.log")" "SetVolume"
espsim click btn_prev >/dev/null 2>&1
NOTE=$(wait_text sonos_note "Previous: ok" 8)
has "previous is acknowledged" "$NOTE" "Previous: ok"

echo "== grouped under another zone"
# Zweitzimmer moves two tracks on, then Testzimmer joins its group. What the panel
# shows must be Zweitzimmer's track, from its transport, while the volume is
# still Testzimmer's own.
python3 - <<'PY' >>"$LOG/mock.log" 2>&1
import http.client
def soap(port, svc, action, args):
    body = ('<?xml version="1.0"?><s:Envelope xmlns:s="http://schemas.xmlsoap.org/soap/envelope/">'
            '<s:Body><u:%s xmlns:u="urn:schemas-upnp-org:service:%s:1"><InstanceID>0</InstanceID>%s'
            '</u:%s></s:Body></s:Envelope>' % (action, svc, args, action))
    c = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
    c.request("POST", "/MediaRenderer/%s/Control" % svc, body,
              {"Content-Type": 'text/xml; charset="utf-8"',
               "SOAPACTION": '"urn:schemas-upnp-org:service:%s:1#%s"' % (svc, action)})
    r = c.getresponse(); d = r.read().decode(); c.close(); return d
soap(1401, "AVTransport", "Next", "")
soap(1401, "AVTransport", "Next", "")
print(soap(1400, "AVTransport", "SetAVTransportURI",
           "<CurrentURI>x-rincon:RINCON_MOCK00000000000201400</CurrentURI><CurrentURIMetaData></CurrentURIMetaData>"))
PY
sleep 6
grep -q "\[Zweitzimmer\] GetPositionInfo" "$LOG/mock.log" && ok "the coordinator was asked for the track" \
                                                          || bad "Zweitzimmer was never asked"
TITLE3=$(espsim text sonos_track 2>/dev/null | tail -1)
[ "$TITLE3" != "$TITLE2" ] && ok "the coordinator's track is shown: $TITLE3" \
                           || bad "still showing the member's own track"
check "the volume stayed local" "$(espsim text sonos_vol_txt 2>/dev/null | tail -1)" "27"
espsim click btn_next >/dev/null 2>&1
sleep 3
grep -q "\[Zweitzimmer\] Next" "$LOG/mock.log" && ok "transport commands go to the coordinator" \
                                               || bad "Next did not go to Zweitzimmer"

echo "== the speaker goes away"
stop_server
NOTE=$(wait_text sonos_note "unreachable" 20)
has "unreachable is said with its age" "$NOTE" "showing last known"
[ -n "$(espsim text sonos_track 2>/dev/null | tail -1)" ] && ok "the last track stays on screen" \
                                                           || bad "the screen went blank"
has "the outage is reported" "$(espsim logs -n 400 2>/dev/null)" '"what":"speaker stopped answering"'
check "no reboot through any of that" "$(boots)" "1"

echo "== the captures: a speaker made of fixtures"
# Reboot first, then bring the fixture speaker up: the previous session's
# worker is still polling 10.0.2.2:1400 until the panel restarts, and if the
# server is already there it gets one poll (and one art fetch) from the old
# session before the fresh one opens - which then looks like art being
# fetched twice.
espsim restart >/dev/null 2>&1
espsim wait-boot --timeout 120 >/dev/null 2>&1 || { bad "did not boot again"; exit 1; }
python3 plugin/test/sonos_fixtures.py --ip 10.0.2.2 --mode fixtures \
    >"$LOG/fixtures.log" 2>&1 &
SRV=$!
sleep 1
espsim click open_sonos-remote >/dev/null 2>&1
TITLE=$(wait_text sonos_track "$RECORDED_TITLE" 20)
check "the captured DIDL is read: title" "$TITLE" "$RECORDED_TITLE"
has "the captured DIDL is read: artist" "$(espsim text sonos_artist 2>/dev/null | tail -1)" "$RECORDED_ARTIST"
grep -q "\[get\] /xml/device_description.xml" "$LOG/fixtures.log" \
    && ok "the 9.6 KB description was fetched" || bad "no description fetched"
grep -q "GetZoneAttributes -> capture" "$LOG/fixtures.log" \
    && ok "the room was asked for" || bad "GetZoneAttributes never sent"
check "the captured volume" "$(wait_text sonos_vol_txt "23" 5)" "23"
ART=$(wait_text sonos_art "progressive JPEG" 10)
has "progressive art is named as undecodable, not drawn" "$ART" "progressive JPEG, no decoder"
GETS=$(grep -c "\[get\] /art.jpg" "$LOG/fixtures.log")
check "art was fetched once, not every poll" "$GETS" "1"
espsim click btn_play >/dev/null 2>&1
NOTE=$(wait_text sonos_note "refused" 8)
has "the captured 402 fault is named" "$NOTE" "invalid argument (UPnP 402)"
has "the fault is reported structured" "$(espsim logs -n 400 2>/dev/null)" '"what":"action refused by the speaker","change":"Pause","code":402'
check "the title survived the fault" "$(espsim text sonos_track 2>/dev/null | tail -1)" "$RECORDED_TITLE"

echo "== every answer a fault"
stop_server
python3 plugin/test/sonos_fixtures.py --ip 10.0.2.2 --mode fault \
    >"$LOG/fault.log" 2>&1 &
SRV=$!
NOTE=$(wait_text sonos_note "position refused" 12)
has "a polling fault is said" "$NOTE" "position refused (UPnP 402)"
check "the last good title stays" "$(espsim text sonos_track 2>/dev/null | tail -1)" "$RECORDED_TITLE"
check "no reboot from a speaker that refuses everything" "$(boots)" "1"

echo
if [ "$fail" -eq 0 ]; then
    echo "sonos loop: $pass checks, 0 failures"
    exit 0
fi
echo "sonos loop: $pass passed, $fail FAILED"
exit 1
