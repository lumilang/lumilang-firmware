#!/usr/bin/env bash
# The Samsung remote, end to end, against the reference mock TV.
#
# What this covers, in the order an evening would take it: the panel boots
# with the TV off and says so without rebooting; the TV comes on and is found
# by discovery, not by an address in the code; apps launch over HTTP; the
# keys are behind a pairing the owner grants on the TV, and the panel walks
# through that flow legibly - waiting, counting down, paired; the pairing
# survives a reboot and reconnects without a second prompt; keys go out over
# the channel and volume comes back over UPnP; power off is a two-tap key on
# the channel and the TV going quiet afterwards reads as "switched off"; a
# wake is a magic packet at the TV's address; and the certificate the TV
# showed when it was paired is the only one it may show afterwards.
#
# The TV is reference-implementations/samsung-tv/mock_tv.py, copied into the
# run directory so its certificate can be generated, and regenerated, next
# to it. It binds fixed ports (8001, 8002, 9197, 8080) and so runs on the
# host end of the guest's link rather than being composed in. Point
# SAMSUNG_MOCK at it if the clone is not at /root/ref.
#
#   bash plugin/test/test_samsung_loop.sh
#
# Runs in the esp32-lab pod, takes several minutes, and leaves only the
# composed set behind (panel/sets/esp32c3/samsung - delete its build tree).
#
# What the emulator cannot prove, stated rather than implied:
#   - SLIRP carries no broadcast, so the broadcast copy of the magic packet
#     is sent into nothing. The unicast copy to the TV's last address is what
#     wol_listener.py receives; the format and target are asserted, not
#     whether a sleeping set across a real switch would hear it.
#   - The mock never refuses a pairing (it has no Deny), so the refusal path
#     is exercised only as far as the panel's own timeout and the TV closing
#     the connection; `ms.channel.unauthorized` itself is not on this bench.
#   - The mock drops KEY_POWER on the floor where a real set goes dark. The
#     test stops the mock by hand after the key and asserts the panel reads
#     the silence as "switched off" - the panel's half of the contract.
#   - The mock's certificate is an EC key made here in seconds; a TV's is
#     RSA and its handshake over WiFi takes longer. The pin is a SHA-256 of
#     the DER either way.
# @req PLG-19
# @req PLG-21
set -uo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
MOCK_SRC=${SAMSUNG_MOCK:-/root/ref/samsung-tv/mock_tv.py}
RUN=/tmp/samsung-loop
MOCK=$RUN/mock_tv.py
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
# Poll the widget tree until it names a widget, or not.
wait_tree() {
    local want=$1 secs=${2:-10}
    for _ in $(seq 1 "$secs"); do
        case "$(espsim tree 2>/dev/null)" in *"$want"*) return 0 ;; esac
        sleep 1
    done
    return 1
}
# Poll until a widget is not just in the tree but laid out (a widget on a
# hidden page is listed as 0x0, and a click on it lands nowhere).
wait_vis() {
    local id=$1 secs=${2:-10} line
    for _ in $(seq 1 "$secs"); do
        line=$(espsim tree 2>/dev/null | grep -E "^ *[a-z]+ +$id +@")
        case "$line" in "") ;; *" 0x0 "*) ;; *) return 0 ;; esac
        sleep 1
    done
    return 1
}
# Cycle the page button until a widget of the wanted page is laid out. Two
# taps in the same instant reach LVGL as one, so each tap gets to land.
goto_page() {
    local id=$1
    for _ in 1 2 3; do
        wait_vis "$id" 3 && return 0
        espsim click page >/dev/null 2>&1
    done
    wait_vis "$id" 3
}
prompts() { grep -c "on-screen prompt" "$RUN/mock.log"; }
# Poll the mock's log until a line has appeared $2 times. Keys give the
# panel nothing back and the volume keys get local feedback before the key
# is even sent, so the mock's record is the only place a key can be seen
# to land.
wait_mock() {
    local pat=$1 n=$2 secs=${3:-20}
    for _ in $(seq 1 "$secs"); do
        [ "$(grep -c "$pat" "$RUN/mock.log")" -ge "$n" ] && return 0
        sleep 1
    done
    return 1
}
mock_has() { grep -q "$2" "$RUN/mock.log" && ok "$1" || bad "$1: not in the mock log"; }

# The TV's certificate: self-signed, as on a real set. EC because QEMU
# handshakes an RSA-2048 key in tens of seconds and a P-256 one in two.
make_cert() {
    openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 \
        -keyout "$RUN/mock_key.pem" -out "$RUN/mock_cert.pem" -days 3650 -nodes \
        -subj "/CN=Samsung TV Mock" >/dev/null 2>&1
}

MOCK_PID=""
# start_mock [--no-tls] [--prompt-delay N]: a fresh set, which forgets every
# token it issued, like a TV reset does. Its stderr is the record of what
# the panel actually sent.
start_mock() {
    python3 "$MOCK" --name Fernseher --volume 10 --ip 10.0.2.2 "$@" \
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
    # The mock's threads hold the ports for a moment after the kill.
    for _ in $(seq 1 10); do
        curl -sf -o /dev/null --max-time 1 http://127.0.0.1:8001/api/v2/ || return 0
        sleep 1
    done
}

cleanup() {
    stop_mock
    [ -n "${WOL:-}" ] && kill "$WOL" 2>/dev/null
    espsim ssdp stop >/dev/null 2>&1
    espsim stop >/dev/null 2>&1
}
trap cleanup EXIT

[ -f "$MOCK_SRC" ] || { echo "  FAIL no mock TV at $MOCK_SRC (set SAMSUNG_MOCK)"; exit 1; }
rm -rf "$RUN"; mkdir -p "$RUN"
cp "$MOCK_SRC" "$MOCK"
make_cert || { echo "  FAIL could not make the TV's certificate"; exit 1; }
cd "$ROOT"

echo "== the other ends: SSDP responders and a Wake-on-LAN listener"
# `espsim ssdp` does not exist. It was waveshare-ui/tools/espsim.py's verb;
# PLAB-20 repointed PATH at panel/tools/espsim.py, which never had it, and the
# tree and its ssdpmock fixture were deleted on 2026-09-04. This line has
# therefore been failing since 2026-09-03, and there is no longer a tool to
# repoint it at - restoring it is LAB-11, which is `next`.
espsim ssdp start >/dev/null 2>&1 || { echo "  FAIL ssdp responders (see LAB-11: the mock was deleted)"; exit 1; }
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
lacks "no keys are offered while the TV is off" "$TREE" "k_volup"
WHY=$(espsim text why 2>/dev/null | tail -1)
has "the screen says why it cannot wake" "$WHY" "MAC"
BOOTS=$(espsim logs -n 800 2>/dev/null | grep -c "@@READY")
check "the panel did not reboot while the TV was off" "$BOOTS" "1"

echo "== the TV comes on (an older set: remote channel in the clear)"
start_mock --no-tls && ok "mock TV up on 8001/9197, no 8002" || { bad "mock TV did not start"; exit 1; }
espsim click search >/dev/null 2>&1
NOTE=$(wait_text status "is on" 40)
has "found by discovery and confirmed on 8001" "$NOTE" "Fernseher is on - vol 10"
# The Samsung-specific search target is dead on this firmware (reference
# finding 4); the wildcard is what the guest must have sent.
grep -q "M-SEARCH 'ssdp:all'" "$SIM_PROJECT/.sim/ssdp.log" 2>/dev/null \
    && ok "the guest searched with ssdp:all" \
    || bad "no ssdp:all M-SEARCH reached the responders"
TREE=$(espsim tree 2>/dev/null)
has "unpaired: the key page is a pairing page" "$TREE" " pair "
lacks "unpaired: no keys" "$TREE" "k_volup"
PW=$(espsim text pairwhy 2>/dev/null | tail -1)
has "the screen says what pairing is for" "$PW" "Allow on the TV screen"

echo "== apps need no pairing"
goto_page "app1" && ok "the Apps page shows" || bad "no app keys on the Apps page"
APP1=$(espsim text app1 2>/dev/null | tail -1)
check "installed apps were probed, Netflix first" "$APP1" "Netflix"
TREE=$(espsim tree 2>/dev/null)
lacks "DAZN is not installed on this TV and gets no key" "$TREE" "DAZN"
espsim click app1 >/dev/null 2>&1
NOTE=$(wait_text status "launched" 10)
has "Netflix launched over HTTP" "$NOTE" "Netflix launched"
mock_has "the TV received the launch" "launched Netflix"

echo "== pairing over the plaintext channel"
goto_page "pair" || bad "no pair key"
espsim click pair >/dev/null 2>&1
NOTE=$(wait_text status "allow this panel" 5)
has "the panel says what it is waiting for and how long" "$NOTE" "s left"
NOTE=$(wait_text status "paired with" 15)
has "paired" "$NOTE" "paired with Fernseher"
check "the TV showed exactly one prompt" "$(prompts)" "1"
wait_vis "k_volup" 5 && ok "keys appear once paired" || bad "no keys after pairing"
# The keys page has just replaced the pairing page and the poll that follows
# a pairing redraws it once more; a tap that lands between those two frames
# is lost by LVGL, not by the plugin. Let the screen settle first.
sleep 1
espsim click k_volup >/dev/null 2>&1
wait_mock "Click KEY_VOLUP" 1 15 && ok "the TV received KEY_VOLUP" || bad "no KEY_VOLUP at the TV"
NOTE=$(wait_text status "vol 11" 10)
has "vol + came back over UPnP" "$NOTE" "vol 11"
check "no second prompt for a key on the paired channel" "$(prompts)" "1"
LOGS=$(espsim logs -n 3000 2>/dev/null)
lacks "the token is not in the console output" "$LOGS" "token=1"
lacks "the pairing path is not in the console output" "$LOGS" "samsung.remote.control"

echo "== the same TV, now with its secure channel up"
stop_mock
NOTE=$(wait_text status "stopped answering" 30)
has "loss is noticed within a poll" "$NOTE" "stopped answering"
# Six seconds of prompt: longer than a hello takes, so the panel has to
# work out that it is being asked, not just wait.
start_mock --prompt-delay 6 || bad "mock TV did not start with TLS"
NOTE=$(wait_text status "is on" 30)
has "the TV is back" "$NOTE" "Fernseher is on"
# A new mock forgot the token, so the key puts the prompt up on the TV. The
# panel has to notice it is being asked and say so, then take the new token
# - and because this connection is over :8002, pin the certificate with it.
espsim click k_volup >/dev/null 2>&1
NOTE=$(wait_text status "choose Allow" 15)
has "the panel notices it is being asked" "$NOTE" "the TV is asking again"
wait_mock "Click KEY_VOLUP" 2 60 && ok "a key still lands after the TV re-prompted" \
                                 || bad "KEY_VOLUP did not reach the TV over 8002"
check "the second prompt was for the secure channel" "$(prompts)" "2"
grep -q "\[wss\].*samsung.remote.control" "$RUN/mock.log" \
    && ok "the channel was the secure one" || bad "no wss upgrade in the mock log"
NOTE=$(wait_text status "vol 11" 10)
has "and the volume came back" "$NOTE" "vol 11"
LOGS=$(espsim logs -n 3000 2>/dev/null)
has "the pin was taken on the connection that earned the token" "$LOGS" "certificate pinned"

echo "== reboot: the pairing and the pin survive, no new prompt"
espsim restart >/dev/null 2>&1
espsim wait-boot --timeout 120 >/dev/null 2>&1 || { bad "did not reboot"; exit 1; }
espsim click open_samsung-tv >/dev/null 2>&1
NOTE=$(wait_text status "is on" 40)
has "found again at the remembered address" "$NOTE" "Fernseher is on"
wait_vis "k_volup" 5 && ok "keys are offered straight away: the token was kept" \
                     || bad "no keys after reboot"
espsim click k_voldown >/dev/null 2>&1
wait_mock "Click KEY_VOLDOWN" 1 30 && ok "a key after reboot reached the TV" \
                                   || bad "KEY_VOLDOWN did not reach the TV"
NOTE=$(wait_text status "vol 10" 10)
has "and read back" "$NOTE" "vol 10"
check "reconnected with the stored token: no new prompt" "$(prompts)" "2"

echo "== navigation"
goto_page "k_ok" && ok "the Nav page shows" || bad "no d-pad on the Nav page"
espsim click k_up >/dev/null 2>&1
NOTE=$(wait_text status "UP sent" 10)
has "a navigation key is reported as sent, not as done" "$NOTE" "UP sent"
mock_has "the TV received KEY_UP" "Click KEY_UP"
espsim click k_ok >/dev/null 2>&1
wait_mock "Click KEY_ENTER" 1 10 && ok "the TV received KEY_ENTER" || bad "no KEY_ENTER at the TV"

echo "== power off takes two taps"
goto_page "k_power" || bad "no power key on the Keys page"
espsim click k_power >/dev/null 2>&1
sleep 1
PW=$(espsim text k_power 2>/dev/null | tail -1)
check "the first tap turns the key into a question" "$PW" "Off?"
lacks "nothing was sent on the first tap" "$(grep -c 'Click KEY_POWER' "$RUN/mock.log")" "1"
sleep 5
PW=$(espsim text k_power 2>/dev/null | tail -1)
check "an unanswered question expires" "$PW" "Power"
espsim click k_power >/dev/null 2>&1
sleep 1
espsim click k_power >/dev/null 2>&1
NOTE=$(wait_text status "power key sent" 10)
has "the second tap sends" "$NOTE" "takes a few seconds to go dark"
mock_has "the TV received KEY_POWER" "Click KEY_POWER"
# The mock drops the key where a set goes dark; going dark is played by hand.
stop_mock
NOTE=$(wait_text status "switched off" 30)
has "silence after the power key reads as switched off" "$NOTE" "switched off - Wake brings it back"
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
# host's loopback; the MAC and the format are what identify it. cap_wol
# fires the unicast copy WOL_REPEATS (3) times back to back - a single UDP
# send is what real-hardware testing found unreliable - so the listener
# sees three lines, not one.
check "the magic packet for the TV's MAC reached its address 3 times" \
    "$(grep -c "magic 04:b9:e3:00:00:01 from" "$RUN/wol.log")" "3"
lacks "nothing malformed was sent" "$(cat "$RUN/wol.log")" "MALFORMED"
NOTE=$(espsim text status 2>/dev/null | tail -1)
lacks "the screen does not claim the TV is on" "$NOTE" "is on"

echo "== the TV comes back with a different certificate"
make_cert
start_mock --prompt-delay 1 || bad "mock TV did not restart"
NOTE=$(wait_text status "is on" 30)
has "the TV counts as on once it answers" "$NOTE" "Fernseher is on"
goto_page "k_volup"
espsim click k_volup >/dev/null 2>&1
NOTE=$(wait_text status "certificate changed" 30)
has "a changed certificate is refused and said" "$NOTE" "pair again to trust it"
check "no token went to the impostor: no prompt" "$(prompts)" "2"
wait_vis "pair" 5 && ok "the keys give way to the pairing page" || bad "keys still offered"
PW=$(espsim text pairwhy 2>/dev/null | tail -1)
has "the screen says what changed and what to do" "$PW" "reset or replaced"
espsim click pair >/dev/null 2>&1
NOTE=$(wait_text status "paired with" 40)
has "the owner can pair again on purpose" "$NOTE" "paired with Fernseher"
check "and the TV prompted for it" "$(prompts)" "3"

echo "== a set that once spoke TLS is never asked in the clear"
stop_mock
wait_text status "stopped answering" 30 >/dev/null
start_mock --no-tls --prompt-delay 1 || bad "mock TV did not restart in the clear"
wait_text status "is on" 30 >/dev/null
goto_page "k_volup"
espsim click k_volup >/dev/null 2>&1
NOTE=$(wait_text status "secure channel is not answering" 15)
has "no downgrade: the missing secure channel is reported" "$NOTE" "secure channel"
check "and no key went out in the clear" "$(prompts)" "3"

echo "== leaving"
espsim click home >/dev/null 2>&1
sleep 1
TREE=$(espsim tree 2>/dev/null)
has "the home key returns to the launcher" "$TREE" "open_samsung-tv"
LOGS=$(espsim logs -n 4000 2>/dev/null)
lacks "the token never reached the console" "$LOGS" "token="
BOOTS=$(echo "$LOGS" | grep -c "@@READY")
case "$BOOTS" in
    1|2) ok "no reboot but the one on purpose ($BOOTS boot marker(s) in the log)" ;;
    *)   bad "the panel rebooted on its own: $BOOTS boot markers" ;;
esac

echo
if [ "$fail" -eq 0 ]; then
    echo "samsung loop: $pass checks, 0 failures"
    exit 0
fi
echo "samsung loop: $pass passed, $fail FAILED"
exit 1
