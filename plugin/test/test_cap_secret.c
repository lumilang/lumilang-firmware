/* `secret`: whose, for where, and nothing of it left behind. Over keep's double. @req SEC-67 */
#include <stdio.h>
#include <string.h>

#include "cap_keep.h"
#include "cap_secret.h"

static int s_fails, s_checks;
#define ok(cond, what) do { s_checks++; if (!(cond)) { s_fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, what); } } while (0)

#define HUB "https://api.example.com"

static unsigned rows(void)
{
    unsigned count = 0;
    cap_secret_row_t row;
    for (size_t at = 0; at < CAP_SECRET_ROWS + 2; at++) count += cap_secret_row(at, &row);
    return count;
}

static void whose_and_for_where(void)
{
    char out[CAP_SECRET_VALUE_BYTES];
    ok(cap_secret_put("gh", "api", HUB, "one") == ESP_OK && cap_secret_put("other", "api", "http://10.0.2.2:8080", "two") == ESP_OK, "two apps keep one name each");
    ok(cap_secret_use("gh", "api", HUB "/x?y", out, sizeof out) == ESP_OK && !strcmp(out, "one"), "each reads its own");
    ok(cap_secret_use("other", "api", "http://10.0.2.2:8080", out, sizeof out) == ESP_OK && !strcmp(out, "two"), "and the other its own");
    ok(cap_secret_use("gh", "nope", HUB, out, sizeof out) == ESP_ERR_NOT_FOUND && cap_secret_use("third", "api", HUB, out, sizeof out) == ESP_ERR_NOT_FOUND
       && cap_secret_use("", "api", HUB, out, sizeof out) == ESP_ERR_NOT_FOUND && cap_secret_use(NULL, "api", HUB, out, sizeof out) == ESP_ERR_NOT_FOUND, "nobody else has one");
    static const char *const OUTSIDE[] = {"http://api.example.com/", HUB ".evil.example/", HUB "@evil.example/", HUB ":444/", "https://api.example.co", "HTTPS://API.EXAMPLE.COM/", ""};
    for (size_t at = 0; at < sizeof OUTSIDE / sizeof OUTSIDE[0]; at++) {
        strcpy(out, "-");
        ok(cap_secret_use("gh", "api", OUTSIDE[at], out, sizeof out) == ESP_ERR_NOT_ALLOWED && !strcmp(out, "-"), OUTSIDE[at]);
    }
    cap_secret_row_t row;
    ok(rows() == 2 && cap_secret_row(0, &row) && !strcmp(row.app, "gh") && !strcmp(row.name, "api") && !strcmp(row.origin, HUB), "the list has app, name and origin");
    ok(cap_keep_get("secret-0", "value", out, sizeof out) == ESP_ERR_NOT_ALLOWED, "and the value carries keep's secret mark");
}

static void replaced_erased_and_full(void)
{
    char out[CAP_SECRET_VALUE_BYTES], name[2] = "a";
    ok(cap_secret_put("gh", "api", "https://two.example", "new") == ESP_OK && rows() == 2, "a second put replaces");
    ok(cap_secret_use("gh", "api", HUB, out, sizeof out) == ESP_ERR_NOT_ALLOWED && cap_secret_use("gh", "api", "https://two.example/", out, sizeof out) == ESP_OK
       && !strcmp(out, "new"), "value and origin together");
    for (; rows() < CAP_SECRET_ROWS; name[0]++) ok(cap_secret_put("gh", name, HUB, "v") == ESP_OK, "until the rows are taken");
    ok(cap_secret_put("gh", "more", HUB, "v") == ESP_ERR_NO_MEM && rows() == CAP_SECRET_ROWS, "and one more is refused");
    ok(cap_secret_erase("gh", "a") == ESP_OK && cap_secret_erase("gh", "a") == ESP_ERR_NOT_FOUND && rows() == CAP_SECRET_ROWS - 1, "one is erased by its name");
    ok(cap_secret_erase("gh", NULL) == ESP_OK && rows() == 1 && cap_secret_use("other", "api", "http://10.0.2.2:8080/", out, sizeof out) == ESP_OK, "or all of one app, and no other's");
    ok(cap_keep_get("secret-0", "app", out, sizeof out) == ESP_ERR_NOT_FOUND && cap_keep_get("secret-0", "value", out, sizeof out) == ESP_ERR_NOT_FOUND, "with nothing left behind");
}

static void refused(void)
{
    char longest[CAP_SECRET_VALUE_BYTES + 1], origin[CAP_SECRET_ORIGIN_BYTES], out[CAP_SECRET_VALUE_BYTES];
    memset(longest, 'v', sizeof longest);
    longest[CAP_SECRET_VALUE_BYTES] = '\0';
    ok(cap_secret_put("gh", "api", HUB, longest) == ESP_ERR_INVALID_ARG, "a value past keep's bound");
    longest[CAP_SECRET_VALUE_BYTES - 1] = '\0';
    snprintf(origin, sizeof origin, "https://%087d", 0);
    ok(cap_secret_put("fifteen-letters", "fifteen_letters", origin, longest) == ESP_OK
       && cap_secret_use("fifteen-letters", "fifteen_letters", origin, out, sizeof out) == ESP_OK && !strcmp(out, longest), "the longest of everything fits a row");
    cap_secret_erase("fifteen-letters", NULL);
    static const char *const BAD[][4] = {
        {"", "api", HUB, "v"}, {"Gh", "api", HUB, "v"}, {"sixteen-letters-", "api", HUB, "v"}, {"g\"h", "api", HUB, "v"}, {"gh", "", HUB, "v"}, {"gh", "a b", HUB, "v"},
        {"gh", "api", "", "v"}, {"gh", "api", "https://", "v"}, {"gh", "api", "ftp://x", "v"}, {"gh", "api", "https://a/b", "v"}, {"gh", "api", "https://u@a", "v"},
        {"gh", "api", "https://A", "v"}, {"gh", "api", "https://:80", "v"}, {"gh", "api", HUB, ""}, {"gh", "api", HUB, "a b"}, {"gh", "api", HUB, "a\r\nX: y"}, {"gh", "api", HUB, "\xc3\xa9"}};
    for (size_t at = 0; at < sizeof BAD / sizeof BAD[0]; at++)
        ok(cap_secret_put(BAD[at][0], BAD[at][1], BAD[at][2], BAD[at][3]) == ESP_ERR_INVALID_ARG, "a word that is not its shape");
    ok(rows() == 1, "and nothing of a refused one is kept");
}

int main(void)
{
    whose_and_for_where();
    replaced_erased_and_full();
    refused();
    printf("test_cap_secret: %d checks, %d failed\n", s_checks, s_fails);
    return s_fails != 0;
}
