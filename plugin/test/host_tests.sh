#!/usr/bin/env bash
# The plugin tree's host tests, in one command and a few seconds.
#
# Each is a C file next to this one that compiles the half of a plugin or
# capability that has no socket in it, with cc, and asks it questions. This
# file holds each build line and fails on the first test that fails.
#
#   bash plugin/test/host_tests.sh      # everything
#   bash plugin/test/host_tests.sh cc   # only what needs cc alone (CI's logic job, pre-push)
#
# cJSON and lwjson are fetched at their pins (tools/fetchdep.py); CJSON_DIR
# overrides cJSON's. The libcurl wire tests and the WASM tests are `all` only.
#
# test_wasm_bundle.py needs wasi-sdk: set WASI_SDK to an unpacked release (a
# lab has it mounted at /opt/wasi-sdk/sdk).
#
# ASan+UBSan are on by default (PLG-91): a wrong-sized buffer or an
# out-of-bounds write here crashes loud, in seconds, instead of shipping
# quiet until a real device (or a fuzzer) finds it later. HOST_SANITIZE=0
# turns them off - only for chasing a sanitizer-only false positive, never
# to make a real failure go away.
# @req PLG-19
# @req PLG-21
# @req PLG-28
# @req PLG-45
# @req PLG-48
# @req PLG-49
# @req PLG-50
# @req PLG-54
# @req PLG-59
# @req PLG-91
set -euo pipefail
# @req NET-5
cd "$(dirname "${BASH_SOURCE[0]}")"
MODE=${1:-all}
case "$MODE" in all|cc) ;; *) echo "usage: host_tests.sh [all|cc]" >&2; exit 2 ;; esac
OUT=$(mktemp -d)
trap 'rm -rf "$OUT"' EXIT
SAN=""
if [ "${HOST_SANITIZE:-1}" != "0" ]; then
    SAN="-fsanitize=address,undefined -fno-omit-frame-pointer"
    # One known, permanent, intentional allocation is suppressed by name
    # (LSan's own mechanism) rather than left to read as a leak on every
    # run that reaches it - see ../host/lsan-suppressions.txt for which
    # one and why. Harmless to export even for a test this file does not
    # itself reach: a suppression with nothing to match is a no-op.
    export LSAN_OPTIONS="suppressions=$(pwd)/../host/lsan-suppressions.txt"
fi
CC="${CC:-cc} -Wall -Wextra -Werror $SAN"

run() {
    echo "== $1"
    "$OUT/$1"
}

$CC -o "$OUT/test_net_scan" test_net_scan.c ../plugins/net-scan/net_scan_scope.c \
    -I../plugins/net-scan/include
run test_net_scan

$CC -o "$OUT/test_sonos_parse" test_sonos_parse.c ../plugins/sonos-remote/sonos_parse.c \
    ../plugins/upnp-av/upnp_av_text.c \
    -I../plugins/sonos-remote -I../plugins/upnp-av -I../plugins/upnp-av/include -Ihost
run test_sonos_parse

$CC -o "$OUT/test_wol_frame" test_wol_frame.c ../caps/cap_wol/wol_frame.c -I../caps/cap_wol
run test_wol_frame

$CC -o "$OUT/test_ws_wire" test_ws_wire.c ../caps/cap_ws/ws_wire.c -I../caps/cap_ws
run test_ws_wire

# @req PLG-58: cap_https.c's whole-buffer body read against esp_http_client's read sequences (#3327), then against
# copies with one check broken each, which must fail it.
$CC -o "$OUT/test_cap_https_whole_body" test_cap_https_whole_body.c ../caps/cap_https/whole_body.c \
    -I../caps/cap_https -I../host/shim
run test_cap_https_whole_body
mutate_whole_body() {   # mutate_whole_body <what> <sed script>
    sed "$2" ../caps/cap_https/whole_body.c > "$OUT/whole_body_mutant.c"
    if cmp -s "$OUT/whole_body_mutant.c" ../caps/cap_https/whole_body.c; then echo "mutation '$1' changed nothing"; exit 1; fi
    if $CC -o "$OUT/test_whole_body_mutant" test_cap_https_whole_body.c "$OUT/whole_body_mutant.c" \
            -I../caps/cap_https -I../host/shim 2>/dev/null && "$OUT/test_whole_body_mutant" >/dev/null 2>&1; then
        echo "mutation '$1' still passes test_cap_https_whole_body"; exit 1
    fi
    echo "   test_cap_https_whole_body fails when: $1"
}
mutate_whole_body "a full buffer ends the read" 's/: source->read(source->client, \&past, 1);/: 0;/'
mutate_whole_body "an unfinished framing reads as whole" 's/if (got < 0 || !source->complete(source->client)) {/if (got < 0) {/'

# cap_wol_wasm.h's one import entry, against the fake `wol` a plugin under
# development actually meets: the "mac_hex|ip" argument parses into the same
# bytes cap_wol_wake() would get directly, and a malformed call is refused
# before it is ever reached.
$CC -o "$OUT/test_cap_wol_wasm" test_cap_wol_wasm.c \
    ../host/fakes/fake_cap_wol.c ../host/fakes/fake_reset.c \
    -I../caps/cap_wol/include -I../caps/cap_wasm/include \
    -I../host/shim -I../host/fakes
run test_cap_wol_wasm

# The `reading` capability: the key table over the panel's readings, and its one wasm verb. @req PLG-184
$CC -o "$OUT/test_cap_reading" test_cap_reading.c ../caps/cap_reading/cap_reading.c ../../panel/components/reading/reading.c \
    -I../../panel/components/reading/include \
    -I../caps/cap_reading/include -I../caps/cap_wasm/include -I../host/shim
run test_cap_reading

# The `keep` capability has two implementations that have to agree - NVS on
# the device, a table in memory here - and this pins the four rules both
# follow. It links the fake, because the fake is what a plugin under
# development actually meets.
$CC -o "$OUT/test_cap_keep" test_cap_keep.c ../host/fakes/fake_cap_keep.c \
    ../host/fakes/fake_reset.c \
    -I../caps/cap_keep/include -I../host/shim -I../host/fakes
run test_cap_keep

# real_cap_keep.c: a real file per key under a sandboxed directory, in place
# of NVS. Its own properties test_cap_keep.c cannot check against the fake -
# a key is a path component here, so a traversal in one has to be refused,
# and the quota arithmetic has to land on the same byte the fake and NVS
# tiers do.
$CC -o "$OUT/test_cap_keep_real" test_cap_keep_real.c \
    ../host/real/real_cap_keep.c \
    -I../caps/cap_keep/include -I../host/shim
run test_cap_keep_real

# @req PLG-62: cap_keep_wasm.h's own six host functions, called directly
# against the same fake - the select/read split and the negated esp_err_t
# codes a module reaches `keep` through, not merely that the header compiles.
$CC -o "$OUT/test_cap_keep_wasm" test_cap_keep_wasm.c \
    ../host/fakes/fake_cap_keep.c ../host/fakes/fake_reset.c \
    -I../caps/cap_keep/include -I../caps/cap_wasm/include \
    -I../host/shim -I../host/fakes -DCAP_KEEP_ID='"test-plugin"'
run test_cap_keep_wasm

# SEC-10: the identity capability, the real cap_ident.c over an in-memory key store.
$CC -o "$OUT/test_cap_ident" test_cap_ident.c ../caps/cap_ident/cap_ident.c ../host/fakes/fake_cap_ident.c \
    ../host/fakes/fake_cap_time.c ../caps/cap_time/cap_time.c ../host/fakes/fake_cap_tcp.c ../host/fakes/fake_reset.c \
    ../../panel/components/hex_text/hex_text.c -I../../panel/components/hex_text/include \
    -I../caps/cap_ident/include -I../caps/cap_ident -I../caps/cap_time/include -I../caps/cap_tcp/include \
    -I../host/shim -I../host/fakes
run test_cap_ident

# The i2c and uart capabilities, their real logic over a mock bus and a loopback port. @req PLG-104 @req PLG-105
$CC -o "$OUT/test_cap_i2c" test_cap_i2c.c ../caps/cap_i2c/cap_i2c.c ../host/fakes/fake_cap_i2c.c \
    -I../caps/cap_i2c/include -I../host/fakes -I../host/shim
run test_cap_i2c
$CC -o "$OUT/test_cap_uart" test_cap_uart.c ../caps/cap_uart/cap_uart.c ../host/fakes/fake_cap_uart.c \
    -I../caps/cap_uart/include -I../caps/cap_wasm/include -I../host/fakes -I../host/shim
run test_cap_uart

# The ble capability's scan, table, cursor and advertisement parser over a mock radio. @req PLG-109
$CC -o "$OUT/test_cap_ble" test_cap_ble.c ../caps/cap_ble/cap_ble.c ../host/fakes/fake_cap_ble.c \
    -I../caps/cap_ble/include -I../host/fakes -I../host/shim
run test_cap_ble

# @req NET-8: the neighbours capability's sweep over a mock network (a case a process, since its state is the image's),
# then against copies of the source with one gate broken each, which must fail it. A copy that does not compile fails the
# run: a break that cannot build proves nothing.
NEIGHBOURS_SOURCES="test_cap_neighbours.c ../host/fakes/fake_cap_neighbours.c ../host/core/host_console.c"
NEIGHBOURS_INCLUDES="-I../caps/cap_neighbours/include -I../caps/cap_neighbours -I../host/fakes -I../host/shim"
$CC -o "$OUT/test_cap_neighbours" $NEIGHBOURS_SOURCES ../caps/cap_neighbours/cap_neighbours.c $NEIGHBOURS_INCLUDES
run test_cap_neighbours
mutate_neighbours() {   # mutate_neighbours <what> <sed script>
    sed "$2" ../caps/cap_neighbours/cap_neighbours.c > "$OUT/cap_neighbours_mutant.c"
    if cmp -s "$OUT/cap_neighbours_mutant.c" ../caps/cap_neighbours/cap_neighbours.c; then echo "mutation '$1' changed nothing"; exit 1; fi
    if ! $CC -o "$OUT/test_cap_neighbours_mutant" $NEIGHBOURS_SOURCES "$OUT/cap_neighbours_mutant.c" \
            $NEIGHBOURS_INCLUDES 2>"$OUT/neighbours_mutant.log"; then
        echo "mutation '$1' does not compile"; cat "$OUT/neighbours_mutant.log"; exit 1
    fi
    if "$OUT/test_cap_neighbours_mutant" >/dev/null 2>&1; then echo "mutation '$1' still passes test_cap_neighbours"; exit 1; fi
    echo "   test_cap_neighbours fails when: $1"
}
mutate_neighbours "a /16 is swept" 's/if (\*prefix < PREFIX_WIDEST) return CAP_NEIGHBOURS_ERR_SUBNET_TOO_WIDE;/;/'
mutate_neighbours "a mask with a hole is a subnet" 's/return inverse \& (inverse + 1) ? -1 : /return inverse \& (inverse + 1) \&\& 0 ? -1 : /'
mutate_neighbours "an interface with no ARP is swept" 's/if (!own->arp) return CAP_NEIGHBOURS_ERR_NOT_ARP;/;/'
mutate_neighbours "a sweep starts while one runs" 's/if (s_sweep.starting || s_sweep.state == CAP_NEIGHBOURS_STATE_RUNNING) return CAP_NEIGHBOURS_ERR_BUSY;/;/'
mutate_neighbours "the budget is not held" 's/s_sweep.started_count >= CAP_NEIGHBOURS_SWEEPS_MAX/s_sweep.started_count >= 1000/'
mutate_neighbours "the cooldown is not held" 's/now - s_sweep.ended_ms < CAP_NEIGHBOURS_COOLDOWN_MS)/now - s_sweep.ended_ms < CAP_NEIGHBOURS_COOLDOWN_MS \&\& 0)/'
mutate_neighbours "the cooldown runs from the start" 's/s_sweep.ended_ms = backend()->now_ms();/s_sweep.ended_ms = s_sweep.started_ms;/'
mutate_neighbours "the panel asks its own address" 's/if (address == own_address) continue;/if (address == own_address \&\& 0) continue;/'
mutate_neighbours "a port is checked on an address that did not answer" 's/backend()->port_open(s_sweep.table\[host\].ipv4,/backend()->port_open(s_sweep.network + 1 + host,/'
mutate_neighbours "ports are checked though not asked for" 's/if (!reason \&\& s_sweep.check_ports) reason = probe_ports();/if (!reason) reason = probe_ports();/'
mutate_neighbours "an answer past 64 is lost without a count" 's/s_sweep.dropped++;/(void) 0;/'
mutate_neighbours "the table keeps more than 64" 's/s_sweep.kept < CAP_NEIGHBOURS_HOSTS_MAX/s_sweep.kept < CAP_NEIGHBOURS_HOSTS_MAX + 6/'
mutate_neighbours "the deadline is not held" 's/return now - started >= CAP_NEIGHBOURS_DEADLINE_MS ?/return 0 \&\& now - started >= CAP_NEIGHBOURS_DEADLINE_MS ?/'
mutate_neighbours "a stop is ignored" 's/if (stop) return CAP_NEIGHBOURS_END_STOPPED;/(void) stop;/'
mutate_neighbours "requests are not spaced" 's/ARP_GAP_MS      50u/ARP_GAP_MS      0u/'
mutate_neighbours "a batch is 64 requests" 's/ARP_BATCH        8u/ARP_BATCH       64u/'
mutate_neighbours "a batch is not waited out" 's/ARP_WAIT_MS    500u/ARP_WAIT_MS      0u/'
mutate_neighbours "a port of the fixed list is another" 's/9100, 22}/9100, 23}/'
mutate_neighbours "a new address is not noticed before a request" '/^static cap_neighbours_end_t ask_subnet/,/^}/s/if (!still_ours())/if (0 \&\& !still_ours())/'
mutate_neighbours "a new address is not noticed before a port check" '/^static cap_neighbours_end_t probe_ports/,/^}/s/if (!still_ours())/if (0 \&\& !still_ours())/'
mutate_neighbours "a stack that will not answer is read as no answer" 's/if (answer < 0) return false;/;/'
mutate_neighbours "a release during a start is lost" 's/s_sweep.stop = s_sweep.stop_pending;/s_sweep.stop = false;/'
mutate_neighbours "a /32 at the top of the address space asks every address" 's/if (prefix >= 31) return CAP_NEIGHBOURS_END_NONE;.*/;/'
mutate_neighbours "a launch that fails loses the earlier sweep's table" 's/s_sweep.started_count++;/s_sweep.started_count++; memset(table, 0, CAP_NEIGHBOURS_HOSTS_MAX * sizeof *table);/'
mutate_neighbours "an entry carries the ports of the sweep before" 's/cap_neighbours_entry_t entry = {.ipv4 = addresses\[index\]};/cap_neighbours_entry_t entry = s_sweep.table[s_sweep.kept < CAP_NEIGHBOURS_HOSTS_MAX ? s_sweep.kept : 0]; entry.ipv4 = addresses[index];/'
mutate_neighbours "a refusal is logged every time" 's/bool quiet = s_refused.logged \&\& s_refused.code == code \&\& now - s_refused.at_ms < REFUSAL_QUIET_MS;/bool quiet = false;/'
mutate_neighbours "a request that fails is ignored" 's/if (backend()->arp_ask(address) != 0) return CAP_NEIGHBOURS_END_LINK_LOST;/(void) backend()->arp_ask(address);/'
mutate_neighbours "the console strip is silent at the start" 's/net_console_log("scanning %s 0\/%u", subnet, (unsigned) total);/;/'
mutate_neighbours "a MAC address reaches the log" 's/entry.mac_locally_administered = (entry.mac\[0\] \& 0x02) != 0;/entry.mac_locally_administered = (entry.mac[0] \& 0x02) != 0; ESP_LOGW(TAG, "host %02x:%02x:%02x", entry.mac[0], entry.mac[1], entry.mac[2]);/'
mutate_neighbours "another owner reads and stops the sweep" 's/return strcmp(owner, s_sweep.owner) ? CAP_NEIGHBOURS_ERR_DENIED : 0;/return 0 \&\& strcmp(owner, s_sweep.owner) ? CAP_NEIGHBOURS_ERR_DENIED : 0;/'
mutate_neighbours "a release stops another owner's sweep" 's/ \&\& !strcmp(owner, s_sweep.owner)) {/) {/'
mutate_neighbours "a launch that fails keeps its place in the budget" 's/        s_sweep = before;/        (void) before;/'
mutate_neighbours "hosts whose ports were never reached are not counted" 's/if (s_sweep.check_ports) s_sweep.ports_unchecked = s_sweep.kept;/;/'
mutate_neighbours "a refusal is not logged" 's/    if (!quiet) ESP_LOGW(TAG, "sweep refused %s for %s"/    if (0) ESP_LOGW(TAG, "sweep refused %s for %s"/'
mutate_neighbours "the end of a sweep is not logged" 's/    ESP_LOGW(TAG, "sweep %d ended/    if (0) ESP_LOGW(TAG, "sweep %d ended/'

# The MITM relay's allow-list gate: an address outside the compiled grant never reaches the radio. @req PLG-114
$CC -o "$OUT/test_cap_ble_mitm" test_cap_ble_mitm.c ../caps/cap_ble/cap_ble.c ../caps/cap_ble/cap_ble_mitm.c \
    ../host/fakes/fake_cap_ble.c -I../caps/cap_ble/include -I../host/fakes -I../host/shim
run test_cap_ble_mitm

# The MITM relay's bounded mirror plan: a table past the cap refuses, never truncates. @req PLG-111
$CC -o "$OUT/test_cap_ble_mitm_mirror" test_cap_ble_mitm_mirror.c ../caps/cap_ble/cap_ble_mitm_mirror.c \
    ../caps/cap_ble/cap_ble.c ../host/fakes/fake_cap_ble.c -I../caps/cap_ble/include -I../host/fakes -I../host/shim
run test_cap_ble_mitm_mirror

# The relay's write-forward, notify-poll and the PLG-112 refusal: a link that ends for pairing never reaches a
# plan, over a real discovered table (not a fabricated one). @req PLG-111 @req PLG-112
$CC -o "$OUT/test_cap_ble_mitm_relay" test_cap_ble_mitm_relay.c ../caps/cap_ble/cap_ble.c ../caps/cap_ble/cap_ble_mitm.c \
    ../caps/cap_ble/cap_ble_mitm_mirror.c ../caps/cap_ble/cap_ble_mitm_relay.c ../host/fakes/fake_cap_ble.c \
    -I../caps/cap_ble/include -I../host/fakes -I../host/shim
run test_cap_ble_mitm_relay

# The relay's capture ring: appends in order, a full ring overwrites its oldest and counts it. @req PLG-113
$CC -o "$OUT/test_cap_ble_mitm_capture" test_cap_ble_mitm_capture.c ../caps/cap_ble/cap_ble_mitm_capture.c \
    -I../caps/cap_ble/include
run test_cap_ble_mitm_capture

# PLG-45: the `ssdp` capability, unfaked, against a real UDP responder on
# loopback - a real reply's shape, a lossy responder recovered by retry, and
# a responder answering every retry reported once, not three times.
$CC -o "$OUT/test_ssdp_wire" test_ssdp_wire.c ../caps/cap_ssdp/cap_ssdp.c \
    ../host/fakes/fake_cap_tcp.c ../host/fakes/fake_wall_clock.c \
    -I../caps/cap_ssdp/include -I../caps/cap_tcp/include \
    -I../host/shim -I../host/fakes \
    -DCAP_SSDP_ADDR='"127.0.0.1"' -DCAP_SSDP_PORT=41900
run test_ssdp_wire

# The other half of PLG-45: refusing only once all 3 sends actually fail.
# Broadcast with no SO_BROADCAST is EACCES on every attempt, deterministically
# - see test_ssdp_send_fail.c for why that is the destination.
$CC -o "$OUT/test_ssdp_send_fail" test_ssdp_send_fail.c ../caps/cap_ssdp/cap_ssdp.c \
    ../host/fakes/fake_cap_tcp.c \
    -I../caps/cap_ssdp/include -I../caps/cap_tcp/include \
    -I../host/shim -I../host/fakes \
    -DCAP_SSDP_ADDR='"255.255.255.255"' -DCAP_SSDP_PORT=41901
run test_ssdp_send_fail

# PLG-62/PLG-64: cap_ssdp_wasm.h's three entries - search, select, location -
# against fake_cap_ssdp.c. cap_wasm_async.c is PLG-38's real task-owned
# bridge (host-portable, pthreads); fake_cap_wasm.c's cap_wasm_suspend always
# refuses, so the search job is driven directly rather than through the
# suspending entry point - see the test file's own header for why that is
# still an honest proof of what is local to this capability.
$CC -o "$OUT/test_cap_ssdp_wasm" test_cap_ssdp_wasm.c \
    ../caps/cap_wasm/cap_wasm_async.c \
    ../host/fakes/fake_cap_wasm.c ../host/fakes/fake_cap_ssdp.c \
    ../host/fakes/fake_cap_tcp.c ../host/fakes/fake_reset.c \
    -I../caps/cap_ssdp/include -I../caps/cap_wasm/include \
    -I../caps/cap_tcp/include -I../host/shim -I../host/fakes -lpthread
run test_cap_ssdp_wasm

# PLG-58: json-stream's path-query engine (now on MaJerle/lwjson's stream
# parser, display-fleet#922), fed bytes one chunk at a time through a
# deliberately poisoned buffer so a stale-pointer bug would show garbage
# rather than silently pass - see json_stream.c's own header. lwjson's
# stream parser links beside json_stream.c, as in an image.
LWJSON=$(python3 ../../tools/fetchdep.py ../../lumilang/engine/deps/lwjson.json)
LWJSON_INC="$LWJSON/lwjson/src/include"
LWJSON_SRC="$LWJSON/lwjson/src/lwjson/lwjson_stream.c"
$CC -o "$OUT/test_json_stream" test_json_stream.c \
    ../../panel/components/json_stream/json_stream.c "$LWJSON_SRC" \
    -I../../panel/components/json_stream/include -I"$LWJSON_INC"
run test_json_stream

# @req PLG-133: json_pick, and the firmware's readers built on it - the update manifest and the push headers.
JSON_PICK=(../../panel/components/json_stream/json_stream.c "$LWJSON_SRC" ../../panel/components/json_stream/json_pick.c
           -I../../panel/components/json_stream/include -I"$LWJSON_INC")
$CC -o "$OUT/test_json_pick" test_json_pick.c "${JSON_PICK[@]}"
run test_json_pick
$CC -o "$OUT/test_push_header" ../../panel/test/test_push_header.c ../../panel/main/push_header.c \
    ../../panel/main/panel_ota_mqtt.c ../../panel/main/plug_request.c ../../panel/main/store_url.c "${JSON_PICK[@]}" \
    ../../panel/components/hex_text/hex_text.c -I../../panel/components/hex_text/include \
    -I../../panel/main -I../../panel/components/pluginfs/include
run test_push_header

# PLG-121: xml_stream.c on yxml over the recorded Sonos replies, split at every piece size.
YXML=$(python3 ../../tools/fetchdep.py ../../panel/components/xml_stream/deps/yxml.json)
$CC -o "$OUT/test_xml_stream" test_xml_stream.c ../../panel/components/xml_stream/xml_stream.c \
    -I../../panel/components/xml_stream/include -I"$YXML"
run test_xml_stream

# display-fleet#922 regression: the exact bytes that walked jsonsl.c:441 one
# past the "true" literal (a `true` value with an embedded NUL after it).
# Must parse with no OOB (ASan/UBSan) and refuse the NUL as malformed.
$CC -o "$OUT/test_json_stream_oob_922" test_json_stream_oob_922.c \
    ../../panel/components/json_stream/json_stream.c "$LWJSON_SRC" \
    -I../../panel/components/json_stream/include -I"$LWJSON_INC"
run test_json_stream_oob_922

# display-fleet#922: the nst/JSONTestSuite conformance corpus through
# json-stream under ASan/UBSan - no input crashes, object/array-rooted valid
# documents are accepted (bare root scalars are refused, as json_stream.c's
# header states). `all` only: it reads a fetched corpus.
if [ "$MODE" = all ]; then
CORPUS=$(python3 ../../tools/fetchdep.py ../../panel/test/deps/jsontestsuite.json)
$CC -o "$OUT/test_json_stream_suite" test_json_stream_suite.c \
    ../../panel/components/json_stream/json_stream.c "$LWJSON_SRC" \
    -I../../panel/components/json_stream/include -I"$LWJSON_INC"
"$OUT/test_json_stream_suite" "$CORPUS/test_parsing"
echo "== test_json_stream_suite"
fi

# PLG-54: the `https` capability's real (libcurl) implementation,
# real_cap_https.c unchanged, against a real HTTP/1.1 responder on
# loopback - a real GET's real body, a real POST's body proven round-tripped
# (echoed back by the responder and compared, not just answered ESP_OK), and
# an oversized real body refused with nothing written. Plain HTTP, not
# HTTPS - see the test's own header for why, and
# research/cap-https-verification.md for the separate, already-real
# certificate-validation evidence this does not repeat.
if [ "$MODE" = all ]; then
$CC -o "$OUT/test_cap_https_wire" test_cap_https_wire.c \
    ../host/real/real_cap_https.c ../host/fakes/fake_cap_tcp.c \
    -I../caps/cap_https/include -I../caps/cap_tcp/include \
    -I../host/shim -I../host/fakes \
    -lcurl
run test_cap_https_wire
fi

# PLG-58/issue #488: the composition itself - https-json over cap_https's
# streaming read over json-stream - against the capability's double. Each
# piece had a test; the seam had none.
$CC -o "$OUT/test_https_json" test_https_json.c \
    ../plugins/https-json/https_json.c \
    ../../panel/components/json_stream/json_stream.c "$LWJSON_SRC" \
    ../host/fakes/fake_cap_https.c ../host/fakes/fake_cap_tcp.c \
    ../host/fakes/fake_reset.c \
    -I../plugins/https-json/include -I../../panel/components/json_stream/include \
    -I"$LWJSON_INC" \
    -I../caps/cap_https/include -I../caps/cap_tcp/include \
    -I../host/shim -I../host/fakes
run test_https_json

# @req PLG-58
# The accept line test_json_stream.c/test_https_json.c above don't cover -
# both feed a document small enough that the old, pre-PLG-58 whole-buffer
# approach would have passed too. This one is real_cap_https.c
# unchanged, against a real loopback responder, serving a body larger than
# any fixed buffer this project has shipped (upnp_av.c's UPNP_AV_DESC_CAP,
# 14336): the sink is proven to be called more than once, every byte is
# accounted for and matches a known pattern, a sink that stops early gets
# ESP_OK per cap_https.h's own contract, and the old whole-buffer
# cap_https_get() is proven to refuse the identical oversized body outright.
if [ "$MODE" = all ]; then
$CC -o "$OUT/test_cap_https_stream_wire" test_cap_https_stream_wire.c \
    ../host/real/real_cap_https.c ../host/fakes/fake_cap_tcp.c \
    -I../caps/cap_https/include -I../caps/cap_tcp/include \
    -I../host/shim -I../host/fakes \
    -lcurl
run test_cap_https_stream_wire

# @req NET-5: cap_https_request_stream() through real_cap_https.c against a loopback responder - every method with headers and a
# binary body, any status streamed, a redirect returned, a 256 KB body in pieces, a sink that stops, HEAD, and the refusals.
$CC -std=gnu17 -D_GNU_SOURCE -o "$OUT/test_cap_https_request_wire" test_cap_https_request_wire.c \
    ../host/real/real_cap_https.c ../host/fakes/fake_cap_tcp.c \
    -I../caps/cap_https/include -I../caps/cap_tcp/include \
    -I../host/shim -I../host/fakes \
    -lcurl
run test_cap_https_request_wire
fi

# PLG-62/PLG-64: cap_https_wasm.h's four entries - get, post, body, why -
# against fake_cap_https.c. cap_wasm_async.c is PLG-38's real task-owned
# bridge (host-portable, pthreads); fake_cap_wasm.c's cap_wasm_suspend always
# refuses, so get/post's work functions are driven directly rather than
# through the suspending public entries - see the test file's own header for
# why that is still an honest proof of what is local to this capability.
$CC -o "$OUT/test_cap_https_wasm" test_cap_https_wasm.c \
    ../caps/cap_wasm/cap_wasm_async.c \
    ../host/fakes/fake_cap_wasm.c ../host/fakes/fake_cap_https.c \
    ../host/fakes/fake_cap_tcp.c ../host/fakes/fake_reset.c \
    -I../caps/cap_https/include -I../caps/cap_wasm/include \
    -I../caps/cap_tcp/include -I../host/shim -I../host/fakes -lpthread
run test_cap_https_wasm

# PLG-62: https_json_wasm.h's four entries - get, select, value, why - the
# first module-facing bridge a library plugin publishes rather than a
# capability under caps/. It links the real https-json and json-stream over
# the `https` double, because what is worth proving here is the one thing
# cap_https's own bridge cannot do: resolve fields out of a reply larger than
# any fixed buffer in the chain (PLG-19, #459). The work function is driven
# directly for the reason test_cap_https_wasm.c's header gives.
$CC -o "$OUT/test_https_json_wasm" test_https_json_wasm.c \
    ../plugins/https-json/https_json.c \
    ../../panel/components/json_stream/json_stream.c "$LWJSON_SRC" \
    ../caps/cap_wasm/cap_wasm_async.c \
    ../host/fakes/fake_cap_wasm.c ../host/fakes/fake_cap_https.c \
    ../host/fakes/fake_cap_tcp.c ../host/fakes/fake_reset.c \
    -I../plugins/https-json/include -I../../panel/components/json_stream/include \
    -I"$LWJSON_INC" \
    -I../caps/cap_https/include -I../caps/cap_wasm/include \
    -I../caps/cap_tcp/include -I../host/shim -I../host/fakes -lpthread
run test_https_json_wasm

$CC -o "$OUT/test_samsung_proto" test_samsung_proto.c ../plugins/samsung-proto/samsung_proto.c \
    ../../panel/components/json_stream/json_stream.c "$LWJSON_SRC" -I../plugins/samsung-proto/include \
    -I../../panel/components/json_stream/include -I"$LWJSON_INC"
run test_samsung_proto

CJSON="${CJSON_DIR:-$(python3 ../../tools/fetchdep.py ../plugins/samsung-proto/deps/cjson.json)}"

# @req OTA-17: which image of the dev manifest a chip takes, and which bodies are no manifest (PLG-133).
$CC -o "$OUT/test_ota_manifest" ../../panel/test/test_ota_manifest.c ../../panel/main/ota_manifest.c \
    ../../panel/main/store_url.c "${JSON_PICK[@]}" -I../../panel/main
run test_ota_manifest

# @req OTA-3: the unattended check's rhythm, against a fake clock and a fake page.
$CC -o "$OUT/test_ota_rhythm" ../../panel/test/test_ota_rhythm.c ../../panel/main/ota_rhythm.c -I../../panel/main
run test_ota_rhythm

# @req NET-5: http-relay's wire (the frame encoder and the HREQ parser) against the shared vectors, then the same test
# against copies of the source with one deliberate break each, which must fail it.
python3 ../plugins/http-relay/test/make_vectors.py --check
$CC -o "$OUT/test_http_relay" test_http_relay.c ../plugins/http-relay/http_relay_frames.c "$CJSON/cJSON.c" \
    -I../plugins/http-relay/include -I"$CJSON"
run test_http_relay
mutate_http_relay() {   # mutate_http_relay <what> <sed script>
    sed "$2" ../plugins/http-relay/http_relay_frames.c > "$OUT/frames_mutant.c"
    if cmp -s "$OUT/frames_mutant.c" ../plugins/http-relay/http_relay_frames.c; then echo "mutation '$1' changed nothing"; exit 1; fi
    cp ../plugins/http-relay/include/http_relay_frames.h "$OUT/"
    if $CC -o "$OUT/test_http_relay_mutant" test_http_relay.c "$OUT/frames_mutant.c" "$CJSON/cJSON.c" -I"$OUT" -I"$CJSON" 2>/dev/null \
        && "$OUT/test_http_relay_mutant" >/dev/null 2>&1; then
        echo "mutation '$1' still passes test_http_relay"; exit 1
    fi
    echo "   test_http_relay fails when: $1"
}
mutate_http_relay "a cancelled stream still sends" 's/if (stream->cancel) return false;//; s/if (stream->cancel || (/if ((/; s/return !stream->cancel;/return true;/'
mutate_http_relay "frames are not numbered" 's/uint32_t number = stream->sequence++;/uint32_t number = stream->sequence;/'
mutate_http_relay "the end frame misses the total" 's/(unsigned long long) stream->bytes/0ULL/'
mutate_http_relay "pieces are not collected into frames" 's/stream->held == RELAY_FRAME_BYTES/stream->held >= 1/'
mutate_http_relay "the pace is never asked" 's/ || (stream->pace \&\& !stream->pace(stream->sequence, stream->context))//'
mutate_http_relay "an ack with a number past 32 bits is read" 's/if (value > 0xffffffffull) return false;//'
mutate_http_relay "Host is accepted as a header" 's/if (same_name(strings\[0\], CLIENT_OWNED\[owned\]))/if (same_name(strings[0], "never"))/'
mutate_http_relay "a body on GET is accepted" 's/if (bodiless) {/if (0) {/'

# @req PLG-62/PLG-20: samsung-tv-wasm's settled() - what a finished channel
# job does to the credential - reached by compiling this file as the same
# translation unit (its own header explains why, and why not through
# harness.py test, which this plugin's EMBED_FILES defeats).
$CC -pthread -std=gnu17 -o "$OUT/test_samsung_tv_wasm_settled" \
    test_samsung_tv_wasm_settled.c \
    ../plugins/samsung-proto/samsung_proto.c \
    ../host/fakes/fake_cap_wasm.c ../host/fakes/fake_cap_control.c \
    ../caps/cap_control/cap_control.c ../host/fakes/fake_cap_keep.c \
    ../host/fakes/fake_cap_ws.c ../caps/cap_wasm/cap_wasm_async.c \
    ../host/fakes/fake_cap_https.c ../host/fakes/fake_cap_tcp.c \
    ../host/core/host_shim.c ../host/core/host_tasks.c \
    ../host/fakes/fake_reset.c ../host/platform/fake_platform_reset.c \
    ../../panel/components/json_stream/json_stream.c "$LWJSON_SRC" \
    -I../plugins/samsung-tv-wasm -I../plugins/samsung-proto/include \
    -I../caps/cap_wasm/include -I../caps/cap_control/include \
    -I../caps/cap_ws/include -I../caps/cap_keep/include -DFAKES_HAVE_WS=1 \
    -I../caps/cap_https/include -I../caps/cap_tcp/include \
    -I../../panel/components/plug/include \
    -I../host/shim -I../host/core -I../host/fakes -I../host/platform \
    -I../../panel/components/json_stream/include -I"$LWJSON_INC"
run test_samsung_tv_wasm_settled

# LAB-13: reply routing across real threads - fn only on the bound thread, borrowers queue (display-fleet#3330).
$CC -pthread -o "$OUT/test_cap_control_replies" test_cap_control_replies.c ../caps/cap_control/cap_control.c \
    -I../caps/cap_control/include -I../host/shim
run test_cap_control_replies

# PLG-91: calculator-wasm's patched mpaland/printf prints INT_MIN, LONG_MIN
# and LLONG_MIN without a signed negation UBSan would stop on (#589).
PRINTF=$(python3 ../../tools/fetchdep.py ../plugins/calculator-wasm/deps/printf.json)
# Fatal UBSan for this one only: the other tests' UBSan stays warning-only (#1311).
$CC -fno-sanitize-recover=undefined -o "$OUT/test_printf_neg" test_printf_neg.c "$PRINTF/printf.c" -I"$PRINTF"
run test_printf_neg
[ "$MODE" = cc ] && exit 0

# The composer's bundle - N plugins in one module - read back as bytes and
# checked against the contract: every export under its plugin's id, nothing
# leaked, the data laid out where the host will read it. Builds the modules
# with wasi-sdk, needs no device, and cleans up after itself.
echo "== test_wasm_bundle"
python3 test_wasm_bundle.py

# Every plugin module through one contract: the exports it publishes, the
# lifecycle, the document, what a trap leaves behind, and whether the RAM
# comes back. This one executes the modules - WAMR's classic interpreter,
# built for this machine and mounted read-only, the same interpreter the
# device runs - which is what nothing else here does. @req PLG-29
echo "== test_wasm_conformance"
python3 test_wasm_conformance.py

# PLG-48/PLG-49/PLG-50: a module pushed and installed through PluginFS's own
# allocator (mocked, real flash is ESP_PLATFORM-only), loaded and run through
# the same real WAMR interpreter, then removed - cycled, with a leak check
# across cycles.
echo "== test_wasm_pushed_lifecycle"
python3 test_wasm_pushed_lifecycle.py

# PLG-62: cap_wasm_host()'s table is heap-allocated now, sized to the call
# that built it, freed only once a later call has already registered its
# replacement. Nothing above calls cap_wasm_host() more than once per
# process; this does, three times, at three sizes, against the real
# interpreter.
echo "== test_cap_wasm_dynamic_hosts"
python3 test_cap_wasm_dynamic_hosts.py

# PLG-104/105: sensor-echo-wasm's module reads a mock SHT3x and echoes over a loopback UART through the real
# interpreter, onto the real cap_i2c and cap_uart, and leaves no handle open after it closes.
echo "== test_peripherals_wasm"
python3 test_peripherals_wasm.py

# PLG-102: the python capability's real interpreter (MicroPython's embed port, fetched) against a fake renderer.
echo "== test_cap_python"
python3 test_cap_python.py

# DEV-49: the dev Python session (PANEL_DEV_PYTHON=1's cap_python) on the real interpreter; libcurl's headers.
echo "== test_cap_python_dev"
python3 test_cap_python_dev.py
