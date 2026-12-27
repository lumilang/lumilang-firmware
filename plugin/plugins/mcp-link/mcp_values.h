#pragma once
/* @req SEC-29. The numbers of lumilang-interfaces/mcp-panel/values.json, one place each on the panel; plugin/test/test_mcp_link.py
 * fails when one differs. The first block is proposed there and may still change; two entries of it are build settings. */

#ifndef MCP_ASK_ON_PANEL
#define MCP_ASK_ON_PANEL 1              /* 0: a verified code pairs without Allow */
#endif
#ifndef MCP_ENCRYPT_UP
#define MCP_ENCRYPT_UP 1                /* 0: what the panel sends is signed only */
#endif
#define MCP_CODE_CHARACTERS 8
#define MCP_WINDOW_NAME_CHARACTERS 3
#define MCP_CODE_VALID_S 600
#define MCP_CODE_NEW_EVERY_S 300
#define MCP_PAIRING_PAGE_IDLE_S 900
#define MCP_ASK_TIMEOUT_S 60
#define MCP_TRUST_S 604800
#define MCP_RENEW_PROMPT_LAST_S 86400
#define MCP_RENEW_ASK_EVERY_S 86400
#define MCP_PROMPT_DEAF_MS 1000
#define MCP_INPUT_EVERY_MS 500
#define MCP_FAILED_EXCHANGES_PER_CODE_ON_PANEL 30   /* over all codes of the page, until a hand asks for another */

#define MCP_CODE_ALPHABET "0123456789ABCDEFGHJKMNPQRSTVWXYZ"
#define MCP_FRAME_DEFAULT_EXPIRY_S 60
#define MCP_FRAME_EXPIRY_MAX_S 300
#define MCP_RELEASE_EXPIRY_S 2592000
#define MCP_CLOCK_TOLERANCE_S 30
#define MCP_CERTIFICATE_WAIT_S 60
#define MCP_CERTIFICATE_RENEW_AFTER_S 1296000
#define MCP_HELLO_RETRY_S {5, 10, 20, 40, 60}
#define MCP_CALL_ANSWER_EVERY_S 10
#define MCP_RECONNECT_FIRST_S 2
#define MCP_RECONNECT_MAX_S 120
#define MCP_KEEPALIVE_S 60
#define MCP_PAIRING_MESSAGE_MAX 2048
#define MCP_HANDSHAKE_FRAME_MAX 1024

/* A panel with a home server shows no agent screen until it is decided who allows one there (SEC-35, SEC-29). */
#ifndef MCP_SCREEN_BESIDE_SERVER
#define MCP_SCREEN_BESIDE_SERVER 0
#endif
