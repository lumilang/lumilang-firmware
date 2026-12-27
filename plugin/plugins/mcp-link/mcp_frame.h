#pragma once
/* @req SEC-29. The panel's half of lumilang-interfaces/mcp-panel/CONTRACT.md, sections 2 and 3: its key, its request, signed
 * frames and their sealing, over PSA and mbedtls as the image links them for TLS. No state, no network, no clock. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MCP_ID 33               /* a panel id or pairing id with its NUL */
#define MCP_SESSION 65
#define MCP_OPEN 65             /* a public key's uncompressed point */
#define MCP_OPEN_TEXT 88        /* the same as base64url with its NUL */
#define MCP_SIGNATURE_TEXT 87
#define MCP_KIND 17
#define MCP_REQUEST_MAX 256
#define MCP_FRAME_HEAD 144      /* what a frame adds to its payload at most: signature, sequence, expiry, kind, dots */
#define MCP_SEAL_HEAD 32        /* and sealing it: `e.`, the sequence, the tag */

typedef struct {
    uint8_t secret[32], open[MCP_OPEN];
} mcp_key_t;

typedef struct {
    const char *panel, *pairing, *session;   /* session "" outside a connection */
} mcp_ends_t;

typedef struct {
    uint32_t sequence;
    char kind[MCP_KIND];
    const char *payload;        /* into the frame's own bytes, not ended by a NUL */
    size_t length;
} mcp_frame_t;

void mcp_text_of(const uint8_t *bytes, size_t length, char *out);                       /* base64url, no padding */
bool mcp_bytes_of(const char *text, size_t length, uint8_t *out, size_t want);          /* exactly `want` bytes */
size_t mcp_bytes_any(const char *text, size_t length, uint8_t *out, size_t room);       /* 0 when it is none */

bool mcp_key_make(mcp_key_t *key);
bool mcp_key_id(const uint8_t open[MCP_OPEN], char id[MCP_ID]);
bool mcp_key_good(const uint8_t open[MCP_OPEN]);                                        /* a point of the curve */
bool mcp_sign(const mcp_key_t *key, const void *text, size_t length, char signature[MCP_SIGNATURE_TEXT]);
bool mcp_verify(const uint8_t open[MCP_OPEN], const void *text, size_t length, const char *signature, size_t signature_length);
/* A PKCS#10 request with an empty subject for the key; its length, or 0. */
size_t mcp_request(const mcp_key_t *key, uint8_t out[MCP_REQUEST_MAX]);
/* The key as SEC1 DER, the form esp-tls takes. */
#define MCP_KEY_DER 121
void mcp_key_der(const mcp_key_t *key, uint8_t out[MCP_KEY_DER]);
/* An issued certificate the panel may keep: for this key, named by its id alone, for clients, valid at `now`. The broker judges who issued it. */
bool mcp_certificate_good(const uint8_t *der, size_t length, const uint8_t open[MCP_OPEN], uint64_t now);
uint64_t mcp_certificate_from(const uint8_t *der, size_t length);                        /* its first second; 0 when it is none */
size_t mcp_certificate_der(const char *pem, uint8_t *out, size_t room);                 /* the first one in `pem`; 0 when there is none */

/* The tag a pairing message carries: HMAC(HMAC(secret, label), text). */
bool mcp_tag(const uint8_t secret[64], const char *label, const void *text, size_t length, char tag[65]);
bool mcp_pairing_id(const uint8_t secret[64], char id[MCP_ID]);

/* True when the frame verifies, is in order after `last` and in time; nothing of it is used before the signature holds. */
bool mcp_frame_take(const uint8_t open[MCP_OPEN], bool up, const mcp_ends_t *ends, uint32_t last, uint64_t now, const char *bytes, size_t length,
                    mcp_frame_t *frame);
/* Whether the bytes claim a kind that travels outside a session; it only picks the text the signature is checked against. */
bool mcp_frame_alone(bool up, const char *bytes, size_t length);
/* The signed frame at `out`, ended by a NUL; its length, or 0. */
size_t mcp_frame_make(const mcp_key_t *key, bool up, const mcp_ends_t *ends, uint32_t sequence, uint64_t expiry, const char *kind,
                      const char *payload, char *out, size_t room);
bool mcp_session_id(const uint8_t hello[32], const void *welcome, size_t length, char session[MCP_SESSION]);
bool mcp_up_key(const mcp_key_t *once, const uint8_t open[MCP_OPEN], const char *session, uint8_t key[32]);
size_t mcp_seal(const uint8_t key[32], const mcp_ends_t *ends, uint32_t sequence, const char *frame, size_t length, uint8_t *out, size_t room);
