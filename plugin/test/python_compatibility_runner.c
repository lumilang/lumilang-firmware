/* One probe script run by the python capability as a chip runs it: stdout is the script's, the exit status 0 only if it ran to its end.
 * Built 32-bit by test_python_compatibility.py, so an int past 2^30 overflows as on a chip. @req PLG-171 */
#include <stdio.h>
#include <string.h>

#include "cap_python.h"

static bool nothing_to_get(const char *key, cap_python_value_t *out) { (void) key; (void) out; return false; }
static bool nothing_to_set(const char *key, const char *literal) { (void) key; (void) literal; return true; }
static void nothing_to_redraw(void) {}
static void nothing_to_emit(const char *verb, const double *value) { (void) verb; (void) value; }
static uint32_t no_time(void) { return 0; }

static const cap_python_host_t HOST = { nothing_to_get, nothing_to_set, nothing_to_redraw, nothing_to_emit, no_time };

int main(int count, char **arguments)
{
    static char source[CAP_PYTHON_SOURCE_MAX + 1];
    FILE *file = count == 2 ? fopen(arguments[1], "rb") : NULL;
    if (!file || !cap_python_up(&HOST)) return 2;
    size_t length = fread(source, 1, CAP_PYTHON_SOURCE_MAX, file);
    fclose(file);
    bool ran = cap_python_start(source, length);
    fflush(stdout);
    if (!ran) fprintf(stderr, "%s\n", cap_python_report());
    return ran ? 0 : 1;
}
