#!/usr/bin/env bash
# The Samsung remote, end to end, against the reference mock TV.
#
# What this covers: every path the plugin has, in the order a real evening
# would take them. The panel boots with the TV off and has to say so without
# rebooting; the TV comes on and is found by discovery, not by an address in
# the code; volume, mute and an app launch go out as HTTP and come back as
# read-back state; the TV goes away mid-session and the screen stops claiming
# it is on; a wake is a magic packet that arrives well-formed at the TV's
# address, and the screen counts the TV as on only once it answers again.
#
# The TV is reference-implementations/samsung-tv/mock_tv.py, which binds fixed
# ports (8001, 9197, 8080) and so runs here on the host end of the guest's
# link rather than being composed in. Point SAMSUNG_MOCK at it if the clone is
# not at /root/ref.
#
#   bash plugin/test/test_samsung_loop.sh
#
# Runs in the esp32-lab pod, takes a few minutes, and leaves only the composed
# set behind (panel/sets/esp32c3/samsung - delete its build tree when done).
#
# What the emulator cannot prove, stated rather than implied: SLIRP carries no
# broadcast, so the broadcast copy of the magic packet is sent into nothing.
# The unicast copy to the TV's last address is what wol_listener.py receives,
# and it is the packet's format and target that get asserted, not whether a
# sleeping television across a real switch would hear it.
# @req PLG-19
set -uo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
MOCK=${SAMSUNG_MOCK:-/root/ref/samsung-tv/mock_tv.py}
RUN=/tmp/samsung-loop
SET=samsung
export SIM_PROJECT="$ROOT/panel"

pass=0; fail=0
ok()   { pass=$((pass+1)); printf '  ok   %s\n' "$1"; }
bad()  { fail=$((fail+1)); printf '  FAIL %s\n' "$1"; }
check(){ if [ "$2" = "$3" ]; then ok "$1"; else bad "$1: expected '$3', got '$2'"; fi; }
has()  { case "$2" in *"$3"*) ok "$1" ;; *) bad "$1: '$2' does not contain '$3'" ;; esac; }
lacks(){ case "$2" in *"$3"*) bad "$1: '$2' contains '$3'" ;; *) ok "$1" ;; esac; }

# Poll a widget's text until it contains a phrase, or give up after $3 seconds.
wait_text() {
    local id=$1 want=$2 secs=${3:-20} got=""
    for _ in $(seq 1 "$secs"); do
        got=$(espsim text "$id" 2>/dev/null | tail -1)
        case "$got" in *"$want"*) echo "$got"; return 0 ;; esac
        sleep 1
    done
    echo "$got"; return 1
}

MOCK_PID=""
start_mock() {
    # --no-tls: this plugin never opens 8002, and the mock would otherwise
    # want a certificate beside it. Its stderr is the record of what the
    # panel actually sent.
    python3 "$MOCK" --name Fernseher --volume 10 --ip 10.0.2.2 --no-tls \
        >"$RUN/mock.out" 2>>"$RUN/mock.log" &
    MOCK_PID=$!
    for _ in $(seq 1 10); do
        curl -sf -o /dev/null http://127.0.0.1:8001/api/v2/ && return 0
        sleep 1
    done
    return 1
}
stop_mock() {
    [ -n "$MOCK_PID" ] && kill "$MOCK_PID" 2>/dev/null && wait "$MOCK_PID" 2>/dev/null
    MOCK_PID=""
}

cleanup() {
    stop_mock
    [ -n "${WOL:-}" ] && kill "$WOL" 2>/dev/null
    espsim ssdp stop >/dev/null 2>&1
    espsim stop >/dev/null 2>&1
}
trap cleanup EXIT

[ -f "$MOCK" ] || { echo "  FAIL no mock TV at $MOCK (set SAMSUNG_MOCK)"; exit 1; }
rm -rf "$RUN"; mkdir -p "$RUN"
cd "$ROOT"

echo "== the other ends: SSDP responders and a Wake-on-LAN listener"
espsim ssdp start >/dev/null 2>&1 || { echo "  FAIL ssdp responders"; exit 1; }
python3 plugin/test/wol_listener.py 9 >"$RUN/wol.log" 2>&1 &
WOL=$!
sleep 1
kill -0 "$WOL" 2>/dev/null && ok "wake-on-lan listener on udp/9" \
                            || { bad "listener did not start"; exit 1; }

echo "== composing"
SSDP_TARGET=10.0.2.2:1900 PLUG_LINK=openeth \
    python3 plugin/plugc.py --target esp32c3 build --name "$SET" \
    launcher samsung-tv >"$RUN/build.log" 2>&1 || {
    echo "  FAIL could not compose the set (see $RUN/build.log)"; exit 1; }
ok "composed launcher + samsung-tv"

echo "== booting with the TV off"
espsim restart >/dev/null 2>&1
espsim wait-boot --timeout 120 >/dev/null 2>&1 || { bad "did not boot"; exit 1; }
ok "booted"
TREE=$(espsim tree 2>/dev/null)
has "the launcher offers the Samsung app" "$TREE" "open_samsung-tv"
espsim click open_samsung-tv >/dev/null 2>&1

# Discovery answers (the responders are up) but nothing is on 8001, so every
# candidate is rejected. The screen has to say that, and offer no wake: it
# has never met the TV, so it has no MAC to send to.
NOTE=$(wait_text status "no Samsung TV found" 40)
has "an absent TV is a note, not a crash" "$NOTE" "no Samsung TV found"
TREE=$(espsim tree 2>/dev/null)
has "search is offered" "$TREE" "search"
lacks "wake is not offered without a MAC" "$TREE" " wake "
WHY=$(espsim text why 2>/dev/null | tail -1)
has "the screen says why it cannot wake" "$WHY" "MAC"
BOOTS=$(espsim logs -n 800 2>/dev/null | grep -c "@@READY")
check "the panel did not reboot while the TV was off" "$BOOTS" "1"

echo "== the TV comes on"
start_mock && ok "mock TV up on 8001/9197" || { bad "mock TV did not start"; exit 1; }
espsim click search >/dev/null 2>&1
NOTE=$(wait_text status "is on" 40)
has "found by discovery and confirmed on 8001" "$NOTE" "Fernseher is on"
# The Samsung-specific search target is dead on this firmware (reference
# finding 4); the wildcard is what the guest must have sent.
grep -q "M-SEARCH 'ssdp:all'" "$SIM_PROJECT/.sim/ssdp.log" 2>/dev/null \
    && ok "the guest searched with ssdp:all" \
    || bad "no ssdp:all M-SEARCH reached the responders"
VOL=$(wait_text vol "vol 10" 10)
check "volume read back over UPnP" "$VOL" "vol 10"
APP1=$(espsim text app1 2>/dev/null | tail -1)
check "installed apps were probed, Netflix first" "$APP1" "Netflix"
TREE=$(espsim tree 2>/dev/null)
lacks "DAZN is not installed on this TV and gets no key" "$TREE" "DAZN"

echo "== volume, mute, launch"
espsim click volup >/dev/null 2>&1
VOL=$(wait_text vol "vol 11" 10)
check "vol + went out as SetVolume and came back" "$VOL" "vol 11"
grep -q "SetVolume.*'11'" "$RUN/mock.log" \
    && ok "the TV received SetVolume 11" \
    || bad "no SetVolume 11 in the mock log"
espsim click voldown >/dev/null 2>&1
VOL=$(wait_text vol "vol 10" 10)
check "vol - back to 10" "$VOL" "vol 10"
espsim click mute >/dev/null 2>&1
VOL=$(wait_text vol "muted" 10)
has "mute read back" "$VOL" "muted (10)"
espsim click mute >/dev/null 2>&1
VOL=$(wait_text vol "vol 10" 10)
check "unmute read back" "$VOL" "vol 10"
espsim click app1 >/dev/null 2>&1
NOTE=$(wait_text status "launched" 10)
has "Netflix launched" "$NOTE" "Netflix launched"
grep -q "launched Netflix" "$RUN/mock.log" \
    && ok "the TV received the launch" \
    || bad "no launch in the mock log"

echo "== the TV goes away"
stop_mock
NOTE=$(wait_text status "stopped answering" 30)
has "loss is noticed within a poll" "$NOTE" "stopped answering"
VOL=$(espsim text vol 2>/dev/null | tail -1)
check "the header no longer shows a live level" "$VOL" ""
WHY=$(espsim text why 2>/dev/null | tail -1)
has "the last volume is shown with its age, not as live" "$WHY" "ago, at volume 10"
TREE=$(espsim tree 2>/dev/null)
has "wake is offered now that the MAC is known" "$TREE" " wake "

echo "== waking"
espsim click wake >/dev/null 2>&1
NOTE=$(wait_text status "magic packet sent" 10)
has "a wake is reported as sent, not as on" "$NOTE" "waiting for the TV"
sleep 2
# SLIRP rewrites the guest's source address, so the packet arrives from the
# host's loopback; the MAC and the format are what identify it.
grep -q "magic 04:b9:e3:00:00:01 from" "$RUN/wol.log" \
    && ok "a well-formed magic packet for the TV's MAC reached its address" \
    || bad "no magic packet at the listener: $(cat "$RUN/wol.log")"
lacks "nothing malformed was sent" "$(cat "$RUN/wol.log")" "MALFORMED"
NOTE=$(espsim text status 2>/dev/null | tail -1)
lacks "the screen does not claim the TV is on" "$NOTE" "is on"
start_mock >/dev/null || bad "mock TV did not restart"
NOTE=$(wait_text status "is on" 20)
has "the TV counts as on once it answers" "$NOTE" "Fernseher is on"

echo "== leaving"
espsim click home >/dev/null 2>&1
sleep 1
TREE=$(espsim tree 2>/dev/null)
has "the home key returns to the launcher" "$TREE" "open_samsung-tv"
BOOTS=$(espsim logs -n 2000 2>/dev/null | grep -c "@@READY")
check "the panel never rebooted" "$BOOTS" "1"

echo
if [ "$fail" -eq 0 ]; then
    echo "samsung loop: $pass checks, 0 failures"
    exit 0
fi
echo "samsung loop: $pass passed, $fail FAILED"
exit 1
