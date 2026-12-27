/* test_sonos_app's panel half: plugin/plugins/sonos-app's script as python-host lends it (its network grant), run on
 * the shipped session (CAP_PYTHON_SESSION, no PANEL_DEV_PYTHON) with a renderer double whose frame timer is
 * cap_python_tick(). Each step prints the state keys and waits for "go" on stdin, so test_sonos_app.py can ask the
 * mock what it was sent. @req PLG-124 @req PLG-125 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>

#include "cap_python.h"
#include "esp_log.h"
#include "python_dev.h"

esp_log_level_t host_log_level = ESP_LOG_WARN;

#define KEYS 48

static struct { char key[CAP_PYTHON_KEY_BYTES], literal[CAP_PYTHON_LITERAL_MAX + 1]; } s_keys[KEYS];
static int s_key_count, s_failed;

static int slot_of(const char *key)
{
    for (int slot = 0; slot < s_key_count; slot++)
        if (!strcmp(s_keys[slot].key, key)) return slot;
    return -1;
}

static const char *literal(const char *key)
{
    int slot = slot_of(key);
    return slot < 0 ? "" : s_keys[slot].literal;
}

static bool host_set(const char *key, const char *value)
{
    int slot = slot_of(key);
    if (slot < 0 && s_key_count == KEYS) return false;
    if (slot < 0) slot = s_key_count++;
    snprintf(s_keys[slot].key, sizeof s_keys[slot].key, "%s", key);
    snprintf(s_keys[slot].literal, sizeof s_keys[slot].literal, "%s", value);
    return true;
}

static bool host_get(const char *key, cap_python_value_t *out)
{
    const char *value = literal(key);
    if (!value[0]) return false;
    memset(out, 0, sizeof *out);
    if (value[0] == '"') {
        out->kind = strlen(value) - 2 < sizeof out->text ? CAP_PYTHON_TEXT : CAP_PYTHON_UNREADABLE;
        if (out->kind == CAP_PYTHON_TEXT) memcpy(out->text, value + 1, strlen(value) - 2);
    } else {
        out->kind = CAP_PYTHON_NUMBER;
        out->number = atof(value);
    }
    return true;
}

static void host_redraw(void) {}
static void host_emit(const char *verb, const double *value) { (void) verb, (void) value; }
static const cap_python_host_t HOST = { host_get, host_set, host_redraw, host_emit, python_dev_now_ms, NULL };

/* Frames until `key` reads `value` (or, with `differs`, anything else), `ms` at most. */
static bool frames_until(const char *key, const char *value, bool differs, uint32_t ms)
{
    for (uint32_t began = python_dev_now_ms(); python_dev_now_ms() - began < ms; python_dev_sleep_ms(2)) {
        cap_python_tick(python_dev_now_ms());
        if (!strcmp(literal(key), value) != differs) return true;
    }
    return false;
}

/* The app writes its keys one by one in no fixed order: the first room is up once each key the Python half judges has left its start value. */
static bool first_room_shown(void)
{
    static const char *const START[][2] = {{"status", "\"Suche …\""}, {"track", "\"Suche Lautsprecher\""}, {"artist", "\"\""}, {"album", "\"\""}, {"vol", "0"}};
    for (size_t index = 0; index < sizeof START / sizeof START[0]; index++)
        if (!frames_until(START[index][0], START[index][1], true, 8000)) return false;
    return true;
}

/* The step's keys for the Python half, then its "go". */
static void step(const char *name, bool held)
{
    if (!held) s_failed++;
    printf("STEP %s %s", name, held ? "ok" : "timeout");
    static const char *const SHOWN[] = {"n", "r1", "r2", "sel", "track", "artist", "album", "picture", "has_art", "status", "play", "vol", "ok", "note", "elapsed"};
    for (size_t index = 0; index < sizeof SHOWN / sizeof SHOWN[0]; index++) printf(" %s=%s", SHOWN[index], literal(SHOWN[index]));
    printf("\n");
    fflush(stdout);
    for (;;) {   /* frames keep running while the Python half asks the mock: the app's lumilang.get needs them */
        fd_set ready;
        FD_ZERO(&ready);
        FD_SET(0, &ready);
        struct timeval wait = { 0, 2000 };
        if (select(1, &ready, NULL, NULL, &wait) > 0) break;
        cap_python_tick(python_dev_now_ms());
    }
    char line[16];
    if (!fgets(line, sizeof line, stdin)) exit(2);
}

/* A tap as the document's `on.tap` does it: its `set` first, then the verb. */
static void tap(const char *verb, const char *key, const char *value)
{
    if (key) host_set(key, value);
    cap_python_verb(verb);
}

/* The app's script read from `path`, its grant lent as python-host lends it, and started; false when any step fails. */
static bool app_started(const char *path)
{
    FILE *file = fopen(path, "rb");
    static char source[CAP_PYTHON_SOURCE_MAX + 1];
    size_t length = file ? fread(source, 1, CAP_PYTHON_SOURCE_MAX, file) : 0;
    if (file) fclose(file);
    uint8_t digest[32];
    python_dev_sha256(source, length, digest);
    return length && cap_python_up(&HOST) && cap_python_lend_network(digest) && cap_python_start(source, length);
}

/* The app's document goes and python-host gives the grant back, as on a panel. */
static void app_closed(void)
{
    cap_python_stop();
    cap_python_lend_network(NULL);
}

#define CYCLES 5
typedef struct { size_t bytes; unsigned tasks; char named[256]; } held_t;

static void held_now(held_t *held) { held->bytes = python_dev_held(&held->tasks, held->named, sizeof held->named); }

/* The census back at `start` within `ms` of a close: the worker ends after the app it ran. */
static bool held_back(const held_t *start, held_t *now, uint32_t ms)
{
    for (uint32_t began = python_dev_now_ms();; python_dev_sleep_ms(5)) {
        held_now(now);
        if ((now->bytes == start->bytes && now->tasks == start->tasks) || python_dev_now_ms() - began >= ms) break;
    }
    return now->bytes == start->bytes && now->tasks == start->tasks;
}

/* An app that ends before the next frame still lands its last write, in a shipped image too. @req PLG-124 */
static bool last_write_lands(void)
{
    static const char SOURCE[] = "import lumilang\nlumilang.set(last=1)\n";
    uint8_t digest[32];
    python_dev_sha256(SOURCE, sizeof SOURCE - 1, digest);
    s_key_count = 0;
    bool started = cap_python_lend_network(digest) && cap_python_start(SOURCE, sizeof SOURCE - 1);
    python_dev_sleep_ms(300);   /* no frame while it ends */
    bool landed = started && frames_until("last", "1", false, 1000);
    app_closed();
    return landed;
}

/* Opened and closed CYCLES times in all: every byte and task the session took is back after each close. @req PLG-124 */
static bool cycles_give_back(const char *path, const held_t *start)
{
    held_t now;
    bool back = held_back(start, &now, 3000);
    int closes = 1;
    for (; back && closes < CYCLES; closes++) {
        s_key_count = 0;   /* each open draws a new screen */
        back = app_started(path) && frames_until("ok", "1", false, 8000);
        app_closed();
        back = back && held_back(start, &now, 3000);
    }
    fprintf(stderr, "test_sonos_app: before the first open %s; after %d closes %s\n", start->named, closes, now.named);
    return back;
}

int main(int argc, char **argv)
{
    held_t start;
    held_now(&start);
    if (argc != 2 || !app_started(argv[1])) return 3;

    step("found", frames_until("ok", "1", false, 8000) && frames_until("n", "2", false, 8000) && first_room_shown());
    char was[CAP_PYTHON_LITERAL_MAX + 1];
    snprintf(was, sizeof was, "%s", literal("play"));
    tap("play", "play", !strcmp(was, "1") ? "0" : "1");
    step("play", frames_until("status", !strcmp(was, "1") ? "\"Pausiert\"" : "\"Spielt\"", false, 4000));
    snprintf(was, sizeof was, "%s", literal("track"));
    tap("next", NULL, NULL);
    step("next", frames_until("track", was, true, 4000));
    tap("vol.set", "vol", "40");
    step("volume", frames_until("vol", "40", false, 4000));
    tap("room", "sel", "2");
    step("room", frames_until("vol", "23", false, 4000) && frames_until("switching", "0", false, 4000));   /* Testzimmer's own */
    bool offline = frames_until("ok", "0", false, 8000) && frames_until("status", "\"Offline\"", false, 8000) && cap_python_running();
    tap("next", NULL, NULL);   /* no speaker answers: the app prints that the tap was refused */
    step("offline", offline);
    step("back", frames_until("ok", "1", false, 20000) && cap_python_running());
    app_closed();
    step("closed", cycles_give_back(argv[1], &start));
    step("last_write", last_write_lands());
    printf("DONE %d\n", s_failed);
    return s_failed ? 1 : 0;
}
