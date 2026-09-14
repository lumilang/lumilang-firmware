/* @req PLG-77 - see plug_request.h for what this file is and is not. */
#include "plug_request.h"

#include <stdio.h>
#include <string.h>

const char *plug_request_state_name(plug_request_state_t s)
{
    switch (s) {
    case PLUG_REQUEST_WAITING:    return "waiting";
    case PLUG_REQUEST_ARRIVING:   return "arriving";
    case PLUG_REQUEST_INSTALLED:  return "installed";
    case PLUG_REQUEST_UNANSWERED: return "unanswered";
    default:                      return "none";
    }
}

bool plug_request_id_ok(const char *id)
{
    if (id == NULL || id[0] == '\0' || strlen(id) >= PLUG_REQUEST_ID_LEN) {
        return false;
    }
    for (const char *p = id; *p; p++) {
        bool plain = (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z')
                     || (*p >= '0' && *p <= '9')
                     || *p == '.' || *p == '_' || *p == '-';
        if (!plain) {
            return false;
        }
    }
    return true;
}

size_t plug_request_line(char *out, size_t n, const char *id, const char *have,
                         const char *set, const char *target)
{
    int got = snprintf(out, n,
                       "{\"id\":\"%s\",\"have\":\"%s\",\"set\":\"%s\","
                       "\"target\":\"%s\"}",
                       id ? id : "", have ? have : "",
                       set ? set : "", target ? target : "");
    return got < 0 ? 0 : (size_t) got;
}

const char *plug_request_open(plug_request_t *r, const plug_request_world_t *w,
                              const char *id, int64_t now_us)
{
    if (!plug_request_id_ok(id)) {
        return "that is not a plugin id this board could ask for";
    }
    plug_request_state_t live = plug_request_state(r, w, now_us);
    if (live == PLUG_REQUEST_WAITING || live == PLUG_REQUEST_ARRIVING) {
        return "already asking for one - it gives up on its own after two minutes";
    }
    plug_request_clear(r);
    snprintf(r->id, sizeof(r->id), "%s", id);
    r->asked_us = now_us;
    r->open = true;
    return NULL;
}

void plug_request_baseline(plug_request_t *r, const plug_request_world_t *w)
{
    r->held = w->installed;
    snprintf(r->had_version, sizeof(r->had_version), "%s",
             w->installed ? w->version : "");
    r->had_length = w->installed ? w->length : 0;
}

static bool unchanged_since_asked(const plug_request_t *r,
                                  const plug_request_world_t *w)
{
    return r->held && r->had_length == w->length
           && !strncmp(r->had_version, w->version, PLUG_REQUEST_VERSION_LEN);
}

plug_request_state_t plug_request_state(const plug_request_t *r,
                                        const plug_request_world_t *w,
                                        int64_t now_us)
{
    if (!r->open) {
        return PLUG_REQUEST_NONE;
    }
    /* Installed first, and arriving before the clock. A push that landed
     * answers the request whatever the clock says, and one still streaming
     * past the deadline is being answered right now - calling either of them
     * unanswered because 120 s elapsed would be this file contradicting what
     * the receiver can see. */
    if (w->installed && !unchanged_since_asked(r, w)) {
        return PLUG_REQUEST_INSTALLED;
    }
    if (w->arriving && w->arriving_id != NULL
        && !strncmp(w->arriving_id, r->id, PLUG_REQUEST_ID_LEN)) {
        return PLUG_REQUEST_ARRIVING;
    }
    if (now_us - r->asked_us >= PLUG_REQUEST_WAIT_US) {
        return PLUG_REQUEST_UNANSWERED;
    }
    return PLUG_REQUEST_WAITING;
}

void plug_request_clear(plug_request_t *r)
{
    *r = (plug_request_t) {0};
}
