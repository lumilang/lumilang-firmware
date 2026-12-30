/*
 * The network verbs of the control channel: what an operator - or an MCP
 * server acting for one - can ask the device to do on the network it is
 * standing on.
 *
 * The device is the vantage point. That is the whole point of NET-1: the
 * interesting network is the customer's, the ESP32 is already inside it, and
 * a scan run from a laptop somewhere else answers a different question. So
 * these verbs do not describe the network, they act on it, and everything
 * they do is visible on the console while it happens - NET-2 and NET-3 are
 * not decoration here, they are why this is allowed to exist at all.
 *
 * Two things about the channel, both learned the hard way.
 *
 * Payloads are base64, and they are parsed as the rest of the line rather
 * than with sscanf's "%511s". A width on %s does not fail when the token is
 * longer - it stops, quietly, and leaves the remainder unparsed. For a base64
 * payload that is not a parse error, it is a shorter payload than the caller
 * sent, delivered without complaint. Anything over 383 bytes was being
 * truncated in silence before this was written down.
 *
 * Reads are pushed, not polled. `RECV` costs a round trip per frame, which
 * makes a stream as slow as the round trip rather than as fast as the link;
 * `STREAM <id> on` puts the connection into a pump that emits frames as they
 * arrive. Frames carry a sequence number so the host can prove it lost
 * nothing, and there is no ring buffer on purpose: the pump writes straight to
 * the console, so a host that cannot keep up backpressures the console, which
 * backpressures TCP. Nothing is dropped because nothing is buffered to drop.
 *
 * The pump used to be a task this plugin created and never stopped: 4 KB of
 * stack held for the life of the image after the first STREAM, spinning at
 * 20 Hz with nothing to do whenever nothing was streaming. Under PLG-31 a
 * plugin creates no task, so it is a job the runtime's worker runs - one
 * round-robin pass, then it returns - re-submitted from a wakeup. That is the
 * whole change: 4 KB back, an idle stream costs a tick that reads four flags,
 * and the pass itself is the same code it always was.
 *
 * A library plugin has no screen and so is never ticked for one, which is why
 * plug.h's tick() also carries an armed wakeup for a library. init() arms it
 * because init() is the one moment this plugin runs on the UI task: its verbs
 * are answered on the console reader's task, and nothing there may reach into
 * the runtime.
 *
 * Everything is built on the capabilities. There is no socket code here that
 * cap_tcp, cap_tls, cap_https or cap_ssdp does not already own, because a
 * second implementation of "connect with a timeout" is how the two drift.
 */
/* @req NET-4 */
#include "plug.h"
#include "cap_control.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <unistd.h>

#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "mbedtls/base64.h"

#include "cap_tcp.h"
#include "cap_tls.h"
#include "cap_https.h"
#include "cap_ssdp.h"

static const char *TAG = "netagent";

/* Deliberately small. A device holding thirty sockets for an operator who
 * walked away is a device that stops answering, and the failure would show up
 * as "the panel is dead" rather than as anything about this. */
#define MAX_CONNS 4

/* The largest payload one frame carries. A build knob because the right answer
 * is a property of the board: two of these live in .bss for the life of the
 * image, which is real money on a C3 next to the LVGL buffers and nothing at
 * all on an S3 with PSRAM. plugc passes it from the target. */
#ifndef NET_AGENT_IO_CAP
#define NET_AGENT_IO_CAP 2048
#endif
#define IO_CAP NET_AGENT_IO_CAP

/* base64 is 4 characters per 3 bytes, plus padding and a terminator. Sized
 * from IO_CAP rather than guessed, so raising one cannot outgrow the other. */
#define B64_CAP (((IO_CAP + 2) / 3) * 4 + 1)

/* Static, not automatic, and not an optimisation: sim_ctrl has a fixed stack
 * and a 2 KB buffer on it plus lwIP's own frames overflows it. That is not a
 * theory - TCPOPEN reset the device with "A stack overflow in task sim_ctrl
 * has been detected" until these moved here. One reader task handles one
 * command at a time, so there is no one to share them with. */
static unsigned char s_io[IO_CAP];
static char s_b64[B64_CAP];

typedef struct {
    int id;
    int fd;                 /* plain TCP, or -1 */
    cap_tls_conn_t *tls;    /* TLS, or NULL */
    /* Written by the console reader's task in STREAM and CLOSE, read by the
     * pump job, and read again on the UI task to decide whether to submit one.
     * A single flag with a single writer at a time; the reader has been the
     * pump since STREAM existed, and the tick that submits it is a third
     * reader of the same word rather than a new kind of sharing. */
    volatile bool streaming;
    uint32_t seq;
    uint32_t rx;
    char peer[176];
} conn_t;

static conn_t s_conns[MAX_CONNS];
static int s_next_id = 1;

static conn_t *conn_find(int id)
{
    for (int i = 0; i < MAX_CONNS; i++) {
        if (s_conns[i].id == id) {
            return &s_conns[i];
        }
    }
    return NULL;
}

static conn_t *conn_alloc(void)
{
    for (int i = 0; i < MAX_CONNS; i++) {
        if (s_conns[i].id == 0) {
            s_conns[i].id = s_next_id++;
            return &s_conns[i];
        }
    }
    return NULL;
}

static void conn_release(conn_t *c)
{
    if (c->tls) {
        cap_tls_close(c->tls);
    } else if (c->fd >= 0) {
        cap_tcp_close(c->fd);
    }
    memset(c, 0, sizeof(*c));
}

/* ---------------------------------------------------------------- base64 */

static int b64_decode(const char *in, unsigned char *out, size_t cap)
{
    size_t n = 0;
    if (mbedtls_base64_decode(out, cap, &n, (const unsigned char *) in,
                              strlen(in)) != 0) {
        return -1;
    }
    return (int) n;
}

/* Into the shared buffer, so a frame costs no allocation on a path that runs
 * once per network read. */
static bool b64_encode(const unsigned char *in, size_t len)
{
    size_t n = 0;
    return mbedtls_base64_encode((unsigned char *) s_b64, sizeof(s_b64), &n,
                                 in, len) == 0;
}

/* ------------------------------------------------------------------ parse */

/* The remainder of the line after `fields` whitespace-separated tokens.
 * See the note at the top: a width on %s truncates rather than failing, so
 * anything carrying a payload is parsed by hand and length-checked out loud. */
static const char *rest_after(const char *line, int fields)
{
    const char *p = line;
    for (int i = 0; i < fields; i++) {
        while (*p == ' ') p++;
        while (*p && *p != ' ') p++;
    }
    while (*p == ' ') p++;
    return p;
}

/* A bounded copy of one token that refuses rather than shortens - the same
 * trap as the payload, one field earlier. */
static bool token_ok(const char *line, int index, char *out, size_t cap,
                     const char *verb)
{
    const char *p = rest_after(line, index);
    size_t n = 0;
    while (p[n] && p[n] != ' ') n++;
    if (n == 0 || n >= cap) {
        printf("@@ERR %s field %d is %u characters, over the %u this build "
               "carries\n", verb, index + 1, (unsigned) n, (unsigned) cap - 1);
        return false;
    }
    memcpy(out, p, n);
    out[n] = '\0';
    return true;
}

static bool payload_ok(const char *p, const char *verb)
{
    size_t n = strlen(p);
    if (n == 0) {
        printf("@@ERR %s carries no payload\n", verb);
        return false;
    }
    if (n >= B64_CAP) {
        /* Refused, not truncated. The caller can split; it cannot recover
         * bytes this end threw away without saying so. */
        printf("@@ERR %s payload is %u base64 chars, over the %u this build "
               "carries (%u bytes)\n", verb, (unsigned) n,
               (unsigned) B64_CAP - 1, (unsigned) IO_CAP);
        return false;
    }
    return true;
}

/* ------------------------------------------------------------------ frames */

/* Two verbs, because they are two different things. @@DATA answers a RECV and
 * belongs to whoever asked; @@PUSH arrives unbidden and belongs to nobody's
 * question. Sharing one verb is what broke the SMB session: the host absorbed
 * a solicited reply as a stream frame and then waited for an answer that had
 * already gone by. Only a push carries a sequence number, because only a push
 * can be missed without anyone noticing. */
static void emit(conn_t *c, const unsigned char *buf, int got, bool pushed)
{
    const char *verb = pushed ? "@@PUSH" : "@@DATA";
    if (got <= 0) {
        if (pushed) {
            printf("%s {\"id\":%d,\"seq\":%u,\"bytes\":0,\"eof\":%s}\n",
                   verb, c->id, (unsigned) c->seq++, got == 0 ? "true" : "false");
        } else {
            printf("%s {\"id\":%d,\"bytes\":0,\"eof\":%s}\n",
                   verb, c->id, got == 0 ? "true" : "false");
        }
        return;
    }
    if (!b64_encode(buf, got)) {
        printf("@@ERR %s %d could not encode %d bytes\n", verb, c->id, got);
        return;
    }
    c->rx += got;
    cap_control_note("rx    #%d  %u bytes", c->id, (unsigned) c->rx);
    if (pushed) {
        printf("%s {\"id\":%d,\"seq\":%u,\"bytes\":%d,\"b64\":\"%s\"}\n",
               verb, c->id, (unsigned) c->seq++, got, s_b64);
    } else {
        printf("%s {\"id\":%d,\"bytes\":%d,\"b64\":\"%s\"}\n",
               verb, c->id, got, s_b64);
    }
}

/* How often the UI task looks to see whether there is anything to pump. The
 * same 50 ms the pump task used to sleep for when nothing was streaming, and
 * it costs four flag reads rather than a context switch. While something *is*
 * streaming the cadence is not this: a pass that moved bytes publishes, which
 * brings the next tick at once, so passes follow each other as fast as the UI
 * loop comes round. */
#define PUMP_MS 50

/* One round-robin pass over the streaming connections, on the runtime's
 * worker. Round-robin because with four of them the fairness of select() is
 * not worth the code - and TLS has no fd to select on anyway, only a read with
 * a timeout, which is what paces this.
 *
 * It returns rather than looping, so no plugin holds the shared worker: a
 * stream that ran forever inside one job would be this plugin owning the pool,
 * which is the thing a bounded submit exists to prevent. @req PLG-31 */
static void pump_job(void *arg)
{
    (void) arg;
    static unsigned char buf[IO_CAP];
    uint32_t moved = 0;
    for (int i = 0; i < MAX_CONNS; i++) {
        conn_t *c = &s_conns[i];
        if (!c->id || !c->streaming) {
            continue;
        }
        int got = c->tls ? cap_tls_read(c->tls, buf, sizeof(buf))
                         : (int) recv(c->fd, buf, sizeof(buf), 0);
        if (got > 0) {
            emit(c, buf, got, true);
            moved++;
        } else if (got == 0) {
            emit(c, NULL, 0, true);    /* peer closed */
            c->streaming = false;
        }
        /* got < 0 is the read timeout: nothing waiting, not an error. */
    }
    /* Published so the UI task is ticked now rather than in PUMP_MS: a pass
     * that found bytes is a pass that should be followed by another one. */
    plug_publish(&moved, sizeof(moved));
}

/* Is there anything to pump? Read on the UI task, in tick(). */
static bool streaming_now(void)
{
    for (int i = 0; i < MAX_CONNS; i++) {
        if (s_conns[i].id && s_conns[i].streaming) {
            return true;
        }
    }
    return false;
}

/* The whole of this plugin's UI task time. @req PLG-31 */
static void tick(void)
{
    size_t n = 0;
    (void) plug_take(&n);          /* the payload is only ever a wakeup */
    if (streaming_now()) {
        /* Refused while a pass is in flight, which is exactly the bound that
         * keeps one streaming connection from becoming this plugin's task. */
        plug_submit(pump_job, NULL);
    }
}

static void stream_set(conn_t *c, bool on)
{
    /* A short timeout is what turns a blocking read into a poll. Restored on
     * the way out so RECV keeps the five seconds it was written against. */
    struct timeval tv = { .tv_sec = on ? 0 : 5,
                          .tv_usec = on ? 100 * 1000 : 0 };
    if (c->fd >= 0) {
        setsockopt(c->fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    }
    c->streaming = on;
    printf("@@STREAM {\"id\":%d,\"on\":%s,\"seq\":%u}\n",
           c->id, on ? "true" : "false", (unsigned) c->seq);
}

/* ------------------------------------------------------------------ verbs */

/* Defined below, beside the rest of the link reporting. */
static void wifi_json(char *out, size_t cap);

static void v_net(void)
{
    esp_netif_t *netif = esp_netif_next_unsafe(NULL);
    esp_netif_ip_info_t ip = {0};
    esp_netif_dns_info_t dns = {0};
    if (!netif || esp_netif_get_ip_info(netif, &ip) != ESP_OK || !ip.ip.addr) {
        char wifi[176];
        wifi_json(wifi, sizeof(wifi));
        printf("@@NET {\"up\":false%s}\n", wifi);
        return;
    }
    esp_netif_get_dns_info(netif, ESP_NETIF_DNS_MAIN, &dns);
    cap_control_note("link  <Redact>" IPSTR "</Redact> gw <Redact>" IPSTR "</Redact>", IP2STR(&ip.ip), IP2STR(&ip.gw));
    char wifi[176];
    wifi_json(wifi, sizeof(wifi));
    printf("@@NET {\"up\":true,\"if\":\"%s\",\"ip\":\"" IPSTR "\",\"gw\":\"" IPSTR
           "\",\"mask\":\"" IPSTR "\",\"dns\":\"" IPSTR "\",\"io_cap\":%u%s}\n",
           esp_netif_get_desc(netif), IP2STR(&ip.ip), IP2STR(&ip.gw),
           IP2STR(&ip.netmask), IP2STR(&dns.ip.u_addr.ip4), (unsigned) IO_CAP, wifi);
}

/* Answered at runtime, not from a build flag, and reported as part of the link
 * rather than as a verb of its own: "what is my network" and "what am I
 * associated to" are one question asked about one interface. */
static void wifi_json(char *out, size_t cap)
{
    wifi_ap_record_t ap;
    esp_err_t err = esp_wifi_sta_get_ap_info(&ap);
    if (err == ESP_OK) {
        snprintf(out, cap, ",\"wifi\":{\"supported\":true,\"connected\":true,"
                 "\"ssid\":\"%s\",\"rssi\":%d,\"channel\":%d}",
                 (char *) ap.ssid, ap.rssi, ap.primary);
    } else if (err == ESP_ERR_WIFI_NOT_INIT || err == ESP_ERR_WIFI_NOT_STARTED) {
        snprintf(out, cap, ",\"wifi\":{\"supported\":false,\"reason\":\"the link "
                 "is wired; this device has no Wi-Fi\"}");
    } else {
        snprintf(out, cap, ",\"wifi\":{\"supported\":true,\"connected\":false,"
                 "\"err\":\"%s\"}", esp_err_to_name(err));
    }
}

static void v_dns(const char *name)
{
    struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_STREAM };
    struct addrinfo *res = NULL;
    if (getaddrinfo(name, NULL, &hints, &res) != 0 || !res) {
        printf("@@ERR DNS %s does not resolve\n", name);
        return;
    }
    struct sockaddr_in *a = (struct sockaddr_in *) res->ai_addr;
    cap_control_note("dns   <Redact>%s</Redact> -> <Redact>%s</Redact>", name, inet_ntoa(a->sin_addr));
    printf("@@DNS {\"name\":\"%s\",\"ip\":\"%s\"}\n", name, inet_ntoa(a->sin_addr));
    freeaddrinfo(res);
}

static bool ssdp_hit(const char *location, const char *usn, void *user)
{
    int *n = user;
    (*n)++;
    printf("@@SSDPHIT {\"location\":\"%s\",\"usn\":\"%s\"}\n", location, usn);
    return true;   /* keep going: an operator wants the room, not the first answer */
}

static void v_ssdp(const char *st, int ms)
{
    int n = 0;
    esp_err_t err = cap_ssdp_search(st, ms, ssdp_hit, &n);
    cap_control_note("ssdp  %d responder(s)", n);
    printf("@@SSDP {\"st\":\"%s\",\"count\":%d,\"err\":\"%s\"}\n",
           st, n, esp_err_to_name(err));
}

static void v_open(const char *host, int port, bool tls)
{
    conn_t *c = conn_alloc();
    if (!c) {
        printf("@@ERR OPEN no free connection slot (%d in use)\n", MAX_CONNS);
        return;
    }
    c->fd = -1;
    snprintf(c->peer, sizeof(c->peer), "%s:%d", host, port);
    if (tls) {
        c->tls = cap_tls_connect(host, port, 5000);
    } else {
        c->fd = cap_tcp_connect(host, port, 5000);
    }
    if (!c->tls && c->fd < 0) {
        printf("@@ERR OPEN %s unreachable\n", c->peer);
        memset(c, 0, sizeof(*c));
        return;
    }
    cap_control_note("%s   <Redact>%s</Redact>  #%d", tls ? "tls" : "tcp", c->peer, c->id);
    printf("@@CONN {\"id\":%d,\"kind\":\"%s\",\"peer\":\"%s\",\"io_cap\":%u}\n",
           c->id, tls ? "tls" : "tcp", c->peer, (unsigned) IO_CAP);
}

static void v_send(int id, const char *b64)
{
    conn_t *c = conn_find(id);
    if (!c) {
        printf("@@ERR SEND no connection %d\n", id);
        return;
    }
    int n = b64_decode(b64, s_io, sizeof(s_io));
    if (n < 0) {
        printf("@@ERR SEND payload is not base64\n");
        return;
    }
    int wrote = c->tls ? cap_tls_write(c->tls, s_io, n)
                       : (int) send(c->fd, s_io, n, 0);
    if (wrote < 0) {
        printf("@@ERR SEND %d write failed\n", id);
        return;
    }
    cap_control_note("tx    #%d  %d bytes", id, wrote);
    printf("@@SENT {\"id\":%d,\"bytes\":%d}\n", id, wrote);
}

static void v_recv(int id, int max)
{
    conn_t *c = conn_find(id);
    if (!c) {
        printf("@@ERR RECV no connection %d\n", id);
        return;
    }
    if (c->streaming) {
        printf("@@ERR RECV %d is streaming; frames arrive on their own\n", id);
        return;
    }
    if (max <= 0 || max > IO_CAP) {
        max = IO_CAP;
    }
    int got = c->tls ? cap_tls_read(c->tls, s_io, max)
                     : (int) recv(c->fd, s_io, max, 0);
    /* Zero is the peer closing, and a timeout is not an error either: an
     * operator polling a device that has nothing to say yet should not be
     * told the connection broke. */
    emit(c, s_io, got, false);
}

static void v_close(int id)
{
    conn_t *c = conn_find(id);
    if (!c) {
        printf("@@ERR CLOSE no connection %d\n", id);
        return;
    }
    cap_control_note("close #%d", id);
    conn_release(c);
    printf("@@OK CLOSE %d\n", id);
}

static void v_stream(int id, bool on)
{
    conn_t *c = conn_find(id);
    if (!c) {
        printf("@@ERR STREAM no connection %d\n", id);
        return;
    }
    cap_control_note("strm  #%d %s", id, on ? "on" : "off");
    stream_set(c, on);
}

static void v_udp(const char *host, int port, int ms, const char *b64)
{
    if (cap_tcp_up() != ESP_OK) {
        printf("@@ERR UDP no link\n");
        return;
    }
    int n = b64_decode(b64, s_io, sizeof(s_io));
    if (n < 0) {
        printf("@@ERR UDP payload is not base64\n");
        return;
    }
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        printf("@@ERR UDP no socket\n");
        return;
    }
    struct timeval tv = { .tv_sec = ms / 1000, .tv_usec = (ms % 1000) * 1000 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    struct sockaddr_in dst = {
        .sin_family = AF_INET,
        .sin_port = htons(port),
        .sin_addr.s_addr = inet_addr(host),
    };
    if (sendto(fd, s_io, n, 0, (struct sockaddr *) &dst, sizeof(dst)) < 0) {
        printf("@@ERR UDP send to %s:%d failed\n", host, port);
        close(fd);
        return;
    }
    /* One datagram out, one back. Anything that needs a conversation is TCP,
     * and anything that needs many answers is SSDP, which has its own verb. */
    int got = recv(fd, s_io, sizeof(s_io), 0);
    close(fd);
    if (got <= 0) {
        printf("@@DATA {\"bytes\":0,\"timeout\":true}\n");
        return;
    }
    if (!b64_encode(s_io, got)) {
        printf("@@ERR UDP could not encode %d bytes\n", got);
        return;
    }
    printf("@@DATA {\"bytes\":%d,\"b64\":\"%s\"}\n", got, s_b64);
}

static void v_https(const char *method, const char *url, const char *b64)
{
    static char body[4096];
    size_t len = 0;
    esp_err_t err;
    if (!strcasecmp(method, "POST")) {
        int n = b64 ? b64_decode(b64, s_io, sizeof(s_io) - 1) : 0;
        if (n < 0) {
            printf("@@ERR HTTPS payload is not base64\n");
            return;
        }
        s_io[n] = '\0';
        err = cap_https_post(url, "application/octet-stream", NULL,
                             (const char *) s_io, body, sizeof(body), &len);
    } else {
        err = cap_https_get(url, body, sizeof(body), &len);
    }
    if (err != ESP_OK) {
        printf("@@ERR HTTPS %s %s: %s\n", method, url, esp_err_to_name(err));
        return;
    }
    if (!b64_encode((const unsigned char *) body, len)) {
        printf("@@ERR HTTPS could not encode %u bytes\n", (unsigned) len);
        return;
    }
    cap_control_note("https <Redact>%.28s</Redact>  %u bytes", url, (unsigned) len);
    printf("@@HTTP {\"url\":\"%s\",\"bytes\":%u,\"b64\":\"%s\"}\n",
           url, (unsigned) len, s_b64);
}

/* --------------------------------------------------------------- dispatch */

static void quiet(void)
{
    /* Called once at start-up. IDF's own components are chatty at INFO, and
     * every line they print is a line the host has to read past to find a
     * frame. What is worth seeing on a healthy boot is already @@-prefixed. */
    esp_log_level_set("*", ESP_LOG_WARN);
}

static bool handle(const char *line)
{
    /* Static for the same reason as s_io: scratch on a shared stack is stack
     * lwIP does not get. */
    static char a[160];
    int x, y, z;

    if (!strcmp(line, "NET")) {
        v_net();
    } else if (sscanf(line, "DNS %159s", a) == 1) {
        v_dns(a);
    } else if (sscanf(line, "SSDP %159s %d", a, &x) == 2) {
        v_ssdp(a, x);
    } else if (sscanf(line, "SSDP %159s", a) == 1) {
        v_ssdp(a, 1500);
    } else if (sscanf(line, "OPEN tls %159s %d", a, &x) == 2) {
        v_open(a, x, true);
    } else if (sscanf(line, "OPEN tcp %159s %d", a, &x) == 2) {
        v_open(a, x, false);
    } else if (!strncmp(line, "SEND ", 5) && sscanf(line, "SEND %d", &x) == 1) {
        const char *p = rest_after(line, 2);
        if (payload_ok(p, "SEND")) {
            v_send(x, p);
        }
    } else if (sscanf(line, "STREAM %d on", &x) == 1) {
        v_stream(x, true);
    } else if (sscanf(line, "STREAM %d off", &x) == 1) {
        v_stream(x, false);
    } else if (sscanf(line, "RECV %d %d", &x, &y) == 2) {
        v_recv(x, y);
    } else if (sscanf(line, "RECV %d", &x) == 1) {
        v_recv(x, IO_CAP);
    } else if (sscanf(line, "CLOSE %d", &x) == 1) {
        v_close(x);
    } else if (sscanf(line, "UDP %159s %d %d", a, &x, &y) == 3) {
        const char *p = rest_after(line, 4);
        if (payload_ok(p, "UDP")) {
            v_udp(a, x, y, p);
        }
    } else if (!strncmp(line, "HTTPS GET ", 10)) {
        v_https("GET", rest_after(line, 2), NULL);
    } else if (!strncmp(line, "HTTPS POST ", 11)) {
        const char *p = rest_after(line, 3);
        if (token_ok(line, 2, a, sizeof(a), "HTTPS")
            && payload_ok(p, "HTTPS")) {
            v_https("POST", a, p);
        }
    } else {
        (void) z;
        return false;
    }
    ESP_LOGD(TAG, "handled: %s", line);
    return true;
}


/* --------------------------------------------------------------- the plugin
 *
 * Every verb this plugin answers, claimed by name at boot. The core knows none
 * of them: it offers a line to the registry and the registry knows who asked
 * for what, which is what makes this a plugin rather than a branch in
 * somebody's dispatcher.
 */
static const char *const VERBS[] = {
    "NET", "DNS", "SSDP", "OPEN", "SEND", "STREAM", "RECV", "CLOSE",
    "UDP", "HTTPS",
};

static esp_err_t init(void)
{
    quiet();
    for (size_t i = 0; i < sizeof(VERBS) / sizeof(VERBS[0]); i++) {
        if (!cap_control_register(VERBS[i], handle)) {
            return ESP_ERR_INVALID_STATE;
        }
    }
    printf("@@AGENT {\"verbs\":%u,\"io_cap\":%u}\n",
           (unsigned) (sizeof(VERBS) / sizeof(VERBS[0])), (unsigned) IO_CAP);
    /* Here rather than in STREAM, because this is the one moment this plugin
     * runs on the UI task - a verb is answered on the console reader's task,
     * and the runtime's calls belong to the UI task. An armed wakeup that
     * finds nothing to do is four flag reads; the task it replaces was 4 KB
     * of stack held for the life of the image. */
    plug_every(PUMP_MS);
    return ESP_OK;
}

/* No view: this plugin has nothing to put on screen. What it does show up as
 * is lines on the console strip, which the core owns - see NET-3 for why an
 * app is not allowed to own that. */
const plug_api_t net_agent_api = {
    .init = init,
    /* A library with a tick, which is unusual and is the point: it owns no
     * screen and asks for no pass unless it armed a wakeup. See plug.h. */
    .tick = tick,
};
