/* @req PLG-49 @req PLG-101
 *
 * plug_open() for an id the set does not carry: the loan of stored bytes to
 * a host app, its end when the host leaves the screen, and the refusals.
 * Real plug.c, a hand-written set and store; no PluginFS, no runtime.
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "plug.h"

static int s_fail, s_pass;

#define CHECK(cond, ...) do {                                   \
    if (cond) { s_pass++; }                                     \
    else { s_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); \
           printf(__VA_ARGS__); printf("\n"); }                 \
} while (0)

static const char MOD[]  = "\0asm\1\0\0\0module";
static const char JUNK[] = "#!lua";

/* ---- a host that runs "modules" and records what it was lent */
static const uint8_t *host_bytes;
static int host_stops, host_reloads;

/* Whether plug_loan_allowed() answered inside the last reload(): for a loan, never while it is given back. */
static bool host_saw_allowed;

static esp_err_t host_reload(const uint8_t *b, size_t n)
{
    if (b && (n < 4 || memcmp(b, "\0asm", 4))) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    host_reloads++;
    host_bytes = b;
    host_saw_allowed = plug_loan_allowed();
    return ESP_OK;
}
static const char *doc(void) { return "{}"; }
static void host_stop(void) { host_stops++; }

/* The launcher's tap verb: the caller's own buffer, which its stop() lets go of. */
static char tapped_verb[16];
static void launcher_stop(void) { memset(tapped_verb, '#', sizeof tapped_verb - 1); }

static const plug_api_t APP = { .view = doc };
static const plug_api_t HOST = { .view = doc, .stop = host_stop, .reload = host_reload };
static const plug_api_t LAUNCHER = { .view = doc, .stop = launcher_stop };

const plug_entry_t g_plug_set[] = {
    { .id = "home",  .title = "Home",  .kind = PLUG_APP, .home = true, .api = &APP },
    { .id = "host",  .title = "Host",  .kind = PLUG_APP, .api = &HOST },
    { .id = "plain", .title = "Plain", .kind = PLUG_APP, .api = &APP },
    { .id = "launcher", .title = "Launcher", .kind = PLUG_APP, .api = &LAUNCHER },
};
const size_t g_plug_count = sizeof(g_plug_set) / sizeof(g_plug_set[0]);
const char g_plug_set_id[] = "test";
const char g_plug_set_canon[] = "home,host,plain,launcher";
void plug_release_owner(const char *owner) { (void) owner; }

/* ---- a store with two entries, which pins what it hands out */
static char pinned_id[32];
static int gives;
static const plug_entry_t *given_host;

static const uint8_t *take(const char *id, size_t *len, char *why, size_t whyn)
{
    CHECK(pinned_id[0] == '\0', "take(%s) while '%s' is still pinned", id, pinned_id);
    const char *b = !strcmp(id, "junk") ? JUNK : !strcmp(id, "gone") ? NULL : MOD;
    if (!b) {
        snprintf(why, whyn, "not on this board's storage");
        return NULL;
    }
    *len = b == MOD ? sizeof(MOD) - 1 : sizeof(JUNK) - 1;
    snprintf(pinned_id, sizeof(pinned_id), "%s", id);
    return (const uint8_t *) b;
}

static void give(const plug_entry_t *host)
{
    gives++;
    given_host = host;
    CHECK(pinned_id[0] != '\0', "give() with nothing pinned");
    if (host) {
        host->api->reload(NULL, 0);
    }
    pinned_id[0] = '\0';
}

static int allows;
static bool yes(void) { return true; }
static bool keep(void) { allows++; return true; }

static const plug_store_t STORE = { take, give, yes, keep };
static const plug_store_t FORGETFUL = { .take = take, .give = give };

/* PLG-150: the store's answer reaches the host of a loan and nobody else. */
static void consent_checks(void)
{
    plug_home();
    CHECK(!plug_loan_allowed() && !plug_loan_allow() && allows == 0, "no loan: nothing allowed, nothing kept");
    plug_open("mod");
    CHECK(host_saw_allowed && plug_loan_allowed(), "the host of a loan reads the yes from its reload() on");
    CHECK(plug_loan_allow() && allows == 1, "and can keep one");
    plug_home();
    CHECK(!host_saw_allowed, "the reload() that gives the loan back reads no yes");
    CHECK(!plug_loan_allowed() && !plug_loan_allow() && allows == 1, "and an ended loan has none");
    CHECK(plug_open("junk") == NULL && !plug_loan_allowed(), "nor a refused one");
    plug_set_store(&FORGETFUL);
    plug_open("mod");
    CHECK(!plug_loan_allowed() && !plug_loan_allow(), "a store that keeps nothing never says yes");
    plug_home();
    plug_set_store(&STORE);
}

static const plug_entry_t *entry(const char *id) { return plug_find(id); }

static const char *last = "";
static void front(const char *id) { last = id; }

/* What main.c keeps in NVS: "!id" until 20 s in front, which no wake here reaches. */
static char saved[32];
static void front_saved(const char *id)
{
    if (id) snprintf(saved, sizeof saved, "!%s", id);
    else saved[0] = '\0';
}

/* A reset: the RAM starts at home, NVS keeps what it had. */
static const plug_entry_t *boot(esp_reset_reason_t reason)
{
    char nvs[sizeof saved];
    snprintf(nvs, sizeof nvs, "%s", saved);
    plug_home();
    snprintf(saved, sizeof saved, "%s", nvs);
    return plug_resume(saved[0] ? saved : NULL, reason);
}

/* The store answers to every name here, those of the image's apps too. @req PLG-198 */
static void image_before_store(void)
{
    plug_start(entry("plain"));
    plug_home();
    int given = gives;
    CHECK(plug_open("plain") == entry("plain") && plug_open("host") == entry("host"), "a name of the image opens the image's app");
    CHECK(plug_resume("plain", ESP_RST_POWERON) == entry("plain"), "at a start too");
    CHECK(!pinned_id[0] && gives == given && !plug_loan_id()[0], "and a stored entry of that name is not even read");
    plug_home();
}

static void resume_checks(void)
{
    /* PLG-101: what a boot opens, and what the front hook is told */
    plug_start(entry("plain"));
    plug_set_front(front);
    CHECK(plug_resume("plain", ESP_RST_POWERON) == entry("plain") && !strcmp(last, "plain"), "saved app reopens");
    plug_home();
    CHECK(last == NULL, "home clears the saved app");
    CHECK(plug_resume("plain", ESP_RST_PANIC) == entry("home"), "a panic opens home");
    CHECK(plug_resume("plain", ESP_RST_TASK_WDT) == entry("home"), "a watchdog opens home");
    CHECK(plug_resume("!plain", ESP_RST_POWERON) == entry("home"), "never stable after a power-on: home");
    CHECK(plug_resume("!plain", ESP_RST_BROWNOUT) == entry("home"), "never stable after a brownout: home");
    CHECK(plug_resume("!plain", ESP_RST_SW) == entry("plain"), "never stable after esp_restart(): reopens");
    CHECK(plug_resume("!plain", ESP_RST_DEEPSLEEP) == entry("plain"), "never stable after a deep-sleep wake: reopens");
    CHECK(plug_resume("gone", ESP_RST_POWERON) == entry("home"), "an id the image lacks: home");
    CHECK(plug_resume(NULL, ESP_RST_POWERON) == entry("home"), "nothing saved: home");
    plug_open("mod");
    CHECK(last == NULL, "a stored app on loan is not saved");
    plug_set_front(NULL);
}

/* The weather screen's life: shown, then wakes of a few seconds and an update restart, none of which may lose it. */
static void wake_cycle_checks(void)
{
    plug_set_front(front_saved);
    plug_home();
    plug_open("plain");
    CHECK(!strcmp(saved, "!plain"), "in front, not yet held 20 s");
    for (int wake = 1; wake <= 3; wake++) {
        CHECK(boot(ESP_RST_DEEPSLEEP) == entry("plain"), "sleep wake %d keeps the app in front", wake);
        CHECK(!strcmp(saved, "!plain"), "and its id is still saved after wake %d", wake);
    }
    CHECK(boot(ESP_RST_SW) == entry("plain"), "an update restart after the wakes reopens it");
    CHECK(boot(ESP_RST_DEEPSLEEP) == entry("plain"), "and the wake after that");
    CHECK(boot(ESP_RST_POWERON) == entry("home") && !saved[0], "a power-on that never proved the app: home, id gone");
    plug_set_front(NULL);
}

/* A design on trial passes: the power going during it brings back what was there before. @req PLG-198 */
static void trial_checks(void)
{
    plug_set_front(front_saved);
    plug_home();
    plug_open("plain");
    snprintf(saved, sizeof saved, "plain");   /* 20 s later */
    CHECK(plug_open(".trial") == entry("host") && !strcmp(saved, "plain"), "a trial leaves the saved app as it is");
    CHECK(boot(ESP_RST_POWERON) == entry("plain"), "a power cut during it: the app before it opens");
    plug_open(".trial");
    plug_back(true);
    CHECK(!strcmp(saved, "!plain"), "its end is told as any app that comes to the front");
    plug_open("mod");
    CHECK(!saved[0], "a stored app that stays is still not the saved one");
    plug_home();
    plug_set_front(NULL);
}

/* The @@OPEN line names the stored app even when the caller's stop() let go of the id it passed. */
static void open_line_checks(void)
{
    plug_home();
    plug_open("launcher");
    snprintf(tapped_verb, sizeof tapped_verb, "mod");
    char console[512] = "";
    fflush(stdout);
    int console_out = dup(STDOUT_FILENO);
    FILE *captured = tmpfile();
    dup2(fileno(captured), STDOUT_FILENO);
    const plug_entry_t *opened = plug_open(tapped_verb);
    fflush(stdout);
    dup2(console_out, STDOUT_FILENO);
    close(console_out);
    rewind(captured);
    console[fread(console, 1, sizeof console - 1, captured)] = '\0';
    fclose(captured);
    CHECK(opened == entry("host"), "a stored app opens from the launcher");
    CHECK(strstr(console, "@@OPEN {\"id\":\"mod\",\"stored\":true,\"host\":\"host\"}") != NULL,
          "@@OPEN names the stored app, not the launcher's freed verb: %s", console);
    plug_home();
}

int main(void)
{
    plug_home();
    CHECK(plug_open("mod") == NULL, "no store registered: refused");
    CHECK(plug_at_home(), "and still home");

    plug_set_store(&STORE);

    /* open, and the host is lent the stored bytes */
    CHECK(plug_open("mod") == entry("host"), "stored module opens on the host");
    CHECK(plug_active() == entry("host"), "host is on screen");
    CHECK(host_bytes == (const uint8_t *) MOD, "host runs the stored bytes");
    CHECK(!strcmp(pinned_id, "mod"), "stored bytes are pinned while open");

    /* home ends the loan, after the host's stop() */
    int stops = host_stops;
    plug_home();
    CHECK(host_stops == stops + 1, "host stopped on the way home");
    CHECK(gives == 1 && given_host == entry("host"), "loan ended with the host");
    CHECK(host_bytes == NULL, "host is back on its own bytes");
    CHECK(pinned_id[0] == '\0', "unpinned once home");

    /* refusals change nothing */
    CHECK(plug_open("junk") == NULL, "bytes no host accepts are refused");
    CHECK(gives == 2 && given_host == NULL, "and handed back with no host");
    CHECK(plug_open("gone") == NULL, "an id the store lacks is refused");
    CHECK(gives == 2, "nothing to give back for it");
    CHECK(plug_at_home(), "screen unchanged by refusals");

    /* another app ends the loan too, and back does not return to it */
    plug_open("mod");
    plug_open("plain");
    CHECK(gives == 3 && host_bytes == NULL, "opening another app ends the loan");
    CHECK(plug_back(true) == PLUG_BACK_POPPED && plug_at_home(),
          "back skips the ended loan and lands home");

    /* the host by its own id is not the loan */
    plug_open("mod");
    CHECK(plug_open("host") == entry("host"), "host by its own id opens");
    CHECK(gives == 4 && host_bytes == NULL && pinned_id[0] == '\0',
          "and runs its own bytes");

    /* a stored open while one is on loan is refused and changes nothing */
    plug_home();
    plug_open("mod");
    int g = gives;
    CHECK(plug_open("other") == NULL, "second stored open refused");
    CHECK(gives == g && !strcmp(pinned_id, "mod") && plug_active() == entry("host")
          && host_bytes == (const uint8_t *) MOD, "and the open loan is untouched");
    CHECK(plug_open("gone") == NULL && gives == g && host_bytes == (const uint8_t *) MOD,
          "a refused id leaves the loan on screen");
    plug_home();

    /* an app in the set that is stopped is not reopened from storage */
    CHECK(plug_stop(entry("plain")) == ESP_OK, "plain stopped");
    g = gives;
    CHECK(plug_open("plain") == NULL, "stopped set app refused, even with bytes stored");
    CHECK(gives == g && pinned_id[0] == '\0' && plug_at_home(), "nothing taken");

    image_before_store();
    resume_checks();
    wake_cycle_checks();
    trial_checks();
    open_line_checks();
    consent_checks();

    printf("%d passed, %d failed\n", s_pass, s_fail);
    return s_fail ? 1 : 0;
}
