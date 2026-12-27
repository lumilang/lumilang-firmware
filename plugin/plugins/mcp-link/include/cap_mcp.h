#ifndef CAP_MCP_H
#define CAP_MCP_H
/* Capability `mcp` 1.0, provided by mcp-link: what a panel's MCP app shows and what a person does there. UI task only. An act is passed on
 * only for input a person made on the panel itself; the app checks that (cap_control_hand_press). @req SEC-29 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "plug.h"

#define CAP_MCP_CODE_MAX 9        /* eight characters and a NUL */
#define CAP_MCP_LABEL_MAX 65
#define CAP_MCP_NUMBER_MAX 10     /* `aecd 9dcb`, the start of the panel's id as the website writes it */

typedef enum {
    CAP_MCP_PAGE_CLOSED,
    CAP_MCP_ABSENT,        /* this image names no pairing service */
    CAP_MCP_NO_TIME,       /* no network, or no network time yet: no code is offered */
    CAP_MCP_REACHING,      /* on the way to the service */
    CAP_MCP_SERVICE_BUSY,  /* it gives no code now; the panel asks again */
    CAP_MCP_CODE,
    CAP_MCP_CHECKING,      /* a code arrived and is being checked */
    CAP_MCP_ASKING,        /* Allow or Refuse */
    CAP_MCP_FINISHING,     /* allowed: the certificate is on its way */
    CAP_MCP_PAIRED,
    CAP_MCP_REFUSED, CAP_MCP_TIMED_OUT, CAP_MCP_FAILED,
    CAP_MCP_TOO_MANY,      /* wrong codes: no code until a hand asks for one */
} cap_mcp_page_t;

typedef struct {
    bool known;                        /* false until what is kept has been read: a panel that just started is not yet an unpaired one */
    cap_mcp_page_t page;
    char code[CAP_MCP_CODE_MAX];
    int valid_s, next_s;               /* of the code shown; until the next one */
    char number[CAP_MCP_NUMBER_MAX];   /* while a code is checked, for a person who compares it with the website's question */
    char asking[CAP_MCP_LABEL_MAX];    /* who asks, masked */
    bool live, connected;              /* trust that has not ended; a session with the service */
    bool ended;                        /* trust that ran out or was taken back; a new code is needed */
    bool replaced;                     /* the account in `asking` would replace `account` */
    char account[CAP_MCP_LABEL_MAX];
    int64_t until;                     /* seconds since 1970 */
    bool renew;                        /* the last day, or the service asked: show the prompt */
    unsigned permissions;              /* a bit per permission, in cap_mcp_permission()'s order */
    bool unsaved;                      /* the last switch of one could not be stored: a withdrawal holds until the restart, a grant is not given */
    const char *refused;               /* why the service would not talk to this panel, or NULL */
} cap_mcp_view_t;

typedef enum {
    CAP_MCP_PAIR, CAP_MCP_LEAVE, CAP_MCP_ALLOW, CAP_MCP_REFUSE, CAP_MCP_RENEW, CAP_MCP_DECLINE, CAP_MCP_GRANT, CAP_MCP_WITHDRAW, CAP_MCP_UNPAIR,
} cap_mcp_act_t;

void cap_mcp_read(cap_mcp_view_t *view);
/* `permission` is GRANT's and WITHDRAW's, 1 to CAP_MCP_PERMISSIONS - 1; 0, screens, is the pairing's own. PAIR's says whether a hand asked just
 * now, which alone offers codes again after too many wrong ones. False when it could not be passed on. */
bool cap_mcp_act(cap_mcp_act_t act, int permission);
#define CAP_MCP_PERMISSIONS 6
const char *cap_mcp_permission(int permission);

/* The verb of the mark over an agent's screen, the way from there to the MCP app. */
#define CAP_MCP_MARK "mcp.open"

/* What waits for the glass, now the caller's: a document, a state for it, or a removal. */
typedef enum { CAP_MCP_NOTHING, CAP_MCP_SCREEN, CAP_MCP_STATE, CAP_MCP_REMOVAL } cap_mcp_mail_t;
cap_mcp_mail_t cap_mcp_mail(plug_doc_t **document, uint32_t *request);
/* What became of it: NULL when it is on the glass, else a reason of the contract. */
void cap_mcp_shown(uint32_t request, const char *why);
/* Whether the agent's screen is what the glass shows; the tools that look at or touch the screen work only then. */
void cap_mcp_on_glass(bool shown);
/* What a person did on that screen; it goes to the service and nowhere else. `value` is a JSON value, NULL for a tap. */
void cap_mcp_input(const char *id, const char *value);

#endif
