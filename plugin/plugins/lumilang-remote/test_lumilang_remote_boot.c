/* @req UI-210
 * What each start shows until its first screen: the panel's boot screen while the network and the server are reached and
 * while a connected server may still send the screen; the app's own words once a person has something to do. Each start
 * is a run of its own, because what a start has shown holds for the rest of it.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "plug.h"
#include "fakes.h"
#include "hostplug.h"

#define TOPIC(leaf) "disp/" FAKE_IDENT_ID "/dn/lumilang/" leaf
#define PAGE "{\"lumilang\":1,\"id\":\"kitchen\",\"root\":{\"type\":\"label\",\"text\":\"hi\"}}"

/* `tenths` of a second, the same view up in every pass. */
static void holds(int tenths, const char *id, const char *what)
{
    int other = 0, count = 0;
    for (int64_t until = hp_now_ms() + tenths * 100; hp_now_ms() < until; count++) {
        hp_tick();
        hp_advance_ms(0);
        other += !hp_doc() || !strstr(hp_doc(), id);
    }
    hp_check(!other, "%s (%d of %d looks saw another screen, the last: %.60s)", what, other, count, hp_doc() ? hp_doc() : "nothing");
}

static void start(esp_err_t network)
{
    fake_reset_all();
    fake_ident_provision();
    fake_tcp_set_up(network);
    hp_boot();
    hp_open("lumilang-remote");
}

static void screen_arrives(void)
{
    fake_mqtt_deliver_retained(TOPIC("state"), "{}");
    fake_mqtt_deliver_retained(TOPIC("doc"), PAGE);
    holds(2, "kitchen", "the server's screen replaces it");
}

static void good_network(void)
{
    start(ESP_OK);
    holds(20, "\"boot\"", "reaching the server: the boot screen");
    fake_mqtt_connect();
    holds(40, "\"boot\"", "connected, the screen on its way: still the boot screen");
    screen_arrives();
    fake_mqtt_disconnect();
    holds(100, "kitchen", "a short drop with the screen up changes nothing");
    fake_mqtt_connect();
    holds(100, "kitchen", "nor does the reconnect");
}

static void slow_network(void)
{
    start(ESP_ERR_INVALID_STATE);
    holds(120, "\"boot\"", "joining a slow network: the boot screen");
    fake_tcp_set_up(ESP_OK);
    holds(30, "\"boot\"", "then reaching the server");
    fake_tcp_set_up(ESP_ERR_INVALID_STATE);
    fake_mqtt_disconnect();
    holds(30, "\"boot\"", "a network that drops again before the first screen");
    fake_tcp_set_up(ESP_OK);
    holds(30, "\"boot\"", "and comes back");
    fake_mqtt_connect();
    screen_arrives();
}

/* The core ends the boot screen after its limits (test_boot_screen.c); from then on the app says what is missing. */
static void no_network(void)
{
    start(ESP_ERR_INVALID_STATE);   /* the network off, or its password wrong */
    holds(150, "\"boot\"", "no network: the boot screen up to its limit");
    plug_boot_end();
    plug_refresh(NULL);
    holds(20, "remote.wait", "past it: the setup screen");
    hp_check(strstr(hp_state_str("sys_detail"), "Settings") != NULL, "which names the way to another network");
}

static void no_server(void)
{
    start(ESP_OK);
    holds(150, "\"boot\"", "no answer: the boot screen up to its limit");
    plug_boot_end();
    plug_refresh(NULL);
    holds(20, "remote.wait", "past it: the setup screen");
    hp_check(strstr(hp_state_str("sys_detail"), "running") != NULL, "which says what to look at");
    fake_mqtt_connect();
    holds(48, "remote.wait", "an answer after that: still the setup screen while a screen may come");
    hp_check(strstr(hp_state_str("sys_title"), "Connecting") != NULL, "in the same words, not that it waits for approval");
    hp_advance_ms(300);
    hp_tick();
    holds(20, "remote.demo", "then the screen that says what to do in Home Assistant");
}

static void late_answer(void)
{
    start(ESP_OK);
    holds(140, "\"boot\"", "a server that takes 14 s: the boot screen");
    fake_mqtt_connect();
    holds(10, "\"boot\"", "then connected");
    plug_boot_end();   /* the core's limit of 15 s */
    plug_refresh(NULL);
    holds(20, "remote.wait", "past the limit, its screen still on the way: the setup screen");
    hp_check(strstr(hp_state_str("sys_title"), "Connecting") != NULL, "which does not say that it waits for approval");
    screen_arrives();
}

/* As after a wake from deep sleep, where the glass keeps its last image and the core's limit does not run. */
static void lost_network(void)
{
    start(ESP_OK);
    holds(20, "\"boot\"", "reaching the server");
    fake_tcp_set_up(ESP_ERR_INVALID_STATE);
    holds(48, "\"boot\"", "a network that drops: the boot screen for a moment");
    holds(12, "\"boot\"", "the network is asked for once a second");
    plug_refresh(NULL);   /* as in refused() */
    holds(20, "remote.wait", "one that stays away is said");
    hp_eq_str(hp_state_str("sys_title"), "No Wi-Fi", "in its own words");
    fake_tcp_set_up(ESP_OK);
    fake_mqtt_connect();   /* before the link was ever seen on its way up again */
    holds(2, "remote.wait", "back at once, its screen on the way: no other screen");
    hp_check(strstr(hp_state_str("sys_title"), "Connecting") != NULL, "which does not say that it waits for approval");
}

static void nothing_to_show(void)
{
    start(ESP_OK);
    holds(20, "\"boot\"", "reaching the server");
    fake_mqtt_connect();
    holds(48, "\"boot\"", "a server with no screen for this panel: the boot screen while one may come");
    hp_advance_ms(300);
    hp_tick();
    holds(20, "remote.demo", "then the screen that says what to do in Home Assistant");
    fake_mqtt_disconnect();
    holds(20, "remote.wait", "a drop after that: the setup screen, not the boot screen again");
}

static void refused(void)
{
    start(ESP_OK);
    holds(20, "\"boot\"", "reaching the server");
    fake_mqtt_refuse(5);
    plug_refresh(NULL);   /* the core asks for the view again while the glass holds the boot screen (main.c's patch()) */
    holds(20, "remote.wait", "a refused panel says so at once");
}

static void (*const starts[])(void) = {good_network, slow_network, no_network, no_server, late_answer, lost_network, nothing_to_show, refused};

int main(int argc, char **argv)
{
    if (argc > 1) {
        starts[atoi(argv[1])]();
        return hp_done("lumilang-remote, one start (plugin)");
    }
    for (size_t index = 0; index < sizeof starts / sizeof *starts; index++) {
        char command[1100];
        int length = snprintf(command, sizeof command, "'%s' %zu", argv[0], index);
        hp_check(length > 0 && (size_t) length < sizeof command && !system(command), "start %zu holds", index);
    }
    return hp_done("lumilang-remote boot screen (plugin)");
}
