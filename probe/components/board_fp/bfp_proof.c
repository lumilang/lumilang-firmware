/* @req HW-39
 * The proof's fields as they arrive (console `proof <url|-> <digits> [colours]`, or dn/setup/proof):
 * an https url or none, two digits, an order of r, g and b. Plain C, no encoder: the setup door's
 * host test parses with it. */
#include "bfp_qr.h"

#include <ctype.h>
#include <string.h>
#include <strings.h>

const char *bfp_proof_check(bfp_proof_t *p)
{
    size_t n = strlen(p->url);
    if (n && strncasecmp(p->url, "https://", 8)) {
        return "the url is not https";
    }
    for (size_t i = 0; i < n; i++) {
        if (!isgraph((unsigned char) p->url[i])) {
            return "the url holds a space or a control character";
        }
    }
    if (strlen(p->digits) != 2 || !isdigit((unsigned char) p->digits[0])
        || !isdigit((unsigned char) p->digits[1])) {
        return "digits must be two digits";
    }
    size_t c = strlen(p->colours);
    for (size_t i = 0; i < c; i++) {
        p->colours[i] = (char) tolower((unsigned char) p->colours[i]);
    }
    if (c && (c != 3 || !strchr(p->colours, 'r') || !strchr(p->colours, 'g')
              || !strchr(p->colours, 'b'))) {
        return "colours must order r, g and b once each";
    }
    return NULL;
}

/* One space-separated word of `s` into out[n]; false when absent or too long. */
static bool word(const char **s, char *out, size_t n)
{
    while (**s == ' ') {
        (*s)++;
    }
    size_t k = strcspn(*s, " ");
    if (!k || k >= n) {
        return false;
    }
    memcpy(out, *s, k);
    out[k] = '\0';
    *s += k;
    return true;
}

const char *bfp_proof_parse_line(const char *args, bfp_proof_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!word(&args, out->url, sizeof(out->url))) {
        return "usage: proof <url|-> <digits> [colours]";
    }
    if (!strcmp(out->url, "-")) {
        out->url[0] = '\0';
    }
    if (!word(&args, out->digits, sizeof(out->digits))) {
        return "digits must be two digits";
    }
    if (*args && !word(&args, out->colours, sizeof(out->colours))) {
        return "colours must order r, g and b once each";
    }
    while (*args == ' ') {
        args++;
    }
    return *args ? "usage: proof <url|-> <digits> [colours]" : bfp_proof_check(out);
}
