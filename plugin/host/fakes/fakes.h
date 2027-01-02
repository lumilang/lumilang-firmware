#pragma once
/* @req PLG-21
 *
 * Programmable test doubles for the capabilities.
 *
 * Four properties, and the fourth is the one that makes the other three worth
 * anything.
 *
 *   scriptable      a test says what a call returns before it happens, from a
 *                   literal or from a fixture on disk
 *   recording       a test asserts what the plugin *did* - which URLs, in
 *                   which order, with which headers, and above all with which
 *                   body
 *   fault-injecting a test can produce the answers nobody writes a happy path
 *                   for: a response that does not fit, a refused connection, a
 *                   timeout, a truncated document, a fault envelope, an empty
 *                   body
 *   faithful        the double refuses where the real capability refuses, with
 *                   the same value, at the same boundary
 *
 * The fourth is not a nicety. cap_https_get *refuses* a response larger than
 * the caller's buffer - ESP_ERR_INVALID_SIZE, deliberately, because "a
 * truncated XML document parses to nonsense and nobody notices for a week". A
 * double that truncated where the real one refuses would make every plugin's
 * overflow path pass on the host and fail on the device, and the harness would
 * have become a machine for manufacturing false confidence. Each double
 * carries a `@mirrors` block naming the file it copied its refusals from and
 * listing them one by one; plugin/host/contract/cap_contract.c asserts them
 * against whichever implementation it is linked to, doubles here and the real
 * capabilities on the device.
 *
 * Two of the seven are not models at all. `control` and `store` are pure logic
 * with the platform at the leaf, so the harness compiles
 * plugin/caps/cap_control/cap_control.c and cap_store.c *unchanged* and
 * replaces only what they delegate to. Their behaviour under test is not a
 * model of the capability, it is the capability.
 *
 * Everything refuses by default. An unprogrammed fetch fails, an unprogrammed
 * port is closed, an unprogrammed search finds nothing. A test that means to
 * exercise a success path has to say so, which leaves the refusal paths -
 * the ones nobody writes a test for - running by default.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

/* Put every double back to its refusing default, and forget every recording.
 * Call it between cases. It does not clear cap_control's verb registry: the
 * real capability has no way to unregister and neither does this. */
void fake_reset_all(void);

/* One capability at a time, for a test - or a contract case - that wants to
 * rearrange the world without disturbing the rest of it. Each is weak, so a
 * set that does not carry the capability still links. */
void fake_control_reset(void);
void fake_tcp_reset(void);
void fake_network_reset(void);
void fake_https_reset(void);
void fake_store_reset(void);
void fake_plugins_reset(void);
void fake_captime_reset(void);
void fake_ident_reset(void);
void fake_ssdp_reset(void);
void fake_tls_reset(void);
void fake_wasm_reset(void);
void fake_mqtt_reset(void);
void fake_i2c_reset(void);
void fake_uart_reset(void);
void fake_ble_reset(void);
void fake_neighbours_reset(void);

/* Where fake_*_fixture() looks. Defaults to $FIXTURES, then to
 * plugin/host/fixtures. A test that hands a double a captured SOAP response
 * is what makes "tested against the reference implementation" executable
 * rather than aspirational (PLG-20). */
void fake_fixture_root(const char *dir);
const char *fake_fixture_dir(void);

/* ------------------------------------------------------- control (the real
 * capability, with the console recorded)                                    */

int         fake_control_note_count(void);
const char *fake_control_note_at(int i);
const char *fake_control_last_note(void);
void        fake_control_forget_notes(void);
/* Push a line in, as the device's control channel does. Returns whether a
 * registered handler claimed it - which is the same prefix rule the real
 * capability applies, because it is the real capability applying it. */
bool        fake_control_feed(const char *line);

/* ---------------------------------------------- store (the real capability,
 * with a scriptable panel behind it)                                        */

/* By default nothing is registered, which is what an image composed with the
 * store capability and an application that forgot to call cap_store_provide()
 * actually looks like: an empty origin and a refused follow. Call this to be
 * the application. */
void fake_store_provide_defaults(void);
void fake_store_set_origin(const char *url);
void fake_store_set_channel(const char *channel);
void fake_store_set_set(const char *set_id);
/* Refuse the next follow with this reason, as store_url.c's rules would. */
void fake_store_refuse_follow(const char *why);
const char *fake_store_followed(void);
int         fake_store_follow_count(void);

/* -------------------------------------------- plugins (the real capability,
 * with a scriptable board behind it)                                        */

/* By default nothing is registered, which is what an image composed with the
 * `plugins` capability on a panel that carries no plugin-push receiver looks
 * like: unavailable, an empty list, and a refusal with a sentence. Call this
 * to be the board. @req PLG-77 */
void fake_plugins_provide_defaults(void);
/* Put a module on this board's persistent storage, as a push would have. */
void fake_plugins_hold(const char *id, const char *version, uint32_t length);
/* Move the outstanding request on: "waiting", "arriving" (with the receiver's
 * byte counters), "installed", "unanswered" - the seam's own words, passed
 * through unchecked so a test can hand a screen one it does not know. */
void fake_plugins_request_state(const char *state, uint32_t written, uint32_t total);
void fake_plugins_refuse_request(const char *why);
void fake_plugins_refuse_remove(const char *why);
const char *fake_plugins_last_request(void);
const char *fake_plugins_last_remove(void);
int         fake_plugins_request_count(void);
int         fake_plugins_remove_count(void);
void fake_plugins_refuse_install(const char *why);   /* @req PLG-107: the installer refuses, with this sentence */
const char *fake_plugins_last_install(void);
int         fake_plugins_install_count(void);
void        fake_plugins_announce(const char *names);              /* the capability names this panel announces */
void        fake_plugins_serve(uint32_t bytes, const char *sha256); /* the app file the store really holds */
const char *fake_plugins_last_install_url(void);
const char *fake_plugins_last_install_sha256(void);
const char *fake_plugins_last_install_caps(void);
uint32_t    fake_plugins_last_install_bytes(void);
const char *fake_plugins_put_text(void);   /* @req PLG-186: the last local upload, and its kind */
const char *fake_plugins_put_kind(void);

/* ----------------------------------------------- time (the real capability,
 * with a scriptable panel behind it)                                        */

/* By default nothing is registered, which is what an image composed with the
 * time capability and an application that forgot to call cap_time_provide()
 * looks like: CAP_TIME_UNASKED, a refused cap_time_now(), an empty
 * cap_time_format() and ESP_ERR_INVALID_STATE from cap_time_sync(). These
 * three are how a test stops being in that state, one per state of the
 * capability.
 *
 * `fake_captime_` and not `fake_time_`, because plugin/host/platform/
 * fake_time.c already owns that prefix for the OS tier's clock and both are
 * linked into an OS-tier build carrying this capability. */
void fake_captime_provide_defaults(void);   /* registered, has not asked */
void fake_captime_waiting(void);            /* asked, no answer */
void fake_captime_answers(int64_t unix_seconds);   /* answered, at this instant */
int  fake_captime_sync_count(void);
void fake_captime_provide_zone(void);       /* a zone setter that records (1.1) */
const char *fake_captime_zone(void);        /* the last zone it was given, "" for none */
void fake_captime_provide_server(void);     /* a server-time setter that records (1.2) */
int64_t fake_captime_server_seconds(void);  /* the last server time it took, s; 0 for none */

/* ----------------------------------------------- ident (the real capability,
 * over an in-memory key store) */

void fake_ident_set_sig(const uint8_t sig[64]);   /* what the next signatures are (r||s) */
void fake_ident_keystore(bool on);                /* the key is never in RAM: no key DER to hand over */
int  fake_ident_made(void);                       /* keys generated */
int  fake_ident_signs(void);                      /* signatures made */
void fake_ident_pub_fails(esp_err_t e);           /* reading the key answers e; ESP_OK restores */
int  fake_ident_wipes(void);
const uint8_t *fake_ident_pub(void);
void fake_ident_set_pub(const uint8_t pub[65]);   /* the stored key is this public point (a known-answer test) */
bool fake_ident_holds(const void *needle, size_t n);   /* any stored byte run equals this */
size_t fake_ident_issue(uint8_t *out, size_t cap);     /* a certificate for the current key */
#define FAKE_IDENT_ID "5cd252fb0ce8932436faf8ccd1040981"
void fake_ident_provision(void);                  /* a key already made, as on every boot after the first: FAKE_IDENT_ID */

/* -------------------------------------------------------------------- tcp */

/* What cap_tcp_up() answers from now on. ESP_ERR_INVALID_STATE is the panel
 * that has not associated yet; ESP_OK gives the link back. Not sticky in
 * either direction, because the real one no longer latches. */
void fake_tcp_set_up(esp_err_t err);
void fake_tcp_listen(const char *host, int port);
/* What a name resolves to. A host with a listener already resolves to itself,
 * so this is only needed when a test cares that the name and the address are
 * different things - which is the case a captive portal produces. */
void fake_tcp_resolves(const char *host, const char *addr);
/* A name that answers `first` once and `then` from the next lookup on: DNS rebinding. */
void fake_tcp_rebinds(const char *host, const char *first, const char *then);
int  fake_tcp_resolve_count(void);
/* How long a probe of this host:port takes to answer, in milliseconds. The
 * real capability returns the measured round trip, and a plugin that averages
 * it needs more than zero to average. */
void fake_tcp_latency(int ms);
int  fake_tcp_probe_count(void);
/* How many times the link was asked about. A caller that consults it once and
 * remembers the answer is the bug this counts. */
int  fake_tcp_up_count(void);
int  fake_tcp_connect_count(void);
int  fake_tcp_open_fds(void);             /* connects that were never closed */
const char *fake_tcp_last_host(void);
int  fake_tcp_last_port(void);

/* ------------------------------------------------------------------ https */

/* Answer any URL containing `match`. Later rules win, so a test can set a
 * general answer and then override one URL. */
void fake_https_reply(const char *match, const char *body);
/* The same, from a file under the fixture root. */
void fake_https_fixture(const char *match, const char *file);
/* Fail with this code. The capability tells five failures apart that
 * esp_http_client reports as one, so the code is the interesting part:
 * ESP_ERR_NOT_FOUND for a name that does not resolve, ESP_ERR_HTTP_CONNECT
 * for a TCP connection that never completed, ESP_ERR_TIMEOUT for a handshake
 * that ran out of time, ESP_ERR_NO_MEM for one that could not allocate,
 * ESP_ERR_NOT_ALLOWED for a certificate the bundle would not vouch for, and
 * ESP_FAIL for a read that died mid-response. */
void fake_https_fail(const char *match, esp_err_t err);
/* The same, plus what cap_https_why() answers afterwards. The real capability
 * measures that - milliseconds, free heap, verify flags - and a double cannot
 * measure anything, so the test supplies what the device would have found. */
void fake_https_fail_why(const char *match, esp_err_t err, const char *why);
/* Answer with a body of `n` bytes of 'x'. The way to drive a caller's buffer
 * over its edge without writing the bytes out in a test. */
void fake_https_reply_of_size(const char *match, size_t n);
/* issue #488. The peer closes the socket cleanly after `n` bytes of the rule
 * just programmed (by any of the three calls above): a streaming sink is
 * handed that prefix and the call then answers ESP_FAIL. Not
 * fake_https_fail() - this is the case where nothing visibly goes wrong, and
 * only the capability asking esp_http_client_is_complete_data_received()
 * tells the two apart. `n` at or past the body's length is not a cut. */
void fake_https_truncate_after(size_t n);
/* @req PLG-58. How many bytes cap_https_get_stream()/post_stream() hand the
 * sink per call against this fake, from here until fake_https_reset() or
 * the next call to this. 0 (the reset default) means the whole body in one
 * call; a small number is how a test proves its own chunk-boundary handling
 * without a real socket - json_stream_feed()'s own boundary-split cases are
 * proven directly against jsonsl in plugin/test/test_json_stream.c, and this
 * is what a caller composing cap_https with it (plugin/plugins/https-json)
 * uses to prove the composition, not the parser, end to end. */
void fake_https_stream_chunk_size(size_t n);
/* PLG-58. The rule just programmed answers with this ETag, and a request
 * whose If-None-Match equals it gets a 304 with no body; or with `status`.
 * fake_https_last_header() then holds the If-None-Match line sent. */
void fake_https_etag(const char *etag);
void fake_https_status(int status);
void fake_https_retry_after(int seconds);   /* the rule just programmed answers with Retry-After */

/* NET-5. The rule just programmed answers with this Content-Type, and fake_https_last_request_headers() holds the headers
 * the last cap_https_request_stream() sent, "Name: value\n" each. */
void fake_https_content_type(const char *type);
const char *fake_https_last_request_headers(void);

int         fake_https_call_count(void);
const char *fake_https_url_at(int i);      /* in the order they were asked */
const char *fake_https_last_url(void);
const char *fake_https_last_method(void);  /* "GET", "POST", or what a request_stream() named */
const char *fake_https_last_content_type(void);
const char *fake_https_last_header(void);  /* the one extra header, verbatim */
/* The address the last conditional GET connected to: the caller's pinned one, else what its name resolves to now. */
const char *fake_https_last_address(void);
int  fake_https_links_opened(void);   /* connections made for a caller that keeps one; an answer over an open one makes none */
bool fake_https_link_open(void);     /* whether one is open now */
/* What the plugin actually sent. cap_https shipped for months posting every
 * body with Content-Length: 0, and it was a double that read this that found
 * it. A test that asserts on a request without asserting on its body is a
 * test that would have passed all the way through that bug. */
const char *fake_https_last_body(void);
size_t      fake_https_last_body_len(void);

/* ------------------------------------------------------------------- keep */

/* Starts empty: every get misses, as it would on a panel that has never run
 * this plugin. Seed it to test a panel that already remembers something. */
void fake_keep_seed(const char *plugin, const char *key, const char *value);
void fake_keep_seed_secret(const char *plugin, const char *key, const char *value);
/* What the plugin kept, secrets included - so a test can assert both that a
 * token was stored and that it was stored as a secret. NULL if absent. */
const char *fake_keep_peek(const char *plugin, const char *key, bool *is_secret);
/* Occupy the plugin's allowance down to `spare` bytes, to watch it be
 * refused rather than reason about when it would be. */
void fake_keep_fill(const char *plugin, size_t spare);

/* ------------------------------------------------------------------- ssdp */

void fake_ssdp_add_hit(const char *location, const char *usn);
/* A responder whose reply carries no LOCATION header. The real capability
 * skips it entirely - it is not a hit and the callback never sees it. */
void fake_ssdp_add_headerless(void);
void fake_ssdp_fail(esp_err_t err);
int  fake_ssdp_search_count(void);
const char *fake_ssdp_last_st(void);
int  fake_ssdp_last_timeout_ms(void);

/* -------------------------------------------------------------------- tls */

void fake_tls_allow(const char *host);
void fake_tls_feed(const char *bytes);     /* what reads will return, in order */
void fake_tls_fail_write(void);            /* the next write returns -1 */
const char *fake_tls_written(void);
int  fake_tls_open_conns(void);
int  fake_tls_last_port(void);

/* ------------------------------------------------------------------- wasm */

void fake_wasm_set_up(esp_err_t err);
void fake_wasm_answer(const char *fn, int32_t result);   /* an i32 export's result */
void fake_wasm_text(const char *fn, const char *text);   /* what view() hands back */
void fake_wasm_compute(const char *fn, int32_t (*f)(int32_t, int32_t));
void fake_wasm_trap(const char *fn);      /* calling it faults the app, for good */
int  fake_wasm_call_count(void);
int  fake_wasm_open_apps(void);           /* still open: a module leak, counted */
const char *fake_wasm_last_text(void);    /* the last verb sent in, or NULL */
int32_t fake_wasm_last_a(void);           /* and the last two integers, because a */
int32_t fake_wasm_last_b(void);           /* double that ignores them models nothing */
int  fake_wasm_imports(void);             /* how wide the import surface was made */

/* -------------------------------------------------------------------- wol */

void fake_wol_set_up(esp_err_t err);      /* ESP_OK, or the failure to report */
int  fake_wol_send_count(void);
const char *fake_wol_last_mac(void);      /* "aa:bb:..", NULL before the first */
const char *fake_wol_last_ip(void);       /* the unicast copy's target, or NULL */

/* ---------------------------------------------------------------- network */

void fake_network_self(const char *address, const char *mask, const char *gateway, const char *interface);

/* -------------------------------------------------------------- websocket */

/* FAKES_HAVE_WS: the build's -D for a set whose include path has cap_ws.h (harness.py fake_flags()); fake_reset.c's weak resets keep the rest compiling. */
#ifdef FAKES_HAVE_WS
#include "cap_ws.h"
/* Declare a host:port that will accept an upgrade. Everything else refuses. */
void fake_ws_listen(const char *host, int port);
void fake_ws_fail(cap_ws_err_t why);
void fake_ws_set_cert(const uint8_t cert[32]);   /* what the peer presents */
void fake_ws_feed(const char *text);             /* queue one message in */
int  fake_ws_sent_count(void);
const char *fake_ws_sent_at(int i);
const char *fake_ws_last_sent(void);
#endif

/* -------------------------------------------------------------------- mqtt
 *
 * Not a capability - mqtt-link declares `mqtt_client.h` directly in its
 * `uses` list, and its own manifest says why: one consumer, and cap_mqtt is
 * what the day a second one shows up would be called. So this double lives
 * one level down, the way PLAB-16's platform doubles do: a real header
 * (plugin/host/shim/mqtt_client.h) a plugin includes unchanged, with the
 * double behind it in plugin/host/fakes/fake_esp_mqtt.c. Linked in only when
 * a set composes mqtt-link (harness.py's component_parts()), the same as
 * cJSON.c for a `json`-requiring plugin. */

void fake_mqtt_init_fail(bool fail);          /* esp_mqtt_client_init() -> NULL */
void fake_mqtt_register_fail(esp_err_t err);  /* esp_mqtt_client_register_event() */
/* The next `times` esp_mqtt_client_start() calls fail with `err`
 * (ESP_OK is treated as ESP_FAIL - a "successful failure" is not a case a
 * caller can act on); 0 stops failing. This is what lets a test drive
 * DEV-13's wait_for_link() retry loop the way the incident that wrote it
 * needed to: a link that is up but a client that will not start. */
void fake_mqtt_start_fail(int times, esp_err_t err);

int  fake_mqtt_init_calls(void);
int  fake_mqtt_start_calls(void);
int  fake_mqtt_register_calls(void);
int  fake_mqtt_destroy_calls(void);
int  fake_mqtt_live_clients(void);            /* nonzero: a client leaked */
const char *fake_mqtt_last_uri(void);         /* what the last client dialled */
const char *fake_mqtt_last_username(void);    /* and as whom ("" if none) */
const char *fake_mqtt_last_client_id(void);   /* under which session name */
const char *fake_mqtt_last_common_name(void); /* name it verifies ("" if none) */
bool   fake_mqtt_last_had_password(void);
size_t fake_mqtt_last_cert(const uint8_t **p); /* the client certificate it was given (DER), or 0 */
size_t fake_mqtt_last_key(const uint8_t **p);  /* and the key */
struct mbedtls_ssl_config;
esp_err_t fake_mqtt_tls_conf(struct mbedtls_ssl_config *conf);   /* run the last client's esp-tls hook on conf */
bool   fake_mqtt_last_ca_buf(void);               /* it also passed a CA buffer, which that hook overrides */

void fake_mqtt_watch(const char *id);         /* from now on a client id, will, subscribe or publish not under disp/<id>/ is a stray */
int  fake_mqtt_strays(void);
const char *fake_mqtt_first_stray(void);      /* the first stray's value ("" if none) */
int  fake_mqtt_publish_count(void);
const char *fake_mqtt_publish_back(int back, const char **topic);   /* `back` before the newest (0: newest), or NULL */
void fake_mqtt_hold_lock_ms(int ms);          /* esp-mqtt's task holds its API lock this long: other callers wait it out */
long fake_mqtt_lock_waited_ms(void);          /* harness time callers outside an event spent waiting for it */
const char *fake_mqtt_last_publish_topic(void);
const char *fake_mqtt_last_publish_payload(void);
int  fake_mqtt_last_publish_qos(void);
int  fake_mqtt_last_publish_retain(void);
/* The last payload published to `topic` among the last eight, or NULL. */
const char *fake_mqtt_published(const char *topic, int *qos, int *retain);
const char *fake_mqtt_published_to(const char *uri, const char *topic);   /* by the client that dialled `uri` */
bool   fake_mqtt_speak_as(const char *uri);   /* the live client that dialled `uri` gets the next events; false: none */
/* The newest of the last 8 publishes on `topic` that was retained, or NULL. */
const char *fake_mqtt_published_retained(const char *topic);
/* The last client's will: its topic ("" for none) and its message. */
const char *fake_mqtt_will_topic(void);
const char *fake_mqtt_will(int *qos, int *retain);

int  fake_mqtt_subscribe_count(void);
int  fake_mqtt_unsubscribe_count(void);
void fake_mqtt_mid_subscribe(void (*once)(void));     /* what another task does during the next subscribe */
const char *fake_mqtt_last_subscribe_topic(void);

int  fake_mqtt_buffer_size(void);             /* config->buffer.size */
int  fake_mqtt_out_buffer_size(void);         /* config->buffer.out_size */
int  fake_mqtt_stray_bytes(void);             /* bytes esp-mqtt v1.1.0 would write past a direct publish's packet */

/* Deliver a broker event to whatever mqtt_link.c registered, synchronously -
 * see fake_esp_mqtt.c's header comment for why. */
void fake_mqtt_connect(void);                          /* MQTT_EVENT_CONNECTED */
void fake_mqtt_transport_error(void);                 /* the connection failed: ERROR, DISCONNECTED */
void fake_mqtt_handshake_flags(int stack_error, int flags);   /* the same, with esp-tls's verify flags */
void fake_mqtt_handshake_error(int stack_error);    /* TLS refused: ERROR, DISCONNECTED */
int  fake_mqtt_last_timeout_ms(void);               /* config->network.timeout_ms */
int  fake_mqtt_last_reconnect_ms(void);             /* config->network.reconnect_timeout_ms */
bool fake_mqtt_last_auto_reconnect(void);           /* the last client leaves its redials to esp-mqtt */
void fake_mqtt_reconnect_refuse(int times);        /* the next `times` esp_mqtt_client_reconnect() calls fail */
int  fake_mqtt_reconnect_calls(void);               /* esp_mqtt_client_reconnect() calls that took */
void fake_mqtt_refuse(int code);                      /* CONNACK refused: ERROR, DISCONNECTED */
void fake_mqtt_disconnect(void);                       /* MQTT_EVENT_DISCONNECTED */
void fake_mqtt_connect_resumed(void);                  /* CONNECTED with the session-present flag */
void fake_mqtt_subscribed(void);                       /* MQTT_EVENT_SUBSCRIBED */
void fake_mqtt_subscription_refused(const char *topic); /* SUBACK 0x80 for that topic's newest subscribe */
int  fake_mqtt_subscribe_qos(const char *topic);       /* the QoS of the newest subscribe on it, or -1 */
int  fake_mqtt_subscribe_rank(const char *topic);      /* 0 for the first topic subscribed, or -1: the order a broker replays retained messages in */
bool fake_mqtt_keeps_session(void);                    /* the last client asked for a session kept across connects */
bool fake_mqtt_running(void);                          /* the live client is started (a stop() ends it) */
void fake_mqtt_deliver(const char *topic, const char *payload); /* MQTT_EVENT_DATA */
void fake_mqtt_deliver_retained(const char *topic, const char *payload); /* the same, retain flag set */
/* One piece of a message the client's input buffer could not hold whole */
void fake_mqtt_deliver_fragment(const char *topic, const char *piece,
                                int total_len, int offset);
/* The same for bytes that may hold a NUL: a bundle (FMT-34) */
void fake_mqtt_deliver_bytes(const char *topic, const void *piece, int length, int total_len, int offset);

/* esp-mqtt v1.1.0's outbox and task loop, on the test's clock (fake_esp_mqtt.c says what is modelled). Off (the
 * default) a QoS 1 message is acknowledged at the next pump; on, enqueued messages wait for fake_mqtt_run_ms(). */
void fake_mqtt_outbox_model(int round_trip_ms);        /* on, a PUBACK this long after the send; -1: off */
void fake_mqtt_run_ms(int ms);                         /* the client's loop for this long, the clock with it */
void fake_mqtt_acknowledge(int message_id);            /* a PUBACK for that message, whoever sent it */
void fake_mqtt_link_drops(bool drops);                 /* sent from now on: never reaches the broker, never acknowledged */
void fake_mqtt_on_wire(void (*wire)(const char *topic, const char *payload)); /* each message as it leaves */
void fake_mqtt_acknowledge_at_once(bool at_once);     /* a QoS 1 PUBACK delivered inside the call that sent it */
int  fake_mqtt_expired(void);                          /* messages the outbox deleted unsent or unacknowledged */

/* mqtt-link's LAN browse and the arithmetic of its join (fake_join.c, linked only with mqtt-link). @req PROV-2 */
void fake_join_reset(void);
void fake_join_answer(const char *id, const char *name, const char *uri);   /* a server the next browse finds */
void fake_join_answer_secure(const char *id, const char *name, const char *uri, const char *secure);   /* one with an HTTPS address too */
void fake_join_answer_outdated(const char *id, const char *name, const char *uri);   /* one without `pair=2` */
int  fake_join_browses(void);
int  fake_join_browse_stops(void);
void fake_join_browse_takes(int milliseconds);   /* on the worker; one that never publishes looks the same meanwhile */
void fake_join_mac_matches(bool matches);   /* every MAC and tag is "0123456789abcdef" four times, which test messages spell, or zero */

/* Internal RAM free, as the esp_heap_caps.h shim reports it (default: as much as asked). */
extern size_t fake_heap_internal_free;
extern size_t fake_heap_spiram_free;   /* PSRAM free; 0 (default): the board has none */

/* ------------------------------------------- i2c (the real capability, with a
 * mock bus behind it) @req PLG-104                                           */

/* Bus 0 is exposed and 0x38 is held by a board part, as on a board with a sensor; nothing answers until added. */
void fake_i2c_expose(uint8_t bus_count, const uint8_t *reserved, size_t reserved_count);
/* An SHT3x: {0x24, 0x00} starts a measurement, a 6-byte read returns it with CRC-8; a read before one NACKs. */
void fake_i2c_add_climate_sensor(uint8_t address, int16_t temperature_hundredths, uint16_t humidity_hundredths);
/* 256 registers: write {register, bytes...}; write-read {register} reads from it. */
void fake_i2c_add_registers(uint8_t address);
uint8_t fake_i2c_register(uint8_t address, uint8_t register_index);
/* The next transfer or probe answers this CAP_I2C_ERR_* instead. */
void fake_i2c_fail_next(int32_t code);
int fake_i2c_transfers(void);                 /* reached the bus, probes included */
uint32_t fake_i2c_last_timeout(void);
int fake_i2c_lock_depth(void);                /* 0 between calls: every lock was released */

/* -------------------------------------------- ble (the real capability, with a
 * mock radio behind it) @req PLG-109 @req PLG-110                           */

void fake_ble_advance(uint32_t milliseconds);   /* the clock cap_ble reads; it never moves on its own */
/* The next start answers `code` (0, or a CAP_BLE_ERR_*); `begins` false: the stack begins only on fake_ble_begin(). */
void fake_ble_start_answers(int32_t code, bool begins);
void fake_ble_allocation_fails(bool fails);
void fake_ble_ends_at_start(bool ends);   /* the next scan ends at its duration as soon as the queue is heard */
/* One advertisement report; `address` most significant byte first, as printed. */
void fake_ble_hear(const uint8_t address[6], uint8_t address_type, uint8_t event_type, int8_t rssi,
                   const uint8_t *data, size_t length);
/* Heard as soon as the next scan begins, in order (at most 4): a script's scan sees them without a second thread. */
void fake_ble_queue(const uint8_t address[6], uint8_t address_type, uint8_t event_type, int8_t rssi,
                    const uint8_t *data, size_t length);
void fake_ble_begin(void);
void fake_ble_end(int32_t stack_code);   /* 0: the stack's duration ran out */
int fake_ble_starts(void);
int fake_ble_stops(void);               /* cancels the capability asked for */
uint32_t fake_ble_last_duration(void);
bool fake_ble_last_active(void);          /* the last start asked for scan requests */
int fake_ble_lock_depth(void);          /* 0 between calls: every lock was released */

/* The mock GATT server behind a connection (PLG-110). Each fake_ble_gatt_* adds to its database, which
 * fake_ble_reset() empties; UUIDs are little-endian bytes of 2, 4 or 16. A characteristic's declaration is the
 * handle before its value; `configuration` is its client configuration descriptor's handle, 0 for none. */
void fake_ble_gatt_service(const uint8_t *uuid, size_t length, uint16_t start_handle, uint16_t end_handle);
void fake_ble_gatt_characteristic(const uint8_t *uuid, size_t length, uint16_t value_handle, uint8_t properties,
                                  uint16_t configuration, const uint8_t *value, size_t value_length);
/* The next connect answers `code` (0, or a CAP_BLE_ERR_*); `links` false: the link comes up only on fake_ble_link_up(). */
void fake_ble_connect_answers(int32_t code, bool links);
void fake_ble_link_up(int32_t stack_code, uint16_t mtu);   /* the stack's answer to a held connect */
void fake_ble_link_down(int32_t hci_reason);               /* the peer, or the air, ends the link */
void fake_ble_security_answers(int32_t code);              /* the next start_security()'s own immediate answer */
void fake_ble_security_changed(int32_t status);            /* as the stack's own ENC_CHANGE would: 0 encrypted */
void fake_ble_mtu(uint16_t mtu);                           /* the MTU every following link gets (23 by default) */
/* `held` true: discovery steps and operations wait for fake_ble_gatt_answer(); `att_error` fails the next operation. */
void fake_ble_gatt_hold(bool held);
void fake_ble_gatt_answer(void);
void fake_ble_gatt_fails(uint8_t att_error);
void fake_ble_notify(uint16_t handle, const uint8_t *data, size_t length, bool indication);
/* Sent once the next subscription is acknowledged, in order (at most 4): a script sees them without a second thread. */
void fake_ble_notify_after_subscribe(uint16_t handle, const uint8_t *data, size_t length);
int fake_ble_connects(void);
int fake_ble_disconnects(void);                            /* cancels and ends the capability asked for */
const uint8_t *fake_ble_last_target(uint8_t *address_type);   /* most significant byte first */
/* The bytes at `handle` as the last write left them; their length, or -1 for an unknown handle. */
int fake_ble_gatt_value(uint16_t handle, uint8_t *out, size_t room);

/* ------------------------------------------ neighbours (the real capability, with a
 * mock network behind it) @req NET-8                                         */

/* Addresses are host order (192.168.1.0 is 0xc0a80100). The clock starts at 1000 ms and moves only by the sweep's own
 * sleeps and probes, and by fake_neighbours_advance(). */
void fake_neighbours_interface(uint32_t address, uint32_t mask, bool arp);
void fake_neighbours_no_interface(void);
void fake_neighbours_host(uint32_t address, const uint8_t mac[6]);   /* answers ARP when asked */
void fake_neighbours_silent_host(uint32_t address);                  /* takes TCP, never answers ARP */
void fake_neighbours_open_port(uint32_t address, uint16_t port);      /* every other port refuses at once */
void fake_neighbours_filtered(bool filtered);                          /* a closed port costs its whole timeout */
void fake_neighbours_allocation_fails(bool fails);
void fake_neighbours_launch_fails(bool fails);
void fake_neighbours_ask_fails(bool fails);                            /* the interface stops sending */
void fake_neighbours_runs_at_launch(bool runs);                       /* a sweep runs to its end inside its start */
void fake_neighbours_answer_fails(bool fails);                        /* the stack does not say what its table holds */
void fake_neighbours_on_own(void (*hook)(void));                       /* called each time the sweep reads the interface */
void fake_neighbours_advance(uint32_t milliseconds);
uint32_t fake_neighbours_now(void);
/* Called with the clock after every sleep of the sweep: the place to stop it, or take the link down. */
void fake_neighbours_on_sleep(void (*hook)(uint32_t now_ms));
bool fake_neighbours_run(void);                                        /* runs a launched sweep to its end; false when none */
size_t fake_neighbours_asks(void);                                     /* ARP requests sent, in order */
uint32_t fake_neighbours_ask_address(size_t index);
uint32_t fake_neighbours_ask_time(size_t index);
size_t fake_neighbours_probes(void);                                   /* port checks made, in order */
uint32_t fake_neighbours_probe_address(size_t index);
uint16_t fake_neighbours_probe_port(size_t index);
uint32_t fake_neighbours_probe_timeout(size_t index);
int fake_neighbours_launches(void);
int fake_neighbours_lock_depth(void);                                  /* 0 between calls: every lock was released */

/* ------------------------------------------ uart (the real capability, with a
 * mock port behind it) @req PLG-105                                          */

/* Ports 0..port_count-1 are exposed, each looping its TX back into its own RX ring; the FIFO takes at most `fifo_room`
 * bytes a write. */
void fake_uart_expose(uint8_t port_count, size_t fifo_room, bool loopback);
/* Bytes from the peer, into a port's ring; past the ring they are dropped and counted, as a FIFO overflow. */
void fake_uart_inject_port(uint8_t port, const uint8_t *bytes, size_t length);
void fake_uart_inject(const uint8_t *bytes, size_t length);   /* port 0 */
bool fake_uart_open_port(uint8_t port);       /* the port's driver is installed */
bool fake_uart_open(void);                    /* port 0's */
uint32_t fake_uart_baud(void);                /* port 0's */
uint32_t fake_uart_last_timeout(void);
int fake_uart_lock_depth(void);

/* fake_cap_python.c: the network grant a host last lent, copied into `digest`; false when it lent none. @req PLG-124 */
bool fake_python_network(uint8_t digest[32]);
/* Every grant fits any script, unless this names the one it fits. @req PLG-150 */
extern const char *fake_python_granted;
/* The app cap_python_lend_secrets() named last, "" for none. @req SEC-67 */
const char *fake_python_secrets_of(void);
/* What cap_python_secret_kept() answers, in order; NULL ends it. @req SEC-67 */
extern const char *fake_python_kept[2];
/* What cap_python_over() answers: a script's end, NULL for none. @req PLG-190 */
extern const char *fake_python_over;
