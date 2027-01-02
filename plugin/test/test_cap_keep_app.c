/* cap_keep.c's half for Python apps over the NVS double: limits, names, a power cut at each write, a full and a damaged store, and
 * an app that writes in a loop. @req PLG-206 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nvs_flash.h"
#include "platform.h"

static int64_t s_now;
static int s_mallocs_fail;
int64_t esp_timer_get_time(void) { return s_now; }
static void *test_malloc(size_t size) { return s_mallocs_fail && s_mallocs_fail-- == 1 ? NULL : malloc(size); }

#define malloc test_malloc
#include "../caps/cap_keep/cap_keep.c"
#undef malloc

esp_log_level_t host_log_level;   /* silent */
const char *esp_err_to_name(esp_err_t code) { (void) code; return "error"; }

static int s_fails, s_checks;
#define ok(held, ...) do { s_checks++; if (!(held)) s_fails++, printf("  FAIL  "), printf(__VA_ARGS__), printf("\n"); } while (0)

static char s_got[CAP_KEEP_APP_QUOTA + 1];
static size_t s_length;
static esp_err_t get(const char *app, const char *name)
{
    memset(s_got, 0, sizeof s_got);
    s_length = CAP_KEEP_APP_QUOTA;
    return cap_keep_app_get(app, name, s_got, &s_length);
}
static esp_err_t set(const char *app, const char *name, const char *text) { return cap_keep_app_set(app, name, text, text ? strlen(text) : 0); }
static bool holds(const char *app, const char *name, const char *text) { return get(app, name) == ESP_OK && s_length == strlen(text) && !memcmp(s_got, text, s_length); }
static void fresh(void)
{
    fake_nvs_reset();
    nvs_flash_init();
    s_now += 100000000000;   /* a day on: whatever was written is paid for */
}

static void names(void)
{
    fresh();
    cap_keep_set("waste", "plan", "a plugin's");
    ok(set("waste", "plan", "{}") == ESP_OK && set("wasted", "plan", "[]") == ESP_OK, "two apps store under one name");
    char value[40];
    ok(holds("waste", "plan", "{}") && holds("wasted", "plan", "[]") && cap_keep_get("waste", "plan", value, sizeof value) == ESP_OK && !strcmp(value, "a plugin's"),
       "and neither meets the other, nor a plugin of the same id");
    ok(set("waste", "", "1") == ESP_ERR_INVALID_ARG && set("waste", "a234567890123456", "1") == ESP_ERR_INVALID_ARG && set("waste", "a23456789012345", "1") == ESP_OK, "a name has 1 to 15 bytes");
    ok(set("", "a", "1") == ESP_ERR_INVALID_ARG && set("Wifi", "a", "1") == ESP_ERR_INVALID_ARG && set("_ai", "a", "1") == ESP_ERR_INVALID_ARG && set("a234567890123456", "a", "1") == ESP_ERR_INVALID_ARG,
       "what is no app's id has no store");
    ok(get("none", "a") == ESP_ERR_NOT_FOUND && get("waste", "none") == ESP_ERR_NOT_FOUND, "nothing stored is not there");
    size_t length = 1;
    ok(cap_keep_app_get("waste", "plan", value, &length) == ESP_ERR_INVALID_SIZE && length == 2, "too small a buffer is told the length");
    ok(cap_keep_app_forget("waste") == ESP_OK && get("waste", "plan") == ESP_ERR_NOT_FOUND && holds("wasted", "plan", "[]") && cap_keep_get("waste", "plan", value, sizeof value) == ESP_OK,
       "an app removed takes its own values alone");
    ok(cap_keep_app_forget("never") == ESP_OK, "and one that stored nothing goes as well");
}

/* Every first letter has a namespace cap_keep.h's calls cannot name. */
static void spaces(void)
{
    for (char app[] = "a"; app[0] <= 'z'; app[0]++) {
        char ns[NS_MAX];
        ok(set(app, "n", "1") == ESP_OK && !ns_of(app, ns) == 0 && ns[0] == 'k' && fake_nvs_has((char[]) { (char) ('!' + app[0] - 'a'), 0 }, "n"), "app %s stores under its own namespace", app);
    }
}

/* What the panel keeps for an app elsewhere: under the app's id with a capital, as an AI's daily count and a person's limits are. */
static void apart(void)
{
    char value[40] = "";
    fresh();
    fake_nvs_put_str("Waste", "ai-used", "20455 10");
    fake_nvs_put_str("Waste", "ai-calls", "2");
    fake_nvs_put_str("Waste", "!token", "secret");
    fake_nvs_put_str("kp.waste", "plan", "a plugin's");
    ok(get("waste", "ai-used") == ESP_ERR_NOT_FOUND && get("waste", "!token") == ESP_ERR_NOT_FOUND, "storage reads nothing that was kept for the app elsewhere");
    ok(set("waste", "ai-used", "0") == ESP_OK && set("waste", "ai-calls", "0") == ESP_OK && set("waste", "!token", "x") == ESP_OK && set("waste", "ai-used", NULL) == ESP_OK
           && set("waste", "plan", "{}") == ESP_OK, "it stores and forgets under the same names");
    nvs_handle_t handle;
    size_t length = sizeof value;
    ok(nvs_open("Waste", NVS_READONLY, &handle) == ESP_OK && nvs_get_str(handle, "ai-used", value, &length) == ESP_OK && !strcmp(value, "20455 10"), "and the day's count is as it was (%s)", value);
    length = sizeof value;
    ok(nvs_get_str(handle, "ai-calls", value, &length) == ESP_OK && !strcmp(value, "2"), "the person's limit too (%s)", value);
    length = sizeof value;
    ok(nvs_get_str(handle, "!token", value, &length) == ESP_OK && !strcmp(value, "secret"), "and a secret (%s)", value);
    ok(cap_keep_app_forget("waste") == ESP_OK && nvs_get_str(handle, "ai-used", NULL, &length) == ESP_OK && nvs_get_str(handle, "ai-calls", NULL, &length) == ESP_OK,
       "an app removed takes what it stored, not what was kept for it");
    nvs_close(handle);
    spaces();
}

/* Each name costs flash the bytes do not show, so their count has a bound of its own. */
static void entries(void)
{
    fresh();
    char name[8];
    for (int at = 0; at < CAP_KEEP_APP_NAMES; at++) {
        snprintf(name, sizeof name, "n%d", at);
        ok(set("waste", name, "0") == ESP_OK, "name %d of %d is stored", at + 1, CAP_KEEP_APP_NAMES);
        s_now += 100000000;
    }
    ok(set("waste", "more", "0") == ESP_ERR_INVALID_SIZE && get("waste", "more") == ESP_ERR_NOT_FOUND, "one name more is refused: each costs flash the bytes do not show");
    ok(set("waste", "n3", "[1, 2]") == ESP_OK && holds("waste", "n3", "[1, 2]"), "a name that is there takes a new value");
    ok(set("other", "more", "0") == ESP_OK, "another app stores after it");
    ok(set("waste", "n0", NULL) == ESP_OK && set("waste", "more", "0") == ESP_OK, "and a forgotten name makes room for one");
}

static void quota(void)
{
    static char big[CAP_KEEP_APP_QUOTA + 2];
    memset(big, 'x', sizeof big);
    fresh();
    ok(cap_keep_app_set("waste", "plan", big, CAP_KEEP_APP_QUOTA - 3) == ESP_ERR_INVALID_SIZE && get("waste", "plan") == ESP_ERR_NOT_FOUND, "the name counts");
    ok(cap_keep_app_set("waste", "plan", big, CAP_KEEP_APP_QUOTA - 4) == ESP_OK && get("waste", "plan") == ESP_OK && s_length == CAP_KEEP_APP_QUOTA - 4, "a value as long as the quota");
    ok(set("waste", "b", "") == ESP_ERR_INVALID_SIZE && get("waste", "b") == ESP_ERR_NOT_FOUND, "then not one more name");
    ok(set("other", "b", "1") == ESP_OK, "which is no other app's loss");
    ok(set("waste", "plan", "short") == ESP_OK && set("waste", "b", "1") == ESP_OK && holds("waste", "plan", "short"), "a shorter value makes room");
    ok(set("waste", "plan", NULL) == ESP_OK && get("waste", "plan") == ESP_ERR_NOT_FOUND && holds("waste", "b", "1"), "and a forgotten one");
    entries();
    fresh();
    set("waste", "plan", "old");
    fake_nvs_available(APP_LEAVES + 2);
    ok(set("waste", "plan", "new") == ESP_ERR_NO_MEM && holds("waste", "plan", "old"), "a panel nearly full refuses, and the old value stays");
    ok(set("waste", "plan", NULL) == ESP_OK && get("waste", "plan") == ESP_ERR_NOT_FOUND, "but still forgets");
    fresh();
    set("waste", "plan", "old");
    fake_nvs_refuse_writes(1);
    ok(set("waste", "plan", "new") != ESP_OK && holds("waste", "plan", "old"), "a write the flash refuses leaves the old value");
}

static void cuts(void)
{
    for (int cut = 0; cut < 6; cut++) {
        fresh();
        set("waste", "plan", "old");
        set("waste", "b", "2");
        fake_nvs_cut_after(cut);
        set("waste", "plan", "new");
        cap_keep_app_forget("other");
        fake_nvs_restart();
        nvs_flash_init();
        ok((holds("waste", "plan", "old") || holds("waste", "plan", "new")) && holds("waste", "b", "2"), "the power cut after %d writes leaves the old value or the new one", cut);
        ok(set("waste", "plan", "again") == ESP_OK && holds("waste", "plan", "again"), "and the next write goes (%d)", cut);
    }
}

static void looped(void)
{
    fresh();
    char text[200];
    int commits = fake_nvs_commit_count(), written = 0;
    set("waste", "plan", "same");
    for (int at = 0; at < 1000; at++) ok(set("waste", "plan", "same") == ESP_OK, "the value that is there already is no write");
    ok(fake_nvs_commit_count() == commits + 1, "of a thousand alike one is written");
    memset(text, 'x', sizeof text);
    fresh();
    for (int second = 0; second < 86400; second++, s_now += 1000000) {
        snprintf(text, sizeof text, "%d", second);
        text[strlen(text)] = 'x';
        esp_err_t result = cap_keep_app_set(second & 1 ? "waste" : "other", "plan", text, 104);
        written += result == ESP_OK;
        ok(result == ESP_OK || result == ESP_ERR_NOT_FINISHED, "a loop's write lands or is told that it is too often");
    }
    /* 200 bytes of flash each: 16,000 at once and 4 a second for a day */
    ok(written >= (16000 + 86399 * 4) / 200 - 1 && written <= (16000 + 86400 * 4) / 200 + 1, "a changed value a second, two apps together: %d of 86400 written in a day", written);
    s_now += 8100000000;
    written = 0;
    for (int second = 0; second < 86400; second++, s_now += 1000000) {   /* a loop, and beside it an app that stores once an hour */
        snprintf(text, sizeof text, "%d", second);
        text[strlen(text)] = 'x';
        written += cap_keep_app_set("waste", "plan", text, 104) == ESP_OK;
        if (second % 3600 == 3599) ok(cap_keep_app_set("other", "plan", text, 104) == ESP_OK, "one app's loop leaves the others their writes (hour %d)", second / 3600);
    }
    ok(written >= (8000 + 86399 * 2) / 200 - 1 && written <= (8000 + 86400 * 2) / 200 + 1, "and takes half of what there is: %d of 86400 written in a day", written);
    s_now += 8100000000;
    for (char app[] = "app-a"; app[4] < 'z'; app[4]++) set(app, "plan", "x");   /* more apps than are remembered */
    ok(set("waste", "plan", "later") == ESP_OK && holds("waste", "plan", "later"), "and after the pause it stores again");
    commits = fake_nvs_commit_count();
    for (int at = 0; at < 1000; at++) set("waste", "plan", at & 1 ? NULL : "x");
    ok(fake_nvs_commit_count() - commits < 200, "storing and forgetting in turn is held too (%d)", fake_nvs_commit_count() - commits);
    for (int at = 0; at < 1000; at++) set("waste", "none", NULL);
    ok(set("waste", "none", NULL) == ESP_OK, "forgetting what is not there is nothing");
}

static void broken(void)
{
    fresh();
    fake_nvs_put_str("7aste", "plan", "a text, not a blob");
    ok(get("waste", "plan") == ESP_ERR_NOT_FOUND, "a value of another kind reads as none");
    fresh();
    set("waste", "plan", "one");
    for (int fail = 1; fail < 3; fail++) {
        s_mallocs_fail = fail;
        esp_err_t result = set("waste", "plan", "two");
        s_mallocs_fail = 0;
        ok(result == ESP_OK && holds("waste", "plan", "two"), "no memory to compare with: written (%d)", fail);
    }
    fake_nvs_restart();   /* not begun again: no store at all */
    ok(set("waste", "plan", "x") != ESP_OK && get("waste", "plan") == ESP_ERR_NOT_FOUND, "a store that did not come up refuses, and reads as empty");
}

int main(void)
{
    names(), apart(), quota(), cuts(), looped(), broken();
    printf("test_cap_keep_app: %d checks, %d failed\n", s_checks, s_fails);
    return s_fails != 0;
}
