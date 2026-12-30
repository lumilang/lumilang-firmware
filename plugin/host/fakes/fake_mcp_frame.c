/* mcp-link's keys and frames where no PSA library is: a panel that pairs with nobody. test_mcp_link.py runs the real ones.
 * @mirrors plugin/plugins/mcp-link/mcp_frame.c */
#include "../../plugins/mcp-link/mcp_frame.h"

#include <string.h>

void mcp_text_of(const uint8_t *bytes, size_t length, char *out) { (void) bytes; (void) length; *out = '\0'; }
bool mcp_bytes_of(const char *text, size_t length, uint8_t *out, size_t want) { (void) text; (void) length; (void) out; (void) want; return false; }
size_t mcp_bytes_any(const char *text, size_t length, uint8_t *out, size_t room) { (void) text; (void) length; (void) out; (void) room; return 0; }
bool mcp_key_make(mcp_key_t *key) { (void) key; return false; }
bool mcp_key_id(const uint8_t open[MCP_OPEN], char id[MCP_ID]) { (void) open; *id = '\0'; return false; }
bool mcp_key_good(const uint8_t open[MCP_OPEN]) { (void) open; return false; }
bool mcp_sign(const mcp_key_t *key, const void *text, size_t length, char signature[MCP_SIGNATURE_TEXT])
{
    (void) key; (void) text; (void) length;
    *signature = '\0';
    return false;
}
size_t mcp_request(const mcp_key_t *key, uint8_t out[MCP_REQUEST_MAX]) { (void) key; (void) out; return 0; }
void mcp_key_der(const mcp_key_t *key, uint8_t out[MCP_KEY_DER]) { (void) key; memset(out, 0, MCP_KEY_DER); }
bool mcp_certificate_good(const uint8_t *der, size_t length, const uint8_t open[MCP_OPEN], uint64_t now) { (void) der; (void) length; (void) open; (void) now; return false; }
uint64_t mcp_certificate_from(const uint8_t *der, size_t length) { (void) der; (void) length; return 0; }
size_t mcp_certificate_der(const char *pem, uint8_t *out, size_t room) { (void) pem; (void) out; (void) room; return 0; }
bool mcp_tag(const uint8_t secret[64], const char *label, const void *text, size_t length, char tag[65])
{
    (void) secret; (void) label; (void) text; (void) length;
    *tag = '\0';
    return false;
}
bool mcp_pairing_id(const uint8_t secret[64], char id[MCP_ID]) { (void) secret; *id = '\0'; return false; }
bool mcp_frame_alone(bool up, const char *bytes, size_t length) { (void) up; (void) bytes; (void) length; return false; }
bool mcp_frame_take(const uint8_t open[MCP_OPEN], bool up, const mcp_ends_t *ends, uint32_t last, uint64_t now, const char *bytes, size_t length,
                    mcp_frame_t *frame)
{
    (void) open; (void) up; (void) ends; (void) last; (void) now; (void) bytes; (void) length; (void) frame;
    return false;
}
size_t mcp_frame_make(const mcp_key_t *key, bool up, const mcp_ends_t *ends, uint32_t sequence, uint64_t expiry, const char *kind,
                      const char *payload, char *out, size_t room)
{
    (void) key; (void) up; (void) ends; (void) sequence; (void) expiry; (void) kind; (void) payload; (void) out; (void) room;
    return 0;
}
bool mcp_session_id(const uint8_t hello[32], const void *welcome, size_t length, char session[MCP_SESSION])
{
    (void) hello; (void) welcome; (void) length;
    *session = '\0';
    return false;
}
bool mcp_up_key(const mcp_key_t *once, const uint8_t open[MCP_OPEN], const char *session, uint8_t key[32]) { (void) once; (void) open; (void) session; (void) key; return false; }
size_t mcp_seal(const uint8_t key[32], const mcp_ends_t *ends, uint32_t sequence, const char *frame, size_t length, uint8_t *out, size_t room)
{
    (void) key; (void) ends; (void) sequence; (void) frame; (void) length; (void) out; (void) room;
    return 0;
}
