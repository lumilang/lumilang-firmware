/*
 * libFuzzer harness for samsung_proto.c - the Samsung TV plugin's decisions
 * about bytes that arrive from a real network device (the TV's websocket
 * "hello" messages, its HTTP device-info reply, and its SOAP volume/mute
 * replies).
 *
 * @req PLG-19
 * @req SEC-2
 *
 * One byte of the fuzz input selects which of the four functions that turn
 * raw bytes into a structure gets the rest of the input:
 *
 *   0  tv_parse_hello()   the TV's first message on the remote-control channel
 *   1  tv_parse_device()  GET /api/v2/ 's JSON body
 *   2  tv_soap_value()    a RenderingControl SOAP reply (also fuzzes the
 *                         `want` element name, which the caller does not
 *                         control in production but samsung_proto.c does
 *                         not assume that - see the snprintf bound check
 *                         at the top of tv_soap_value())
 *   3  tv_parse_mac()     the wifiMac field tv_parse_device() extracts
 *
 * Every one of these expects a NUL-terminated C string; libFuzzer's buffer
 * is not, so each case copies its slice of the input into a heap buffer
 * with an explicit terminator before calling in.
 *
 * Build and run:
 *
 *     python3 plugin/test/fuzz_samsung_proto.py
 *     python3 plugin/test/fuzz_samsung_proto.py --runs 3000000
 *
 * Needs clang and cJSON - see fuzz_samsung_proto.py.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "samsung_proto.h"

static char *dup0(const uint8_t *p, size_t n)
{
    char *s = malloc(n + 1);
    if (!s) return NULL;
    if (n) memcpy(s, p, n);
    s[n] = 0;
    return s;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 1) return 0;
    unsigned sel = data[0] % 4;
    data++; size--;

    switch (sel) {
    case 0: {
        char *msg = dup0(data, size);
        if (!msg) return 0;
        char issued[TV_TOKEN_LEN];
        tv_parse_hello(msg, issued, sizeof issued);
        /* also exercise the n==0 / NULL-buffer edge the real caller never
         * hits but the function's contract does not forbid */
        tv_parse_hello(msg, issued, 0);
        free(msg);
        break;
    }
    case 1: {
        char *json = dup0(data, size);
        if (!json) return 0;
        tv_device_t dev;
        tv_parse_device(json, &dev);
        free(json);
        break;
    }
    case 2: {
        if (size < 1) break;
        unsigned wlen = data[0];
        data++; size--;
        if (wlen > size) wlen = (unsigned) size;
        char want[257];
        memcpy(want, data, wlen);
        want[wlen] = 0;
        data += wlen; size -= wlen;
        char *reply = dup0(data, size);
        if (!reply) break;
        int v;
        tv_soap_value(reply, want, &v);
        free(reply);
        break;
    }
    case 3: {
        char *s = dup0(data, size);
        if (!s) break;
        uint8_t mac[6];
        tv_parse_mac(s, mac);
        free(s);
        break;
    }
    }
    return 0;
}
