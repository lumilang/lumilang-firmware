/* @req DEV-29 @req DEV-14
 * dn/setup/ against the enrolment gate: a board not approved through dn/ota/approve refuses every line, confirm=skip
 * included, and runs none; an approved one runs it. Run by build.yml's "The serial door's keep and Wi-Fi verbs".
 *
 *     cc -Wall -Wextra -Werror -DESP_PLATFORM -DPANEL_MQTT_OTA -o test_setup_mqtt test_setup_mqtt.c -Iguard_shim -I../main \
 *        -I../../components/board_io/include -I../../plugin/host/shim && ./test_setup_mqtt
 */
#include "../main/panel_setup_mqtt.c"

static int fails;
#define CHECK(condition, what) do { if (!(condition)) { printf("  FAIL  %s\n", what); fails++; } else { printf("  ok    %s\n", what); } } while (0)

/* ---- what the receiver reaches outside itself ----------------------------------------------------------------- */
esp_log_level_t host_log_level = ESP_LOG_ERROR;
static const char *s_approval = "unapproved";
const char *panel_ota_mqtt_approval(void) { return s_approval; }
bool panel_ota_unconfirmed(void) { return false; }
bool panel_ota_in_progress(void) { return false; }
bool panel_nvs_text_get(const char *space, const char *key, char *out, size_t size) { (void) space; (void) key; (void) out; (void) size; return false; }
void panel_nvs_erase(const char *space, const char *key) { (void) space; (void) key; }
void panel_confirm_command(char *args) { (void) args; }

/* One piece holds the whole message here. */
bool panel_ota_mqtt_assemble_text(char *text, size_t capacity, int *length, bool *over, const char *data, int data_length, int offset,
                                  int total)
{
    (void) offset;
    (void) total;
    *over = (size_t) data_length >= capacity;
    if (!*over) {
        memcpy(text, data, (size_t) data_length);
        text[data_length] = '\0';
        *length = data_length;
    }
    return true;
}

static int s_runs;
static char s_ran[512];
void panel_setup_remote(const char *fields, void (*say_line)(const char *line))
{
    (void) say_line;
    s_runs++;
    snprintf(s_ran, sizeof(s_ran), "%s", fields);
}

static char s_heard[1024];
static void heard(const char *line) { snprintf(s_heard, sizeof(s_heard), "%s", line); }

static bool publish(const char *leaf, const char *body)
{
    char topic[96];
    int length = snprintf(topic, sizeof(topic), "disp/abc/dn/setup/%s", leaf);
    s_heard[0] = '\0';
    return panel_setup_mqtt_data(topic, length, body, (int) strlen(body), 0, (int) strlen(body), false);
}

int main(void)
{
    panel_setup_mqtt_bind("abc", heard);
    CHECK(publish("line", "confirm=skip") && s_runs == 0 && strstr(s_heard, "not an approved development board"),
          "an unenrolled board refuses confirm=skip and runs nothing");
    CHECK(publish("line", "confirm=skip mirror_x=1") && s_runs == 0, "nor a line it rides in");
    CHECK(publish("line", "part=pcf85063:touch:0x51:-") && s_runs == 0, "nor a part-only line");
    CHECK(publish("restore", "") && s_runs == 0, "nor a restore");
    s_approval = "absent";
    CHECK(publish("line", "confirm=skip") && s_runs == 0, "an approval never given refuses too");
    s_approval = "approved";
    CHECK(publish("line", "confirm=skip") && s_runs == 1 && !strcmp(s_ran, "confirm=skip"), "an enrolled board runs it");
    CHECK(publish("restore", "") && s_runs == 2 && !strcmp(s_ran, "restore"), "and dn/setup/restore");
    puts(fails ? "FAILED" : "all passed");
    return fails != 0;
}
