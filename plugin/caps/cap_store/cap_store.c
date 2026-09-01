/*
 * The store capability: a registry of four function pointers.
 *
 * There is no logic here on purpose. The rules about which URL a panel may
 * follow live in panel/main/store_url.c, where panel/test/test_store_url.c
 * compiles them with cc and asks them the awkward questions; a second answer
 * here would drift from that one. What this file owns is the indirection that
 * lets a plugin call the store without the store's component having to be
 * reachable from a plugin - and without this component reaching into the
 * application, which does not link.
 *
 * Every accessor answers safely when nothing was registered. That is not
 * defensive habit: an image composed with this capability and an application
 * that forgot to register is a real composition mistake, and it should show up
 * as an empty catalogue rather than a crash on the first tap.
 */
/* @req PLG-1 */
#include <stdio.h>

#include "cap_store.h"

static const char *(*s_origin)(void);
static void        (*s_channel)(char *, size_t);
static bool        (*s_set)(char *, size_t);
static esp_err_t   (*s_follow)(const char *, char *, size_t);

void cap_store_provide(const char *(*origin)(void),
                       void (*channel)(char *, size_t),
                       bool (*set)(char *, size_t),
                       esp_err_t (*follow)(const char *, char *, size_t))
{
    s_origin  = origin;
    s_channel = channel;
    s_set     = set;
    s_follow  = follow;
}

const char *cap_store_origin(void)
{
    return s_origin ? s_origin() : "";
}

void cap_store_channel(char *out, size_t n)
{
    if (s_channel) {
        s_channel(out, n);
    } else if (out && n) {
        out[0] = '\0';
    }
}

bool cap_store_set(char *out, size_t n)
{
    return s_set ? s_set(out, n) : false;
}

esp_err_t cap_store_follow(const char *url, char *why, size_t whyn)
{
    if (s_follow) {
        return s_follow(url, why, whyn);
    }
    if (why && whyn) {
        snprintf(why, whyn, "this image has no store");
    }
    return ESP_ERR_INVALID_STATE;
}
