# Calling `tcp`, `https`, `i2c`, `ble` and `neighbours`: parameters, refusals, examples

For an agent that writes code calling these capabilities: a native plugin, a WASM module, or a dev Python script
(docs/architecture/dev-python-session.md). The headers own the declarations (`plugin/caps/cap_*/include/`); this page
says, for each call, the ranges and units, every refusal and what to do about it, and an example to adapt. Checked
against the code and, for the Python surface, by running scripts on the real host build of the session.

`lumilang.http.request()` wraps `cap_https_request_stream()` and `lumilang.i2c` wraps `cap_i2c.h` call for call. An agent
working through the lumilang-mcp server cannot read this tree: its copy of the script API, with examples, is lumilang-mcp's
`guide/panels.md` (the `panel_guide` tool), and a change here to the Python surface is a change there too.

## Which surface reaches which capability

| capability | native C plugin | WASM module | dev Python script | MCP tool |
|---|---|---|---|---|
| `tcp` | `cap_tcp.h`, `"requires": [{"cap": "tcp", "range": "^1.0"}]` | none | none | none |
| `https` (plain `http://` too) | `cap_https.h` | `cap_https_wasm.h` (get, post, body, why) | `lumilang.http.request()`, `await lumilang.http.fetch()` | `panel_http` (through http-relay) |
| `i2c` | `cap_i2c.h` | `cap_i2c_wasm.h` | `lumilang.i2c` | through `panel_py_run`'s `i2c` grant |
| `reading` (a sensor reading to up/env, PLG-184) | `cap_reading.h` | `cap_reading_wasm.h` ("key value", "key" clears) | none | none |
| `ble` (scan, one connection) | `cap_ble.h` | none yet | `lumilang.ble`, in a set with cap_ble | none yet: `BLESCAN` and `BLECONN` (ble-agent) are the panel half of the planned `panel_ble_*` (below) |
| `neighbours` (ARP sweep of the own subnet) | `cap_neighbours.h`; no plugin may require it yet | none | none yet | none |

## `tcp`: is there a network, and a socket to host:port

IPv4 only, outbound only, no grant: a plugin that requires `tcp` may reach any address its network routes to
(net-scan carries its own scope, NET-2; the capability does not).

| call | parameters | returns |
|---|---|---|
| `cap_tcp_up()` | none | `ESP_OK` an interface holds an address; `ESP_ERR_INVALID_STATE` not yet (boot to association: wait and ask again); anything else, the stack would not start (do not wait) |
| `cap_tcp_resolve(host, out, cap)` | `cap` at least 16 bytes | `ESP_OK` with a dotted quad in `out`; `ESP_ERR_NOT_FOUND` the name does not resolve; `ESP_ERR_INVALID_ARG` a NULL or `cap` < 16; else what `cap_tcp_up()` said |
| `cap_tcp_connect(host, port, timeout_ms)` | `port` 1..65535 (not checked), `timeout_ms` the socket's **receive** timeout | a blocking socket descriptor, or -1 for every failure (no link, no name, refused, unreachable) |
| `cap_tcp_probe(host, port, timeout_ms)` | `timeout_ms` bounds the whole handshake | ms the handshake took (0 for an immediate one), or -1 for every failure |
| `cap_tcp_close(fd)` | `fd` < 0 is ignored | nothing |

- `cap_tcp_connect()`'s `timeout_ms` is not a connect timeout: it is set as `SO_RCVTIMEO` on the socket, and `connect()` itself waits on lwIP's retry schedule, seconds per host that is not there. To bound the wait, `cap_tcp_probe()` first, then connect.
- -1 does not say which failure. To tell "no such name" from "nothing listening", `cap_tcp_resolve()` first.
- `cap_tcp_probe()` times itself with `gettimeofday()`, which SNTP steps: its figure is a hint, and a step back during the
  handshake can make a success negative, so only -1 means failure.
- Every call but `cap_tcp_close()` goes through `cap_tcp_up()`; each change of link state is one `cap.tcp` log line
  (`net link=up addr=...`).

```c
/* Read a short banner from a device on the LAN; every failure named. */
static int read_banner(const char *host, int port, char *out, size_t room)
{
    char address[16];
    esp_err_t named = cap_tcp_resolve(host, address, sizeof address);
    if (named == ESP_ERR_INVALID_STATE) return -EAGAIN;           /* no link yet: try again later */
    if (named == ESP_ERR_NOT_FOUND) return -ENOENT;               /* no such name */
    if (named != ESP_OK) return -EIO;                             /* the IP stack would not start */
    /* One extra handshake, paid only to bound the wait: connect() alone waits on lwIP's retries. */
    if (cap_tcp_probe(address, port, 1500) == -1) return -ECONNREFUSED;  /* not listening, or silent for 1.5 s */
    int fd = cap_tcp_connect(address, port, 2000);                /* reads wait at most 2 s */
    if (fd < 0) return -ECONNREFUSED;
    ssize_t got = recv(fd, out, room - 1, 0);
    cap_tcp_close(fd);
    if (got < 0) return -ETIMEDOUT;
    out[got] = '\0';
    return (int) got;
}
```

## `https`: one request, one response, over `http://` or `https://`

| call | what it is for |
|---|---|
| `cap_https_get(url, buf, cap, &len)`, `cap_https_post(url, content_type, extra_header, body, buf, cap, &len)` | the whole body into a buffer you own, at most `cap - 1` bytes and NUL-terminated, or a refusal: `ESP_ERR_INVALID_SIZE` when it does not fit, its length declared or not; `ESP_FAIL` when it ended before its declared length or last chunk. Never `ESP_OK` with part of a body; on a refusal `buf` holds none and `why` says the bytes |
| `cap_https_get_stream(url, sink, ctx)`, `cap_https_post_stream(...)` | the body to `sink` in pieces of at most 512 bytes, any length |
| `cap_https_get_stream_meta(url, &meta, sink, ctx)` | conditional GET: `If-None-Match` in, status, length and ETag out; `meta.address` connects to an address already checked (SEC-23) |
| `cap_https_kept_for(kept, url)`, `cap_https_kept_close(&kept)` | only with `CAP_HTTPS_KEEPS` (PSRAM): `meta.kept` leaves the connection open in `kept` for the next `get_stream_meta` to the same origin; whether it serves `url`, and closing it (PLG-194). The caller owns `kept`: one task uses it, and closes it |
| `cap_https_request_stream(&request, &reply, sink, ctx)` | any of GET POST PUT DELETE HEAD with up to 8 headers and a binary body; status and content type in `reply` |
| `cap_https_why()` | the mechanism of the last failure (`"name did not resolve, 812ms"`), `""` after a success; valid until the next call |

A sink returns `false` to stop early; the call still answers `ESP_OK`, so a sink that stops because something broke
records that in its own `ctx`.

| code | meaning | what to do |
|---|---|---|
| `ESP_ERR_INVALID_STATE` | no interface holds an address | the one code worth waiting through |
| `ESP_ERR_NOT_FOUND` | the name did not resolve | check the name, the resolver |
| `CAP_HTTPS_ERR_NO_CONNECTION` (0x7002) | no TCP connection to host:port, or (`why` `tcp ok, TLS failed ...`) TCP connected and TLS failed at once | no tcp: the device is off or the port is wrong; tcp ok: an `https://` URL to a plain-HTTP port, or no TLS version or cipher in common |
| `ESP_ERR_TIMEOUT` | TCP connected, the handshake ran out of time | a slow or overloaded peer; retry later |
| `ESP_ERR_NO_MEM` | the client or the handshake could not allocate (`why` has the heap figures), or `why` says the IP stack would not start | free memory before the request; not a network fault, do not wait |
| `ESP_ERR_NOT_ALLOWED` | the certificate was refused (`cert expired`, `cert name mismatch`, `the bundle would not vouch for it (0x3000)`) | a self-signed device: use its `http://` address; there is no way to turn verification off |
| `ESP_ERR_INVALID_SIZE` | the body has more than `cap - 1` bytes, declared or found by reading (buffer calls only; `why` `the answer is over 511 bytes, no length declared`) | stream it, or a larger buffer |
| `ESP_ERR_INVALID_ARG` | `get_stream_meta`: `meta.address` with no plain host in the URL; `request_stream`: a method outside the five, a body on GET or HEAD, more than 8 headers, a bad header, or one of `Host` `Content-Length` `Transfer-Encoding` `Connection`; `why` names it | fix the request |
| `ESP_FAIL` | the exchange broke after the headers, a clean close part way included (`why` `the answer stopped part way, 300 bytes in, errno 0`) | what the sink got is incomplete; a buffer call's `buf` holds nothing |

- With `request_stream` every status, 4xx and 5xx included, is `ESP_OK` with `reply.status` set, and a redirect is returned, never followed.
- Timeouts are 4 s for `http://` and 12 s for `https://`, per phase (connect, then each read), and a failure adds up to
  2.5 s of diagnosis (a resolve and a probe), so a wedged peer holds the runtime's one worker (PLG-31) for up to about
  twice the timeout plus that, and no other plugin runs meanwhile. In a `PANEL_DEV_PYTHON` image `lumilang.http` calls
  cap_https from its own task, and `cap_https_why()` is one buffer: there a `why` read after a failure can be the other
  request's.

```c
/* POST a JSON body and keep the status; the answer streams past without being held. */
static bool count_bytes(const void *data, size_t length, void *context)
{
    (void) data;
    *(size_t *) context += length;
    return true;
}

static esp_err_t toggle_light(const char *token_header_value, int *status)
{
    static const char BODY[] = "{\"entity_id\": \"light.kitchen\"}";
    cap_https_header_t headers[] = {
        { "Content-Type", "application/json" },
        { "Authorization", token_header_value },            /* "Bearer <token>" */
    };
    cap_https_request_t request = {
        .method = "POST", .url = "http://192.168.1.10:8123/api/services/light/toggle",
        .headers = headers, .header_count = 2, .body = BODY, .body_length = sizeof BODY - 1,
    };
    cap_https_reply_t reply;
    size_t received = 0;
    esp_err_t result = cap_https_request_stream(&request, &reply, count_bytes, &received);
    if (result != ESP_OK) ESP_LOGW("light", "toggle failed: %s (%s)", esp_err_to_name(result), cap_https_why());
    *status = reply.status;
    return result;
}
```

A dev Python script reaches `cap_https_request_stream()` through `lumilang.http.request()` (docs/architecture/dev-python-session.md
has its parameters). `Response.read(n)` hands at most 1 KB, `b""` once the body is whole, and raises `OSError` instead
when it is not: `http: the answer stopped part way, ...` (the server cut it), or `http: cut short by a later request()
after N bytes` (one transfer runs at a time, so a new `request()` ends one still running; the N bytes it had received
are read first).

```python
import lumilang
# Read each answer to its end before the next request(); read() raises OSError when a body is not whole.
base = 'http://192.168.1.10:8123'

def body_size(answer):
    size = 0
    while True:
        piece = answer.read(1024)
        if not piece:
            return size
        size += len(piece)

states = lumilang.http.request('GET', base + '/api/states')
print('states', states.status, states.length, body_size(states))
states.close()

first = lumilang.http.request('GET', base + '/api/states')
config = lumilang.http.request('GET', base + '/api/config')   # ends first's transfer
print('config', config.status, body_size(config))
config.close()
try:
    body_size(first)
except OSError as error:
    print('first:', error)
first.close()
```

Against a server whose `/api/states` is 20000 bytes it prints `states 200 20000 20000`, `config 200 14`, then
`first: http: cut short by a later request() after 4096 bytes` (or fewer). `test_cap_python_dev.py` runs this block with
`base` pointed at its loopback server (case `http_example`).

### Waiting without blocking: `asyncio`

| board | Python apps | `asyncio` |
|---|---|---|
| ESP32-S3 with PSRAM, ESP32-P4 | yes | in an app that was allowed the network |
| ESP32-S3 with 4 MB flash and quad PSRAM | without the network | no: `import asyncio` raises ImportError |
| ESP32-C3, ESP32, any board without PSRAM | no: the panel refuses the app, since it "needs the capability 'python', which this panel does not announce" | no |

A panel says what it has: `python` among the `caps` it announces, `python-net` where an app may be allowed the network, and the version
of its Python, `python-1.1`. The script inside a design has no `asyncio` on any board; it is told that async needs the network allowed.

The version is major.minor. The minor rises when something is added, the major only when something an app uses goes away or behaves
differently. A panel with 1.3 runs what was written for 1.0 to 1.3 and refuses an app for 1.4 or for 2.0. Panels that announce no version
have 1.0. Which name came with which version, and whether it needs `python-net`, is in
[names.json](../../plugin/caps/cap_python/names.json).

`python3 plugin/python_names.py app.py` prints what a script needs, and the store adds it to the app's entry by itself. An app you push
yourself (`dn/plug/begin`) names it in `caps`: `["python", "python-net", "python-1.1"]`. A panel with an older version then refuses it with
"needs the capability 'python-1.2', which this panel does not announce: update the panel" instead of storing an app that stops at its first line.

An app runs on an older panel too when it asks first. What stands behind such a question does not raise what the app needs:

```python
import lumilang

NEW = getattr(lumilang, "version", (1, 0)) >= (1, 1)
if NEW:
    lumilang.storage["seen"] = 1
```

`try: import time` with `except ImportError`, `hasattr(lumilang, "storage")` and `getattr(lumilang, "storage", None)` count as well. `async` and
`await` always need 1.1, since an older panel cannot read a script that holds them. The code does not tell it when a guard is spread over
functions, a name is put together at run time, or a method with a common name is called on a value the app was handed. Then the app says it
in its `plugin.json`: `"python": "1.1"`.

- There: `run` at the app's top level, `create_task`, `sleep`, `sleep_ms`, `gather`, `wait_for`, `wait_for_ms`, `Event`, `Lock`, `current_task`, `CancelledError`,
  `TimeoutError`; `async def` handlers for `lumilang.on` and `lumilang.every`; `await lumilang.http.fetch()`.
- Not there: streams and sockets, `ThreadSafeFlag`.
- No `run()` is needed: the panel runs the tasks once the top level is over. In a handler or a task `run()` raises an error that says so.
- A wait that may take too long is `await asyncio.wait_for(work(), seconds)`, which raises `TimeoutError`; `task.cancel()` raises `CancelledError` where the
  task waits, so its `finally` still runs. A pause is 6 days at most.
- Tasks that wait on each other wait for good. Cancelling one of them runs into the time limit and ends the app.
- One step between two `await`s has the time of any handler, 10 s at most; a long computation holds up the app's other tasks, not the screen.
- It is MicroPython's own asyncio, unchanged; wrong use raises MicroPython's own errors. A task that uses `yield` where it means `await` gets a
  TypeError there.
- An app that puts its own queue in asyncio's place and closes a wait in it does not end by itself; Stop ends it.

The date and the time come with the same name (PLG-192): `time.time()` is the Unix second, `time.localtime()` the panel's own time zone with its
summer time, `time.gmtime()` UTC, and `calendar.timegm(fields)` turns a UTC date from a server back into the second. Until the panel knows the
time they count from 1970, so check the year before you show a date.

```python
import time

def show():
    year, month, day, hour, minute = time.localtime()[:5]
    lumilang.set(clock='%02d:%02d' % (hour, minute) if year > 2000 else '--:--')

lumilang.every(1000, show)
```

`datetime` has `date` and `timedelta`, as in Python but for whole days (PLG-208): `date(2027, 1, 4)`, `date.today()`,
`date.fromisoformat('2027-01-04')`, `str(day)`, `day.weekday()`, `day + timedelta(weeks=1)`, `(end - day).days`, and dates compare and sort. There is no
`datetime.datetime`, no hours, no `strftime()`.

What an app should find again after a restart it stores (PLG-206): `lumilang.storage['plan'] = {...}` takes what JSON can hold,
`lumilang.storage.get('plan', default)` gives it back, `del` forgets it. A whole number comes back exact up to 18 digits; a longer one is refused with a `ValueError`, since it would come back rounded. An app has 4,000 bytes under at most 32 names, the names of 1 to 15 bytes included, and only an installed
app has any. Store a value when it has changed, not on a timer: a write past what the flash stands for raises `OSError`, as does a full store, and
the value before it stays. What a power cut or a bad flash page spoiled reads as not there.

An app awaits the same request instead, so that its taps and timers go on meanwhile (PLG-191): `lumilang.http.fetch()` takes
`request()`'s arguments (a body as str or bytes) and gives, once the headers are there, `status`, `length`, `content_type`,
`header(name)`, the body as `await r.text()`, `await r.json()` (16 KB at most), `async for one in r.each(filter)` or `async for chunk in r`,
and `close()` for one not read to its end. Fetches wait their turn; a blocking `request()` still ends whichever transfer runs.
A cancelled or closed fetch is over for the app at once, but the next one starts only when the network call returns: after
4 s (http) or 12 s (https) from a server that sends nothing, and from one that goes on sending a little at a time when 1 KB
or the body is full (7.5 s seen with a body of 10 s). So show the cancel at once and let the next request wait its turn.

`async with lumilang.http.fetch('GET', address) as r:` closes the answer when its block is left, by an error or a cancel too, and `r.raise_for_status()`
raises `lumilang.http.Error` for a status of 400 and more, with the number in `status` (PLG-205). It is an `OSError`, so catch it first where the two differ.

```python
import asyncio

async def refresh():
    while True:
        try:
            r = await lumilang.http.fetch('GET', 'http://192.0.2.7/state')
            lumilang.set(state=(await r.json())['state'])
        except OSError:
            lumilang.set(state='no answer')
        await asyncio.sleep(60)

asyncio.create_task(refresh())
```

A whole app of two buttons, `refresh` and `cancel` on its screen, with the keys `sentence` and `asking`; no timer and no tick
(`test_cap_python_dev.py` runs it, case `async_example`):

```python
# One button asks a web service for a sentence, the other stops that while it runs.
import asyncio

ADDRESS = "https://api.github.com/zen"

request = None                      # the task that asks, while it does


async def refresh():
    global request
    request = asyncio.current_task()
    lumilang.set(asking=1, sentence="Asking ...")
    try:
        answer = await lumilang.http.fetch("GET", ADDRESS, headers={"User-Agent": "lumilang-panel"})
        sentence = await answer.text()
        lumilang.set(sentence=sentence if answer.status == 200 else "Refused")
    except asyncio.CancelledError:
        lumilang.set(sentence="Cancelled")
    except OSError:
        lumilang.set(sentence="No answer")
    finally:
        request = None
        lumilang.set(asking=0)


def cancel():
    if request:
        request.cancel()


lumilang.set(asking=0, sentence="Press Refresh")
lumilang.on("refresh", refresh)     # a second press while it still asks does nothing
lumilang.on("cancel", cancel)
```

`r.each(filter)` reads JSON of any length with a jq filter, one result at a time (PLG-193):

```python
async def read_pulls(r):
    async for pull in r.each('.items[] | {number, title, author: .user.login, labels: [.labels[].name]}'):
        print(pull['number'], pull['title'], pull['author'], pull['labels'])
```

| filter | gives |
|---|---|
| `.total_count`, `."odd key"`, `.["odd key"]` | the value there, None when it is missing or null |
| `.items[]`, `.items[].id`, `.[].id` | one result for each element; for an object, each value |
| `.items[] \| {id, name: .user.login}` | a dict of each |
| `{names: [.labels[].name], open: [.items[] \| {id}]}` | lists in a dict, 4 deep at most |

The results and their order are jq's (`plugin/test/test_cap_python_filter.py` runs both). Any other jq (`.[0]`, `?`, `..`,
functions, sums) is a ValueError before the body is read. A result over 16,384 bytes (text, 16 a value, 48 a list or dict) is
one that names its part. `lumilang.json.stream(filter)` is the same reader for text from elsewhere.
An app written before filters, `lumilang.json.stream(['/items/^/id'])` with its `(index, value, truncated)`, goes on as it is.

A WASM module reaches the buffer calls only, through `cap_https_wasm.h`: `get`/`post` answer a length or a negated
code, `body` copies the answer out, `why` the reason; its header has the argument shapes and bounds (a URL under 160 bytes,
a POST body under 768, an answer under 1024).

## `i2c`: a device on a bus the board lends to plugins

A plugin's manifest grants it one bus and up to 8 addresses (`"hardware": {"i2c": {"bus": 0, "addresses": ["0x44"]}}`,
PLG-104); plugc compiles the grant into the image and `cap_i2c_grant_for("<plugin id>")` hands it back. The bus is an
index into the board file's buses marked `plugins: true` (HW-58). Today those are the M5Dial's Port A and the
DIS03024H's Crowtail port, each bus 0; neither board has PSRAM, so the dev Python session, which needs it, has no
board with a plugin I2C bus.

| call | parameters | returns |
|---|---|---|
| `cap_i2c_open(grant)` | the grant, copied | a handle > 0, or a code |
| `cap_i2c_scan(h, found, room)` | | the count of granted addresses that acknowledge, written to `found`; nothing else is probed |
| `cap_i2c_write(h, addr, data, n, timeout_ms)` | `n` 1..64 | bytes written, or a code |
| `cap_i2c_read(h, addr, data, n, timeout_ms)` | `n` 1..64 | bytes read, or a code |
| `cap_i2c_write_read(h, addr, data, n, reply, reply_n, timeout_ms)` | one transaction, a repeated start between | `reply_n` (or `n` with no reply), or a code |
| `cap_i2c_close(h)` | | 0, or a code |
| `cap_i2c_error_name(code)` | | `"ok"`, `"denied"`, ... |

`timeout_ms` is clamped to 1..25 (the caller may be the UI task); the Python adapter uses 10. Addresses are 7-bit,
0x08..0x77. At most 4 handles are open in the whole image. A stopped plugin, WASM module or script has its handles closed
for it, as does a plugin whose `init()` refuses.

| code | name | meaning |
|---|---|---|
| -1 | `argument` | NULL, a zero-length transfer, an address outside 0x08..0x77 |
| -2 | `no-bus` | the board lends no plugin bus at that index |
| -3 | `denied` | the address is not in the grant, or one of the panel's own parts holds it, or there is no grant |
| -4 | `full` | 4 handles are open in the image |
| -5 | `handle` | not an open handle (the WASM and Python adapters also refuse one opened under another grant) |
| -6 | `size` | over 64 bytes, or more found than `room` |
| -7 | `nack` | no device acknowledged: wrong address, or the device is busy (a sensor still measuring) |
| -8 | `timeout` | |
| -9 | `io` | any other bus failure |

```c
/* An SHT3x at 0x44: single shot, high repeatability, read after it has measured. */
static esp_err_t read_climate(int32_t handle, float *celsius, float *humidity)
{
    static const uint8_t MEASURE[] = { 0x24, 0x00 };
    uint8_t frame[6];
    if (cap_i2c_write(handle, 0x44, MEASURE, sizeof MEASURE, 10) < 0) return ESP_FAIL;
    vTaskDelay(pdMS_TO_TICKS(20));                       /* reading sooner answers CAP_I2C_ERR_NACK */
    int32_t got = cap_i2c_read(handle, 0x44, frame, sizeof frame, 10);
    if (got != (int32_t) sizeof frame) {
        ESP_LOGW("climate", "read: %s", cap_i2c_error_name(got));
        return ESP_FAIL;
    }
    *celsius = -45.0f + 175.0f * (float) (frame[0] << 8 | frame[1]) / 65535.0f;
    *humidity = 100.0f * (float) (frame[3] << 8 | frame[4]) / 65535.0f;
    return ESP_OK;
}
/* handle = cap_i2c_open(cap_i2c_grant_for("my-plugin")); once; the runtime closes it when the plugin stops. */
```

A WASM module: `plugin/plugins/sensor-echo-wasm/sensor.c` is the worked example (open, stage, transfer, take, scan,
close through `cap_i2c_wasm.h`).

## `ble`: who is advertising nearby, and one connection to a peripheral

A scan is passive unless the caller asks for `active`. A passive scan only listens: it sends nothing, so a name a
device keeps for its scan response stays `null`. An active scan sends a scan request to each advertiser that accepts
one and keeps the answer as `response`; it transmits, so every device in range sees the panel asking. Legacy advertising
only (31 bytes; a device that only uses BLE 5 extended advertising is not heard). One scan runs in the image at a
time, for 1 to 30 s; it always ends by itself and its status says why. Its table stays readable until the next scan
starts. Experimental, PLG-109. One connection as a GATT client follows below (PLG-110); not yet: pairing, the
peripheral role, a relay.

Where it exists: a set that composes cap_ble, on an `esp32`, `esp32s3`, `esp32c3`, or an `esp32p4` through its
ESP32-C6 (capability.json `chips`). Such a set gets the NimBLE stack (`sdkconfig.ble`);
no other image carries it. The stack starts on the first scan, not at boot. Three ways in:

- native C: `"requires": [{"cap": "ble", "range": "^0.1.0"}]` and `cap_ble.h`;
- the control channel: compose `ble-agent` (`plugc build launcher ble-agent`), then the `BLESCAN` lines below;
- a dev Python script: `lumilang.ble`, when the dev image's set composes cap_ble (`PANEL_DEV_PYTHON=1 plugc build
  launcher ble-agent --target esp32s3`).

### C

| call | parameters | returns |
|---|---|---|
| `cap_ble_scan_start(&request, owner)` | `duration_ms` 1..30000, `min_rssi` -127..127 (weaker reports are counted, not kept; -127 keeps all), `mode` `CAP_BLE_SCAN_PASSIVE` (0) or `CAP_BLE_SCAN_ACTIVE`; `owner` your plugin id | the scan id > 0, or a code |
| `cap_ble_scan_read(scan, since, out, room, &next)` | `since` 0 the first time, then the `next` it gave | devices that changed after `since`, oldest change first, at most `room`; or a code |
| `cap_ble_scan_status(&status)` | | 0; the latest scan's state and counters |
| `cap_ble_scan_stop(scan, owner)` | | 0 (also for a scan already ended), or a code |
| `cap_ble_release_owner(owner)` | | stops `owner`'s running scan and ends its connection; the runtime calls it when a plugin stops |
| `cap_ble_device_json(device, out, 1536)`, `cap_ble_status_json(status, out, 384)` | | the wire shapes below |
| `cap_ble_advert_parse(bytes, n, &advert)`, `cap_ble_service_name(uuid, n)`, `cap_ble_uuid_text(...)` | | the parser and the names the JSON uses; it reads a `response` too |
| `cap_ble_scan_mode_parse(text)`, `cap_ble_scan_mode_name(mode)` | `"passive"`, `"active"` | the mode, or `argument`; its name |

No call blocks; any task may call. A device changes (gets a new `sequence`) when it is first heard, when its
advertisement or scan response bytes change, or when it advertises a new name; a report that only moves the RSSI updates `rssi`,
`reports` and `last_seen_ms` in place without a new sequence. So reading from `next` is "what is new", and reading
from 0 is "everything, with current RSSI".

### Python (`lumilang.ble`)

| call | returns |
|---|---|
| `lumilang.ble.scan(duration_ms, min_rssi=-127, mode='passive')` | the scan id, or a negative code; `'active'` sends scan requests, any other mode is `argument` |
| `lumilang.ble.read(scan, since=0, limit=8)` | a page: the status dict plus `devices` (up to `limit`, 1..16), `next`, `more`; or a code |
| `lumilang.ble.status()` | the status dict |
| `lumilang.ble.stop(scan)` | 0, or a code |
| `lumilang.ble.error_name(code)` | `"busy"`, ... |

The dicts have the JSON's keys; byte strings (`service_data[].data`, `manufacturer.data`, `advert`, `response`) are `bytes`.
A scan the script leaves running is stopped when the session ends. There is no `sleep`: wait on `lumilang.uptime()`.

```python
import lumilang
# Every advertiser in 8 s, printed as it is first heard or changes; a BTHome sensor's service data shown raw.
s = lumilang.ble.scan(8000, -90)
if s < 0:
    print('no scan:', lumilang.ble.error_name(s))
else:
    since = 0
    while True:
        page = lumilang.ble.read(s, since, 16)
        for d in page['devices']:
            names = [x['name'] or x['uuid'] for x in d['services']]
            print(d['address'], d['address_type'], d['rssi'], d['name'], names)
            for sd in d['service_data']:
                if sd['uuid'] == 'fcd2':
                    print('  BTHome', sd['data'])
        since = page['next']
        if page['state'] == 'ended' and not page['more']:
            break
    print(page['end'], page['device_count'], 'kept,', page['reports_dropped'], 'dropped,', page['reports_weak'], 'weak')
```

The loop polls: each `read()` is cheap, but the spin counts against the run's 60 s of CPU. `test_cap_python_dev.py`
runs this block as it stands here (case `ble_example`).

### Control channel (`BLESCAN`, ble-agent)

| line | answer |
|---|---|
| `BLESCAN START <duration_ms> [min_rssi] [passive\|active]` | `@@BLESCAN {status}` |
| `BLESCAN READ <scan> [since] [limit]` | one `@@BLEDEV {device}` per change (at most `limit`, 1..16, default 8), then `@@BLESCAN {status,"next":N,"more":bool}` |
| `BLESCAN STOP <scan>` | `@@BLESCAN {status}` |
| `BLESCAN STATUS` | `@@BLESCAN {status}` |

A refusal is one line, `@@ERR BLESCAN <code name>: <what to do>`, for example `@@ERR BLESCAN busy: a scan runs; READ
it, wait for its end (remaining_ms), or STOP it`. A mode other than `passive` or `active` is refused by its word:
`@@ERR BLESCAN argument: mode is passive or active, not 'loud'`.

```
> BLESCAN START 10000 -85
@@BLESCAN {"scan":3,"state":"running","end":"","stack_code":0,"duration_ms":10000,"elapsed_ms":0,"remaining_ms":10000,"min_rssi":-85,"mode":"passive","device_count":0,"reports":0,"reports_dropped":0,"reports_weak":0,"head":0}
> BLESCAN READ 3 0 2
@@BLEDEV {"address":"a4:c1:38:01:02:03","address_type":"public","connectable":true,"rssi":-60,"reports":2,"first_seen_ms":1200,"last_seen_ms":1300,"name":"ATC1","name_complete":true,"services":[{"uuid":"181a","name":"Environmental Sensing"}],"services_complete":true,"service_data":[{"uuid":"fcd2","data":"4002c4"}],"manufacturer":null,"tx_power":null,"appearance":null,"flags":6,"unresolved":[],"malformed":false,"advert":"02010603031a180509415443310616d2fc4002c4","response":""}
@@BLEDEV {"address":"5d:11:22:33:44:55","address_type":"random-resolvable",...}
@@BLESCAN {"scan":3,"state":"running",...,"head":5,"next":2,"more":true}
```

### The shapes

A device:

| key | meaning |
|---|---|
| `address`, `address_type` | as printed; `public`, `random-static`, `random-resolvable` (a phone's: it changes about every 15 minutes, so one phone can be several entries), `random-non-resolvable` |
| `connectable` | its advertisement invites a connection |
| `rssi`, `reports`, `first_seen_ms`, `last_seen_ms` | the latest report's dBm (127: the controller gave none), how many reports, ms since the scan began |
| `name`, `name_complete` | the last name any of its advertisements carried, or `null`; a byte that is not UTF-8 reads `?` |
| `services`, `services_complete` | the advertised service UUIDs (`"180f"`, 8 hex digits, or the 36-character form), each with its Bluetooth SIG `name` where this table has it, else `null`; complete when the device said its list is |
| `service_data` | `[{uuid, data}]`, data as hex (`bytes` in Python) |
| `manufacturer` | `{company, data}`: the SIG company identifier as a number (76 is 0x004C, Apple), the rest as hex; or `null` |
| `tx_power`, `appearance`, `flags` | numbers, or `null` when not advertised |
| `unresolved` | the AD types this parser does not read (0x24 is a URI, ...), in order; their bytes are in `advert` |
| `malformed` | an AD length ran past the end: what follows it is only in `advert` |
| `advert` | the latest advertisement, every byte, as hex |
| `response` | the latest scan response, every byte, as hex; `""` unless an active scan got one. Its name is `name`; `cap_ble_advert_parse` reads the rest |

The status:

| key | meaning |
|---|---|
| `scan` | the latest scan's id; 0 before the first |
| `state` | `idle`, `starting` (the stack is syncing with its controller; the first scan after boot spends up to a few hundred ms here), `running`, `ended` |
| `end` | why it ended: `duration`, `stopped`, `stack` (`stack_code` is NimBLE's reason), `no-start` (the stack did not begin within 3 s, or would not start: `stack_code` is the code), `overrun` (the stack did not end it at its duration; it was cancelled a second later) |
| `duration_ms`, `elapsed_ms`, `remaining_ms` | asked for, since the stack began, left (0 once ended) |
| `min_rssi`, `mode` | as asked; `passive` or `active` |
| `device_count`, `reports` | addresses kept (at most 32), advertisements received |
| `reports_dropped` | from new addresses once 32 were kept, or longer than 31 bytes: raise `min_rssi` to keep the nearest |
| `reports_weak` | under `min_rssi` |
| `head` | the newest change's sequence; a cursor at `head` has read everything |

### One connection: discover, read, write, notifications (PLG-110)

The panel connects as a GATT client to one peripheral at a time and only to what a **grant** names: one target and
1 to 4 services. Nothing pairs: a peripheral that needs pairing or encryption is refused by name. A scan and a
connection never run at once. Discovery runs on connect, on its own: every primary service is listed, and the
characteristics of the granted ones (with their client configuration descriptors) are read; nothing outside the grant
is ever discovered, so no call can reach it.

A grant is one text, the same everywhere: `<target>/<uuid>,<uuid>..`

- `target`: an address as printed (`a4:c1:38:01:02:03`), or a name pattern (`ATC_*`; `*` matches any run, no spaces,
  `/` or `,`), matched against the names of the **latest scan**: scan first, then connect. A pattern that matches no
  device is `not-found`, more than one `ambiguous` (then give the address too).
- `uuid`: `180f`, `0000180f`, or the 36-character form. A 16-bit UUID and its 128-bit form on the Bluetooth base are
  the same service.
- Where it comes from: a native plugin's manifest `"hardware": {"ble": {"target": "ATC_*", "services": ["181a"]}}`
  (plugc compiles it in; `cap_ble_grant_for(plugin_id, &grant)`), the dev session's `PYRUN ... ble=ATC_*/181a`, or
  `BLECONN OPEN`'s first argument.

The address type (public or random) comes from the latest scan's entry for that address, else public: scan first
for a device with a random address.

| call | parameters | returns |
|---|---|---|
| `cap_ble_grant_parse(text, owner, &grant)` | the text form above; `owner` your plugin id | 0, or `argument` |
| `cap_ble_connect(&grant, address, timeout_ms)` | `address` NULL (the target) or one a pattern allows, most significant byte first; `timeout_ms` 1..10000 | the connection id > 0, or a code. Connecting and discovery go on after it returns |
| `cap_ble_link_status(&status)` | | the latest connection's state and counters |
| `cap_ble_services_read(c, from, out, room)`, `cap_ble_characteristics_read(c, from, out, room)` | | the listed entries from `from`; `not-ready` while connecting or discovering |
| `cap_ble_value_read(c, handle, owner)` | a characteristic's value handle, as listed | an operation id, or a code |
| `cap_ble_value_write(c, handle, data, n, response, owner)` | at most the MTU less 3, and 128 bytes | an operation id, or a code; without response it is done at once |
| `cap_ble_subscribe(c, handle, mode, owner)` | `CAP_BLE_SUBSCRIBE_NOTIFY`, `_INDICATE` or `_OFF` | an operation id, or a code |
| `cap_ble_operation_result(c, operation, &out)` | the latest operation's id | its state (`pending`, `done`, `failed`), error, ATT error, value |
| `cap_ble_notifications_read(c, since, out, room, &next, &skipped)` | `since` 0, then `next` | notifications after `since`, oldest first |
| `cap_ble_disconnect(c, owner)` | | 0 (also for an ended one), or a code |

One operation runs at a time; it ends `done` or `failed` within 10 s, or the link is dropped and it fails `timeout`.
No call blocks. An owner's stop (`cap_ble_release_owner`) ends its connection.

#### Python

PYRUN carries the grant (`ble=<target>/<uuid>,..`, docs/architecture/dev-python-session.md); without one,
`connect()` answers -9 `not-granted`. These calls wait for the panel's answer (bounded: connect at most 14 s, an
operation 10.5 s, `notifications` its `wait_ms`); PYSTOP still ends the run.

| call | returns |
|---|---|
| `lumilang.ble.connect(address=None, timeout_ms=5000)` | once ready or ended: the connection dict, with `services` (each with its `characteristics`); or a code |
| `lumilang.ble.connection()` | the latest connection's dict |
| `lumilang.ble.read_value(c, handle)` | the operation dict; `value` is `bytes` once `done`; or a code |
| `lumilang.ble.write_value(c, handle, data, response=True)` | the operation dict, or a code |
| `lumilang.ble.subscribe(c, handle, mode='notify')` | `'notify'`, `'indicate'` or `'off'`: the operation dict, or a code |
| `lumilang.ble.notifications(c, since=0, limit=8, wait_ms=0)` | the connection dict plus `notifications` (at most `limit`, 1..16), `next`, `more`, `skipped`; `wait_ms` (0..10000) waits for one after `since` or the end |
| `lumilang.ble.disconnect(c)` | 0, or a code |

A connection the script leaves open is ended when the session ends.

```python
import lumilang
# PYRUN ... ble=ATC_*/181a: find the thermometer, list what it offers, read the temperature
# (sint16, 0.01 degrees), then three notifications of it.
lumilang.ble.scan(3000)
while lumilang.ble.status()['state'] != 'ended':
    pass
c = lumilang.ble.connect()
if isinstance(c, int):
    print('refused:', lumilang.ble.error_name(c))
elif c['state'] != 'ready':
    print('ended:', c['end'], c['stack_code'])
else:
    link = c['connection']
    handle = None
    for service in c['services']:
        print(service['uuid'], service['name'], service['granted'])
        for x in service['characteristics']:
            print(' ', x['handle'], x['uuid'], x['name'], x['properties'])
            if x['uuid'] == '2a6e':
                handle = x['handle']
    r = lumilang.ble.read_value(link, handle)
    if r['state'] == 'done':
        v = r['value']
        print('now', (v[0] | v[1] << 8) / 100)
    else:
        print('read failed:', r['error'], r['att_error'])
    s = lumilang.ble.subscribe(link, handle)
    since = 0
    got = 0
    while s['state'] == 'done' and got < 3:
        page = lumilang.ble.notifications(link, since, 8, 5000)
        for n in page['notifications']:
            v = n['value']
            print('notified', (v[0] | v[1] << 8) / 100)
            got += 1
        since = page['next']
        if page['skipped']:
            print('skipped', page['skipped'])
        if page['state'] == 'ended':
            print('link ended:', page['end'])
            break
    lumilang.ble.disconnect(link)
```

`test_cap_python_dev.py` runs this block as it stands here against the mock GATT server (case `ble_connect_example`).

#### Control channel (`BLECONN`, ble-agent)

| line | answer |
|---|---|
| `BLECONN OPEN <grant> [address] [timeout_ms]` | `@@BLECONN {connection}`, usually `connecting` or already `ready` |
| `BLECONN STATUS` | `@@BLECONN {connection}` |
| `BLECONN GATT <c>` | one `@@BLESVC {service}` per service, one `@@BLECHR {characteristic}` per characteristic, then `@@BLECONN` |
| `BLECONN READ <c> <handle>` | `@@BLEOP {operation}`: `pending` until the peer answers; `BLECONN OP` for its end |
| `BLECONN WRITE <c> <handle> <hex> [noresponse]` | `@@BLEOP {operation}` |
| `BLECONN SUBSCRIBE <c> <handle> notify\|indicate\|off` | `@@BLEOP {operation}` |
| `BLECONN OP <c> <operation>` | `@@BLEOP {operation}` |
| `BLECONN NOTES <c> [since] [limit]` | one `@@BLENOTE {notification}` each (at most `limit`, 1..16, default 8), then `@@BLECONN {connection,"next":N,"more":bool,"skipped":N}` |
| `BLECONN CLOSE <c>` | `@@BLECONN {connection}` |

A refusal is one line, `@@ERR BLECONN <code name>: <what to do>`, for example `@@ERR BLECONN not-found: no device in
the latest scan matches the name pattern: BLESCAN first`.

```
> BLECONN OPEN ATC_*/181a
@@BLECONN {"connection":1,"state":"ready","end":"","stack_code":0,"address":"e1:22:33:44:55:66","address_type":"random-static","mtu":23,"elapsed_ms":180,"service_count":3,"services_unlisted":0,"characteristic_count":2,"characteristics_unlisted":0,"notifications":0,"notifications_dropped":0,"notifications_unknown":0,"head":0,"operation":0,"operation_state":""}
> BLECONN GATT 1
@@BLESVC {"uuid":"1800","name":"GAP","start_handle":1,"end_handle":5,"granted":false}
@@BLESVC {"uuid":"181a","name":"Environmental Sensing","start_handle":6,"end_handle":12,"granted":true}
@@BLECHR {"service":"181a","uuid":"2a6e","name":"Temperature","handle":8,"properties":["read","notify"],"subscribable":true,"subscribed":"off"}
@@BLECONN {"connection":1,"state":"ready",...}
> BLECONN READ 1 8
@@BLEOP {"operation":1,"kind":"read","state":"done","error":"","att_error":0,"att_error_name":"","handle":8,"elapsed_ms":40,"length":2,"truncated":false,"value":"3408"}
```

#### The shapes

A connection:

| key | meaning |
|---|---|
| `connection` | its id, 0 before the first |
| `state` | `idle`, `connecting`, `discovering` (services and characteristics being read), `ready`, `ended` |
| `end` | why it ended: `requested` (you, or the owner stopped), `connect-timeout`, `connect-failed` (`stack_code` the stack's), `peer` (the device closed it), `link-lost` (out of range or powered off: the supervision timeout), `pairing-required` (the device closed it for authentication), `timeout` (an operation or discovery had no answer within 10 s, so the panel dropped the link), `discovery-failed`, `stack` |
| `stack_code` | the HCI disconnect reason (8 supervision timeout, 0x13 the peer ended it, 5 authentication failure), or the stack's code |
| `address`, `address_type`, `mtu` | the peer; a write carries at most `mtu` - 3 bytes |
| `elapsed_ms` | since the connect was asked for |
| `service_count`, `services_unlisted`, `characteristic_count`, `characteristics_unlisted` | listed (at most 16 services, 32 characteristics of the granted services), and how many more there were |
| `notifications`, `notifications_dropped`, `notifications_unknown`, `head` | received; overwritten unread in the 16-entry ring; from a handle no listed characteristic has; the newest's sequence |
| `operation`, `operation_state` | the latest operation's id and state |

A service: `uuid`, `name` (the Bluetooth SIG name, or `null`), `start_handle`, `end_handle`, `granted`. A
characteristic: `service` (its service's UUID), `uuid`, `name`, `handle` (what READ, WRITE and SUBSCRIBE name),
`properties` (`read`, `write`, `write-no-response`, `notify`, `indicate`, `broadcast`, `signed-write`, `extended`),
`subscribable` (it has a configuration descriptor), `subscribed` (`off`, `notify`, `indicate`).

An operation: `operation`, `kind` (`read`, `write`, `subscribe`), `state`, `error` (a code name, `""` when none),
`att_error` and `att_error_name` (the peer's ATT error: `read-not-permitted`, `insufficient-authentication`, ...),
`handle`, `elapsed_ms`, `length` (a read's whole length), `truncated` (more than 128 bytes: the first 128 are in
`value`), `value` (hex; `bytes` in Python; `null` until a read is done).

A notification: `sequence`, `handle`, `kind` (`notify` or `indicate`), `at_ms` (since the connect), `length`,
`truncated`, `value`.

Names come from two tables in cap_ble.c, both from the Bluetooth SIG Assigned Numbers 16-bit UUID lists: the GATT
Service list (plus a few member services) and the GATT Characteristic list (the ones a home's sensors, wearables and
input devices carry). A UUID they do not hold is `null`, never a guess.

Every code `ble` answers:

| code | name | meaning, and what to do |
|---|---|---|
| -1 | `argument` | a value out of its range, a grant that does not parse, a cursor past the head |
| -2 | `no-radio` | the BLE stack would not start (no controller, no memory for it; always under QEMU); the log line `cap.ble` says which |
| -3 | `busy` | a scan or a connection is live, or an operation is pending: read it, wait for its end, or stop yours |
| -4 | `scan` | not the latest scan id |
| -5 | `denied` | another owner's scan or connection |
| -6 | `no-memory` | no room for the table |
| -7 | `stack` | the stack refused to begin; try again |
| -8 | `size` | the caller's buffer is too small (C only) |
| -9 | `not-granted` | the target is outside the grant, its scanned name does not match, or there is no grant |
| -10 | `not-found` | the name pattern matches no device in the latest scan: scan, then connect |
| -11 | `ambiguous` | it matches more than one: give the address |
| -12 | `connection` | not the latest connection, or it ended (its status says why); a pending operation fails with it when the link ends |
| -13 | `handle` | not the value handle of a listed characteristic (a service outside the grant is never listed) |
| -14 | `not-permitted` | the characteristic's properties do not allow it, or it has no configuration descriptor to subscribe with |
| -15 | `att` | the peer answered an ATT error: `att_error` |
| -16 | `pairing-required` | the peer wants authentication or authorization (ATT 0x05, 0x08), which needs pairing: this panel does not pair |
| -17 | `encryption-required` | the peer wants an encrypted link (ATT 0x0F, 0x0C), which needs pairing |
| -18 | `timeout` | no answer within 10 s; the link was dropped |
| -19 | `too-long` | a write over the MTU less 3, or over 128 bytes |
| -20 | `not-ready` | still connecting or discovering: wait for `ready` |

The panel is built without NimBLE's security manager, so it cannot tell whether a peripheral asked for LE Secure
Connections or legacy pairing; what it sees is the ATT error or the link ended for authentication, both named above.

### MCP tools (planned: lumilang-mcp has none yet)

`panel_ctrl` can carry `BLESCAN` and `BLECONN` once its verb list names them. The dedicated tools are these, each a
thin wrapper over the lines above with the same JSON; a refusal is the code name and the advice line:

| tool | parameters | answers, from |
|---|---|---|
| `panel_ble_scan_start` | `panel, duration_ms, min_rssi?` | the scan status (`BLESCAN START`) |
| `panel_ble_scan_read` | `panel, scan, since?, limit?, wait_ms?` | `{status..., devices, next, more}` (`BLESCAN READ`); `wait_ms` (0..20000) waits until something changed after `since` or the scan ended |
| `panel_ble_scan_stop` | `panel, scan` | the scan status (`BLESCAN STOP`) |
| `panel_ble_connect` | `panel, grant, address?, timeout_ms?` | the connection with `services`, each with its `characteristics` (`BLECONN OPEN`, then `STATUS` until ready or ended, then `GATT`) |
| `panel_ble_status` | `panel` | the connection (`BLECONN STATUS`) |
| `panel_ble_read` | `panel, connection, handle` | the operation, waited for (`BLECONN READ`, then `OP` until it is not `pending`) |
| `panel_ble_write` | `panel, connection, handle, value_hex, response?` | the operation, waited for (`BLECONN WRITE`) |
| `panel_ble_subscribe` | `panel, connection, handle, mode` | the operation, waited for (`BLECONN SUBSCRIBE`) |
| `panel_ble_notifications` | `panel, connection, since?, limit?, wait_ms?` | `{connection..., notifications, next, more, skipped}` (`BLECONN NOTES`); `wait_ms` (0..20000) waits for one after `since` or the end: the cursor long poll `panel_py_console` uses |
| `panel_ble_disconnect` | `panel, connection` | the connection (`BLECONN CLOSE`) |

Call the reading tools from `next` until `more` is false; `skipped` and `notifications_dropped` say what was lost.

## `neighbours`: who answers on the panel's own network

An ARP sweep of the subnet the panel is on, and a connect-and-close of eight ports on each host that answered.
Experimental, NET-8. It is the one capability on this page that sends to other devices
without being asked to by name, so it is narrow by construction:

- **No target and no port.** The subnet is the default interface's own address ANDed with its mask, and the ports
  are 80, 443, 631, 1883, 8080, 8123, 9100 and 22. Neither can be passed, so neither can be aimed elsewhere.
- **Own subnet, a /24 at widest.** A wider one is refused by name (`subnet-too-wide`). ARP does not route, so a
  sweep cannot leave the segment either.
- **Ports only where ARP answered.** A host that did not answer is never connected to. A check connects and closes:
  no byte is read or written, so there is no banner.
- **Bounded.** At most 64 hosts are kept (the rest are counted in `dropped`), a sweep ends by itself within 60 s,
  one runs at a time, at least 5 minutes apart, and 6 in a boot.
- **Visible.** The console strip shows the subnet and progress while it runs and the result after. One log line at
  begin, end and refusal carries the subnet, counts and sweep id (the same refusal again within 5 s is counted, not
  written). A MAC address goes to the sweep's owner and to no log.

It is not a scanner and is not meant to be hidden: the pacing keeps the load low and does nothing to avoid
notice (NET-2). Network monitors that watch ARP (arpwatch, Zeek) or count connections across hosts (Suricata,
Snort) will see it. Use it on a network you own. Refusing anything wider than a /24 rules out most office networks.

Where it exists: a set that composes cap_neighbours, on any image whose default interface does ARP (Wi-Fi station,
Ethernet, on every chip). No store set does, and a plugin cannot `require` it until the SEC-3 grant exists (plugc
`REACH` is `lan`); the first caller is the dev Python session, under a per-run grant.

### C

| call | parameters | returns |
|---|---|---|
| `cap_neighbours_sweep_start(check_ports, owner)` | `check_ports` also checks the eight ports of each host that answered; `owner` your plugin id | the sweep id > 0, or a refusal |
| `cap_neighbours_status(&status)` | | 0; the latest sweep's state, counters and the seconds until another may start |
| `cap_neighbours_read(sweep, cursor, &entry, owner)` | `cursor` 0, then the last one read plus 1 | 1 and the entry, 0 when there is none yet at `cursor`, or a refusal |
| `cap_neighbours_stop(sweep, owner)` | | 0 (also for a sweep already ended); the sweep ends within about half a second |
| `cap_neighbours_release_owner(owner)` | | stops `owner`'s running sweep; the runtime calls it when a plugin or script stops |
| `cap_neighbours_port(index)` | 0..7 | the port at that place in the list, which is the order of `open_ports`' bits |

No call blocks; any task may call. The entries stay readable until the next sweep starts; only the sweep's owner
reads them. Read from 0 again to see the ports a sweep has checked since.

### Refusals

Every refusal comes before a packet is sent and does not count against the budget. It is a negative code.

| code | name | when | what to do |
|---|---|---|---|
| -1 | `argument` | no owner, an empty or over-long one, no room, a cursor past the table | fix the call |
| -2 | `not-granted` | a script has no `neighbours=own` grant (answered by the Python adapter, never by the core) | run under the grant |
| -3 | `busy` | a sweep is running | read it, or stop it |
| -4 | `cooldown` | the last sweep ended less than 5 minutes ago | `status.cooldown_ms` says how long to wait |
| -5 | `budget` | six sweeps have started since boot | reboot |
| -6 | `no-address` | the default interface holds no address, or a mask with a hole in it | wait for the lease |
| -7 | `subnet-too-wide` | the prefix is shorter than /24 | none: this is the limit, not a fault |
| -8 | `not-arp` | the default interface does no ARP | none |
| -9 | `no-memory` | no room for the 64-host table or for the sweep's task | free memory |
| -10 | `denied` | another owner's sweep | none |
| -11 | `sweep` | not the latest sweep, or none yet | start one |

A /31 or /32 has no neighbours to ask: the sweep ends `done` with nothing asked, and counts.

### The shapes

The status:

| key | meaning |
|---|---|
| `sweep`, `state` | the latest sweep's id, 0 before the first; `idle`, `running`, `ended` |
| `end` | why it ended: `done`, `deadline` (60 s; `total - asked` addresses and `ports_unchecked` hosts were left), `stopped`, `link-lost` (the address changed or went, or the interface stopped sending) |
| `network`, `prefix`, `check_ports` | the subnet swept, its length (24..32), whether ports were asked for |
| `total`, `asked` | addresses to ask (the subnet less its network, broadcast and the panel's own) and requests sent: one per address, no retry |
| `answered`, `kept`, `dropped` | addresses that answered; kept in the table (at most 64); answered after it was full |
| `ports_unchecked` | kept hosts whose ports were not all tried; every one of them when a sweep ended before the ports phase |
| `elapsed_ms`, `sweeps_left`, `cooldown_ms` | its length; of 6; until the next may start, 0 when it may |

An entry: `ipv4`, `mac` (most significant byte first), `mac_locally_administered` (a randomised or virtual address, as
a phone gives to each network: not a vendor's), `ports_checked` (all eight were tried), `open_ports` (bit n: the port
at place n of the list accepted a connection).

### What a sweep costs, and what it cannot see

A /24 takes about 29 s: one ARP request every 50 ms, in batches of 8, each batch read 500 ms after its last request
(lwIP's table holds 10 entries, `ARP_TABLE_SIZE` in IDF v6.1, so a batch is read before the next and no answer is recycled
unread; the older entries, the gateway's and the broker's among them, can be recycled by the answers and are asked
again by the next packet that needs them). Port checks follow,
one at a time, 400 ms at most and 20 ms apart, and share the 60 s deadline: a host that drops packets instead of
refusing costs 3.4 s.

It reads lwIP's table, so it sees only what the stack holds. A host that was in the table in the last 5 minutes is
reported though it has since left. A network that isolates its clients, or answers ARP for every address on their behalf (proxy ARP), shows
the gateway only, or every address. A host that does not answer ARP is not listed, whatever its ports do.
