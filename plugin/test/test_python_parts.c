/* test_python_parts.py's panel half: app scripts one after the other on the shipped session (CAP_PYTHON_SESSION, no
 * PANEL_DEV_PYTHON), each until it sets `done`, over one NVS double that the words between them cut, fill or damage.
 * @req PLG-205 @req PLG-206 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_keep_app.h"
#include "cap_python.h"
#include "cap_time.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "platform.h"
#include "python_dev.h"

esp_log_level_t host_log_level = ESP_LOG_NONE;
const char *esp_err_to_name(esp_err_t code) { (void) code; return "error"; }

static bool s_done;
static bool host_set(const char *key, const char *value)
{
    printf("SET %s %s\n", key, value);
    s_done |= !strcmp(key, "done");
    return true;
}
static void host_redraw(void) {}
static void host_emit(const char *verb, const double *value) { (void) verb, (void) value; }
static bool host_get(const char *key, cap_python_value_t *out) { (void) key, (void) out; return false; }
static const cap_python_host_t HOST = { host_get, host_set, host_redraw, host_emit, python_dev_now_ms, NULL };

static bool now_is(time_t *out) { return time(out) > 0; }
static bool was_asked(void) { return true; }

static char s_source[CAP_PYTHON_SOURCE_MAX + 1];

static size_t script_read(const char *path)
{
    FILE *file = fopen(path, "rb");
    size_t length = file ? fread(s_source, 1, CAP_PYTHON_SOURCE_MAX, file) : 0;
    if (file) fclose(file);
    return length;
}

/* One script to its end; false when the panel did not get back what it lent. */
static bool run(const char *app, const char *path, uint32_t ms)
{
    size_t length = script_read(path);
    unsigned tasks, tasks_after;
    char named[256];
    size_t held = python_dev_held(&tasks, named, sizeof named), left = 0;
    uint8_t digest[32];
    python_dev_sha256(s_source, length, digest);
    s_done = false;
    cap_python_lend_secrets(*app == '-' ? NULL : app);
    if (!length || !cap_python_up(&HOST) || !cap_python_lend_network(digest) || !cap_python_start(s_source, length)) return false;
    for (uint32_t began = python_dev_now_ms(); !s_done && !cap_python_over() && python_dev_now_ms() - began < ms; python_dev_sleep_ms(1)) cap_python_tick(python_dev_now_ms());
    printf("END %s\n", s_done ? "done" : cap_python_over() ? cap_python_over() : "still running");
    cap_python_stop();
    cap_python_lend_network(NULL);
    for (int wait = 0; wait < 400; wait++, python_dev_sleep_ms(10)) {
        left = python_dev_held(&tasks_after, named, sizeof named);
        if (left == held && tasks_after == tasks) return true;
    }
    printf("HELD %zu B and %u tasks over: %s\n", left - held, tasks_after - tasks, named);
    return false;
}

/* test_python_parts <ms> <word> ...: `<app>=<script>` runs one, app `-` one that is not installed; or what happens to the store. */
int main(int argc, char **argv)
{
    nvs_flash_init();
    cap_time_provide(now_is, was_asked, NULL, NULL);
    for (int at = 2; at < argc; at++) {
        char word[300];
        snprintf(word, sizeof word, "%s", argv[at]);
        char *value = strchr(word, '=');
        if (!value) return 2;
        *value++ = '\0';
        if (!strcmp(word, "CUT")) fake_nvs_cut_after(atoi(value));
        else if (!strcmp(word, "RESTART")) fake_nvs_restart(), nvs_flash_init();
        else if (!strcmp(word, "LEFT")) fake_nvs_available((size_t) atoi(value));
        else if (!strcmp(word, "DAMAGE")) fake_nvs_corrupt_next_blob();
        else if (!strcmp(word, "FORGET")) cap_keep_app_forget(value);
        else if (!strcmp(word, "PUT")) {   /* app,name,bytes */
            char *name = strchr(value, ',');
            *name++ = '\0';
            char *bytes = strchr(name, ',');
            *bytes++ = '\0';
            if (cap_keep_app_set(value, name, bytes, strlen(bytes)) != ESP_OK) return 3;
        } else if (!run(word, value, (uint32_t) atoi(argv[1]))) return 5;
    }
    return 0;
}
