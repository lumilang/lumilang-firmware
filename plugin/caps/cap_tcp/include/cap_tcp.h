#pragma once
/*
 * Capability `tcp` — IP connectivity and outbound stream sockets.
 *
 * Five functions, and that is the whole published surface. It is deliberately
 * not "lwip, reachable from a plugin": a capability that re-exports somebody
 * else's whole API is not a boundary, it is a hole with a name on it. A plugin
 * that needs setsockopt has to argue for widening this header, in a diff.
 */
#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

/* Is there a network? Every capability that needs a socket calls this rather
 * than assuming the application did, and it brings the stack up on the way if
 * nobody has yet.
 *
 * Idempotent, but not latching, and the difference is the whole of it. It used
 * to answer ESP_OK once esp_netif_init() had returned and then keep saying so
 * for the rest of the boot - on a board with no association, no lease and no
 * address. What a caller got back was a socket with no route, reported as
 * whatever the layer above made of it. It now checks, every time, that some
 * interface actually holds a non-zero address.
 *
 *   ESP_OK                 an interface holds an address; a socket has
 *                          somewhere to go.
 *   ESP_ERR_INVALID_STATE  the stack is running and nothing has an address
 *                          yet. This is what a panel looks like between boot
 *                          and association, and it is the one answer here
 *                          that is worth waiting through rather than
 *                          reporting as a fault.
 *   anything else          the stack itself would not start. Waiting does not
 *                          fix it; the code is whatever esp_netif_init() or
 *                          esp_event_loop_create_default() said.
 *
 * Callers that only need yes/no keep working unchanged, because everything but
 * ESP_OK is still not ESP_OK. The three codes exist so that the ones which
 * show a person a sentence can show a different one. */
esp_err_t cap_tcp_up(void);

/* Resolve `host` to a dotted-quad address in `out`.
 *
 * ESP_OK with the address written, ESP_ERR_NOT_FOUND when the name does not
 * resolve, or whatever cap_tcp_up() said if there is no link to resolve over.
 * `cap` must be at least 16 bytes.
 *
 * Separate from connect because "no such name" and "a name that resolves to
 * somewhere unreachable" are different faults with different fixes, and a
 * capability that only ever does both at once can report neither. What it is
 * really for is the record: with the address in the log, a resolver handing
 * back a captive-portal address reads as exactly that. */
esp_err_t cap_tcp_resolve(const char *host, char *out, size_t cap);

/* Blocking IPv4 socket or -1. timeout_ms is SO_RCVTIMEO only; connect() waits on lwIP: probe first to bound it. */
int cap_tcp_connect(const char *host, int port, int timeout_ms);

/* Is host:port accepting connections? Returns how long the handshake took, in
 * milliseconds, or -1.
 *
 * Not the same thing as connect-and-close, which is why it is here rather than
 * left to every caller. cap_tcp_connect() blocks in connect(2), and lwIP's
 * retry schedule for a host that is simply not there is measured in seconds -
 * so a caller sweeping sixty addresses with it spends a quarter of an hour and
 * has no way to shorten that from outside. This one is a non-blocking connect
 * with the wait in select(2), so the caller's timeout is the timeout, and a
 * filtered port costs exactly what it was told to cost.
 *
 * It exists as a capability rather than as socket code inside a plugin because
 * "connect with a timeout" already lives here, and a second implementation of
 * it is how the two drift. */
int cap_tcp_probe(const char *host, int port, int timeout_ms);

void cap_tcp_close(int fd);
