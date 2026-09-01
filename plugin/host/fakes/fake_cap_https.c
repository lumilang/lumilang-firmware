/* @req PLG-21
 * A fake of the `https` capability. Exactly cap_https's exposes list.
 *
 * The refusal is the default. An unprogrammed URL answers ESP_ERR_NOT_FOUND
 * rather than an empty 200, because a plugin that treats "no answer" as "an
 * empty catalogue" is a bug this harness should find rather than hide.
 */
#include "cap_https.h"

#include <stdio.h>
#include <string.h>

#include "fakes.h"

#define MAX_R 8

static struct {
    char      match[128];
    char      body[4096];
    esp_err_t err;
} s_r[MAX_R];
static int  s_nr;
static int  s_gets;
static char s_last_url[256];
static char s_last_post[1024];

void fake_https_reset(void)
{
    s_nr = 0;
    s_gets = 0;
    s_last_url[0] = '\0';
    s_last_post[0] = '\0';
}

static int find(const char *url)
{
    for (int i = s_nr - 1; i >= 0; i--) {        /* later rules win */
        if (url && strstr(url, s_r[i].match)) return i;
    }
    return -1;
}

static esp_err_t answer(const char *url, char *buf, size_t cap, size_t *out_len)
{
    s_gets++;
    snprintf(s_last_url, sizeof(s_last_url), "%s", url ? url : "");
    int i = find(url);
    if (i < 0) return ESP_ERR_NOT_FOUND;
    if (s_r[i].err != ESP_OK) return s_r[i].err;
    size_t n = strlen(s_r[i].body);
    /* The real capability refuses a response that does not fit rather than
     * truncating it, and so does this: a truncated JSON document parses to
     * nonsense and nobody notices for a week. */
    if (n + 1 > cap) return ESP_ERR_INVALID_SIZE;
    memcpy(buf, s_r[i].body, n + 1);
    if (out_len) *out_len = n;
    return ESP_OK;
}

/* --- the capability's own surface ------------------------------------- */

esp_err_t cap_https_get(const char *url, char *buf, size_t cap, size_t *out_len)
{
    return answer(url, buf, cap, out_len);
}

esp_err_t cap_https_post(const char *url, const char *content_type,
                         const char *extra_header, const char *body,
                         char *buf, size_t cap, size_t *out_len)
{
    (void) content_type;
    (void) extra_header;
    snprintf(s_last_post, sizeof(s_last_post), "%s", body ? body : "");
    return answer(url, buf, cap, out_len);
}

/* --- what a test may ask it ------------------------------------------- */

void fake_https_reply(const char *url_substr, const char *body)
{
    if (s_nr >= MAX_R) return;
    snprintf(s_r[s_nr].match, sizeof(s_r[s_nr].match), "%s", url_substr);
    snprintf(s_r[s_nr].body, sizeof(s_r[s_nr].body), "%s", body ? body : "");
    s_r[s_nr].err = ESP_OK;
    s_nr++;
}

void fake_https_fail(const char *url_substr, esp_err_t err)
{
    if (s_nr >= MAX_R) return;
    snprintf(s_r[s_nr].match, sizeof(s_r[s_nr].match), "%s", url_substr);
    s_r[s_nr].body[0] = '\0';
    s_r[s_nr].err = err ? err : ESP_FAIL;
    s_nr++;
}

int fake_https_get_count(void) { return s_gets; }

const char *fake_https_last_url(void)
{
    return s_last_url[0] ? s_last_url : NULL;
}

const char *fake_https_last_post_body(void)
{
    return s_last_post[0] ? s_last_post : NULL;
}
