/* @req PLG-21 @req PLG-102
 *
 * The `python` capability's double. It runs no script: plugin/test/test_cap_python.py runs the real one on the host.
 *
 * @mirrors plugin/caps/cap_python/cap_python.c
 *   - a script over CAP_PYTHON_SOURCE_MAX is refused, and the report names the bound;
 *   - nothing runs before cap_python_up();
 *   - any other script is refused here, and the report says this double runs none.
 *   - cap_python_lend_network() records the grant a host lent; nothing reaches a network. @req PLG-124
 *   - cap_python_lend_secrets() records the app; cap_python_secret_kept() answers fake_python_kept. @req SEC-67
 */
#include <stdio.h>
#include <string.h>

#include "cap_python.h"
#include "fakes.h"

static const cap_python_host_t *s_host;   /* what the renderer lends a script: a test calls it as one would */
static char s_report[CAP_PYTHON_REPORT_BYTES];

bool cap_python_up(const cap_python_host_t *host)
{
    s_host = host;
    return host != NULL;
}

bool cap_python_ready(void) { return s_host != NULL; }

bool cap_python_start(const char *source, size_t length)
{
    (void) source;
    if (!s_host) return false;
    if (length > CAP_PYTHON_SOURCE_MAX)
        snprintf(s_report, sizeof s_report, "a script of %u bytes is refused: %u is the bound", (unsigned) length,
                 CAP_PYTHON_SOURCE_MAX);
    else
        snprintf(s_report, sizeof s_report, "the host double runs no script (plugin/test/test_cap_python.py does)");
    return false;
}

void cap_python_stop(void) {}

bool cap_python_running(void) { return false; }
void cap_python_no_memory(const char *key) { (void) key; }

bool cap_python_verb(const char *verb)
{
    (void) verb;
    return false;
}

bool cap_python_tick(uint32_t now_ms)
{
    (void) now_ms;
    return false;
}

bool cap_python_due(uint32_t now_ms, uint32_t *wait_ms, bool *frame)
{
    (void) now_ms;
    *wait_ms = 0;
    *frame = false;
    return false;
}

bool cap_python_frame(uint32_t now_ms)
{
    (void) now_ms;
    return false;
}

const char *cap_python_report(void) { return s_report; }

const char *fake_python_over;
const char *cap_python_over(void) { return fake_python_over; }

/* Nothing runs here, so nothing was printed. @req PLG-186 */
size_t cap_python_log(char *out, size_t room)
{
    if (room) out[0] = '\0';
    return 0;
}

static uint8_t s_network[32];
static bool s_network_lent;

bool cap_python_lend_network(const uint8_t digest[32])
{
    s_network_lent = digest != NULL;
    memset(s_network, 0, sizeof s_network);
    if (digest) memcpy(s_network, digest, sizeof s_network);
    return true;
}

const char *fake_python_granted;

bool cap_python_grant_fits(const uint8_t digest[32], const char *script, size_t length)
{
    (void) digest;
    return !fake_python_granted || (strlen(fake_python_granted) == length && !memcmp(script, fake_python_granted, length));
}

static char s_secrets_of[16];

void cap_python_lend_secrets(const char *app) { snprintf(s_secrets_of, sizeof s_secrets_of, "%s", app ? app : ""); }

const char *fake_python_secrets_of(void) { return s_secrets_of; }

const char *fake_python_kept[2];

bool cap_python_secret_kept(const char *app, size_t *row, char *out, size_t room)
{
    (void) app;
    if (*row >= 2 || !fake_python_kept[*row]) return false;
    snprintf(out, room, "%s", fake_python_kept[(*row)++]);
    return true;
}

bool fake_python_network(uint8_t digest[32])
{
    memcpy(digest, s_network, sizeof s_network);
    return s_network_lent;
}
