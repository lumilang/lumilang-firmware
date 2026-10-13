/* @req PLG-21 @req PLG-102
 *
 * The `python` capability's double. It runs no script: the real capability needs MicroPython's
 * embed package, which plugin/test/test_cap_python.py builds and runs on the host itself.
 *
 * @mirrors plugin/caps/cap_python/cap_python.c
 *   - a script over CAP_PYTHON_SOURCE_MAX is refused, and the report names the bound;
 *   - nothing runs before cap_python_up();
 *   - any other script is refused here, and the report says this double runs none.
 */
#include <stdio.h>

#include "cap_python.h"

static bool s_up;
static char s_report[CAP_PYTHON_REPORT_BYTES];

bool cap_python_up(const cap_python_host_t *host)
{
    s_up = host != NULL;
    return s_up;
}

bool cap_python_ready(void) { return s_up; }

bool cap_python_start(const char *source, size_t length)
{
    (void) source;
    if (!s_up) return false;
    if (length > CAP_PYTHON_SOURCE_MAX)
        snprintf(s_report, sizeof s_report, "a script of %u bytes is refused: %u is the bound", (unsigned) length,
                 CAP_PYTHON_SOURCE_MAX);
    else
        snprintf(s_report, sizeof s_report, "the host double runs no script (plugin/test/test_cap_python.py does)");
    return false;
}

void cap_python_stop(void) {}

bool cap_python_running(void) { return false; }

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

const char *cap_python_report(void) { return s_report; }
