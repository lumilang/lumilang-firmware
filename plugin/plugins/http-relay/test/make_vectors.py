#!/usr/bin/env python3
"""make_vectors.py - writes frame_vectors.json, the expected lines of http-relay's wire (NET-5).

The C test (plugin/test/test_http_relay.c) checks the plugin's encoder and request parser against this file byte for byte;
the MCP server's tests (display-fleet-private, test/panel-http-frames.test.ts) parse the same lines from a copy. The lines are
written here from the format's definition, not by running the C, so the two disagreeing is a finding.

    make_vectors.py           rewrite frame_vectors.json
    make_vectors.py --check   exit 1 if it is not what this script writes
"""
import base64
import hashlib
import json
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
FRAME = 2048
WINDOW = 4
LINE_MAX = 480


def encode_base64(data):
    return base64.b64encode(data).decode()


def data_line(request_id, sequence, data):
    return '@@HRES {"rid":"%s","seq":%d,"n":%d,"b64":"%s"}' % (request_id, sequence, len(data), encode_base64(data))


def end_line(request_id, sequence, status, content_type, total, outcome=None):
    tail = ""
    if outcome == "cancelled":
        tail = ',"cancelled":true'
    elif outcome:
        tail = ',"err":"%s"' % outcome
    return '@@HEND {"rid":"%s","seq":%d,"status":%d,"type":"%s","bytes":%d%s}' % (request_id, sequence, status, content_type, total, tail)


def pattern(count, salt=0):
    return bytes((index * 7 + salt) & 0xFF for index in range(count))


def stream(name, request_id, chunks, status, content_type, outcome=None, cancel_after=None):
    """The lines a panel says for `chunks` handed to the sink one by one: pieces are collected into frames of FRAME bytes, and what a cancel leaves unsent is dropped."""
    lines, sequence, total, held = [], 0, 0, b""
    for index, chunk in enumerate(chunks):
        if cancel_after is not None and index >= cancel_after:
            break
        held += chunk
        while len(held) >= FRAME:
            lines.append(data_line(request_id, sequence, held[:FRAME]))
            sequence += 1
            total += FRAME
            held = held[FRAME:]
    if cancel_after is None and held:
        lines.append(data_line(request_id, sequence, held))
        sequence += 1
        total += len(held)
    lines.append(end_line(request_id, sequence, status, content_type, total, "cancelled" if cancel_after is not None else outcome))
    return {"name": name, "rid": request_id, "chunks_hex": [chunk.hex() for chunk in chunks], "status": status, "type": content_type,
            "cancel_after": cancel_after, "outcome": "cancelled" if cancel_after is not None else outcome, "lines": lines,
            "bytes": total}


def request_ok(name, args, request_id, method, url, headers, body):
    return {"name": name, "args": args, "ok": True, "rid": request_id, "method": method, "url": url, "headers": headers, "body_hex": body.hex()}


def request_refused(name, args, why):
    return {"name": name, "args": args, "ok": False, "why": why}


def acknowledgement_line(request_id, sequence):
    return "HACK %s %d" % (request_id, sequence)


def headers_base64(text):
    return encode_base64(text.encode())


LONG_LINE = "r1 GET http://h/%s - -" % ("a" * 470)


def cases():
    frames = [
        {"name": "one byte", "rid": "r1", "seq": 0, "data_hex": "41", "line": data_line("r1", 0, b"A")},
        {"name": "a full frame", "rid": "a1b2c3d4", "seq": 7, "data_hex": pattern(FRAME).hex(), "line": data_line("a1b2c3d4", 7, pattern(FRAME))},
        {"name": "binary with every padding", "rid": "r1", "seq": 4294967295, "data_hex": "00ff", "line": data_line("r1", 4294967295, b"\x00\xff")},
        {"name": "two bytes", "rid": "r1", "seq": 1, "data_hex": "6869", "line": data_line("r1", 1, b"hi")},
    ]
    ends = [
        {"name": "complete", "rid": "r1", "seq": 3, "status": 200, "type": "text/html; charset=utf-8", "bytes": 3000, "outcome": None, "line": end_line("r1", 3, 200, "text/html; charset=utf-8", 3000)},
        {"name": "head, no body", "rid": "r1", "seq": 0, "status": 204, "type": "", "bytes": 0, "outcome": None, "line": end_line("r1", 0, 204, "", 0)},
        {"name": "cancelled", "rid": "r1", "seq": 2, "status": 200, "type": "application/octet-stream", "bytes": 2048, "outcome": "cancelled", "line": end_line("r1", 2, 200, "application/octet-stream", 2048, "cancelled")},
        {"name": "an error", "rid": "r1", "seq": 1, "status": 0, "type": "", "bytes": 700, "outcome": "ESP_FAIL: the answer stopped part way, 700 bytes in", "line": end_line("r1", 1, 0, "", 700, "ESP_FAIL: the answer stopped part way, 700 bytes in")},
    ]
    streams = [
        stream("an empty body", "r2", [], 200, "text/plain"),
        stream("pieces smaller than a frame are collected", "r2", [pattern(512, 1)] * 5, 200, "application/json"),
        stream("a piece larger than a frame splits", "r2", [pattern(5000, 2)], 200, "application/octet-stream"),
        stream("an exact multiple", "r2", [pattern(4096, 3)], 404, "text/plain"),
        stream("cancelled after three pieces", "r2", [pattern(1500, 4)] * 5, 200, "application/octet-stream", cancel_after=3),
        stream("cancelled before the first piece", "r2", [pattern(512, 5)] * 2, 200, "text/plain", cancel_after=0),
        stream("a lost link", "r2", [pattern(1500, 6)], 200, "text/plain", outcome="ESP_FAIL: the answer stopped part way, 1500 bytes in"),
    ]
    requests = [
        request_ok("a plain GET", "r1 GET http://192.168.1.10:8123/api/ - -", "r1", "GET", "http://192.168.1.10:8123/api/", [], b""),
        request_ok("a HEAD", "r1 HEAD https://example.com/ - -", "r1", "HEAD", "https://example.com/", [], b""),
        request_ok("a POST with a header and a body", "r2 POST http://h/x %s %s" % (headers_base64('{"Content-Type":"application/json"}'), encode_base64(b'{"a":1}')),
                   "r2", "POST", "http://h/x", [["Content-Type", "application/json"]], b'{"a":1}'),
        request_ok("a PUT with a binary body", "r2 PUT http://h/x - %s" % encode_base64(b"\x00\x01\xfe\xff"), "r2", "PUT", "http://h/x", [], b"\x00\x01\xfe\xff"),
        request_ok("a DELETE", "r2 DELETE http://h/x/1 - -", "r2", "DELETE", "http://h/x/1", [], b""),
        request_ok("headers with spaces and escapes", "r3 GET http://h/ %s -" % headers_base64('{ "X-Note" : "a \\"b\\" c\\\\d" , "Accept":"*/*" }'),
                   "r3", "GET", "http://h/", [["X-Note", 'a "b" c\\d'], ["Accept", "*/*"]], b""),
        request_ok("an empty header object", "r3 GET http://h/ %s -" % headers_base64("{}"), "r3", "GET", "http://h/", [], b""),
        request_ok("a long id and query", "abcdefghijklmnop GET http://h/p?a=1&b=%20 - -", "abcdefghijklmnop", "GET", "http://h/p?a=1&b=%20", [], b""),
        request_refused("a method outside the five", "r1 PATCH http://h/ - -", "the method is not GET, POST, PUT, DELETE or HEAD"),
        request_refused("a lower case method", "r1 get http://h/ - -", "the method is not GET, POST, PUT, DELETE or HEAD"),
        request_refused("a url that is not http", "r1 GET ftp://h/ - -", "the url does not start with http:// or https://"),
        request_refused("a url over 200 characters", "r1 GET http://h/%s - -" % ("a" * 200), "the url is over 200 characters"),
        request_refused("a url with a control character", "r1 GET http://h/\x01 - -", "the url holds a space, control or non-ASCII character"),
        request_refused("a url with a non-ASCII byte", "r1 GET http://h/é - -", "the url holds a space, control or non-ASCII character"),
        request_refused("a request id of punctuation", "r-1 GET http://h/ - -", "the request id is not letters and digits"),
        request_refused("a request id over 16", "a" * 17 + " GET http://h/ - -", "the request id is empty or over 16 characters"),
        request_refused("too few fields", "r1 GET http://h/ -", "HREQ takes <rid> <METHOD> <url> <headers|-> <body|->"),
        request_refused("too many fields", "r1 GET http://h/ - - x", "more than five fields"),
        request_refused("a doubled space", "r1  GET http://h/ - -", "a field is empty: fields are separated by one space"),
        request_refused("a body on GET", "r1 GET http://h/ - %s" % encode_base64(b"x"), "GET and HEAD carry no body"),
        request_refused("a body on HEAD", "r1 HEAD http://h/ - %s" % encode_base64(b"x"), "GET and HEAD carry no body"),
        request_refused("a body that is not base64", "r1 POST http://h/ - !!!!", "the body is not base64 or is over 360 bytes decoded"),
        request_refused("a body with bad padding", "r1 POST http://h/ - QQ=", "the body is not base64 or is over 360 bytes decoded"),
        request_refused("headers that are not base64", "r1 GET http://h/ **** -", "the headers are not base64 or are over 512 bytes decoded"),
        request_refused("headers that are an array", "r1 GET http://h/ %s -" % headers_base64('["a"]'), "headers are not a JSON object"),
        request_refused("a header value that is a number", "r1 GET http://h/ %s -" % headers_base64('{"A":1}'), "headers are not a JSON object of strings"),
        request_refused("text after the object", "r1 GET http://h/ %s -" % headers_base64('{} x'), "headers have text after the object"),
        request_refused("an escape other than quote and backslash", "r1 GET http://h/ %s -" % headers_base64('{"A":"\\n"}'), "a header string uses an escape other than \\\" and \\\\"),
        request_refused("a control character in a value", "r1 GET http://h/ %s -" % headers_base64('{"A":"\u0001"}'), "a header string holds a control or non-ASCII character"),
        request_refused("a header name that is not a token", "r1 GET http://h/ %s -" % headers_base64('{"A B":"x"}'), "a header name is not a token"),
        request_refused("Host", "r1 GET http://h/ %s -" % headers_base64('{"host":"x"}'), "Host, Content-Length, Transfer-Encoding and Connection are set by the client"),
        request_refused("Content-Length", "r1 POST http://h/ %s -" % headers_base64('{"Content-Length":"3"}'), "Host, Content-Length, Transfer-Encoding and Connection are set by the client"),
        request_refused("nine headers", "r1 GET http://h/ %s -" % headers_base64(json.dumps({"H%d" % index: "v" for index in range(9)})), "more than 8 headers"),
        request_refused("a header value over 127", "r1 GET http://h/ %s -" % headers_base64(json.dumps({"A": "x" * 128})), "a header value is over 127 characters"),
        request_refused("a line over 480", LONG_LINE, "the line is %d bytes, over the 480 this build takes" % len(LONG_LINE)),
    ]
    acknowledgements = [
        {"name": "the first frame", "args": "r1 0", "ok": True, "rid": "r1", "seq": 0, "line": acknowledgement_line("r1", 0)},
        {"name": "a long id and the largest number", "args": "a1b2c3d4e5f6a7b8 4294967295", "ok": True, "rid": "a1b2c3d4e5f6a7b8", "seq": 4294967295, "line": acknowledgement_line("a1b2c3d4e5f6a7b8", 4294967295)},
        {"name": "an id with a dash and an underscore", "args": "r-1_x 12", "ok": True, "rid": "r-1_x", "seq": 12, "line": acknowledgement_line("r-1_x", 12)},
        {"name": "no number", "args": "r1", "ok": False},
        {"name": "no id", "args": " 3", "ok": False},
        {"name": "an id over 16", "args": "abcdefghijklmnopq 3", "ok": False},
        {"name": "a negative number", "args": "r1 -1", "ok": False},
        {"name": "a number past 32 bits", "args": "r1 4294967296", "ok": False},
        {"name": "eleven digits", "args": "r1 00000000001", "ok": False},
        {"name": "text after the number", "args": "r1 3 x", "ok": False},
        {"name": "a hex number", "args": "r1 0x10", "ok": False},
        {"name": "an id with a slash", "args": "r/1 3", "ok": False},
    ]
    return {"line_max": LINE_MAX, "frame_bytes": FRAME, "window": WINDOW, "frames": frames, "ends": ends, "streams": streams, "requests": requests, "acknowledgements": acknowledgements}


def document():
    body = cases()
    digest = hashlib.sha256(json.dumps(body, sort_keys=True, separators=(",", ":")).encode()).hexdigest()
    return json.dumps({"source": "plugin/plugins/http-relay/test/make_vectors.py", "digest": digest, **body}, indent=1, ensure_ascii=True) + "\n"


if __name__ == "__main__":
    target = HERE / "frame_vectors.json"
    text = document()
    if "--check" in sys.argv:
        if not target.exists() or target.read_text() != text:
            sys.exit("frame_vectors.json is not what make_vectors.py writes: run it")
        print("frame_vectors.json is current")
    else:
        target.write_text(text)
        print("wrote", target)
