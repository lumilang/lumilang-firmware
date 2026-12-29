/* @req DEV-13 - what the redial tests share: the paired server, and the wait until the next dial. */
#ifndef TEST_MQTT_LINK_REDIAL_HEADER
#define TEST_MQTT_LINK_REDIAL_HEADER

#include "fakes.h"
#include "hostplug.h"

/* The panel boots paired to a WebSocket server and has dialed it once. */
static void boot_paired(void)
{
    fake_reset_all();
    fake_tcp_set_up(ESP_OK);
    fake_ident_provision();
    fake_keep_seed("mqtt-link", "uri", "ws://192.168.1.40:8123/api/lumilang/mqtt");
    fake_keep_seed("mqtt-link", "id", "dfp_0123456789abcdef");
    fake_keep_seed_secret("mqtt-link", "pass", "s3cret");
    hp_boot();
    hp_advance_ms(1000);
    hp_tick();
}

/* Ticks until the next reconnect call, at most `cap` ms; the elapsed ms, or -1. */
static int until_redial(int cap)
{
    int calls = fake_mqtt_reconnect_calls();
    int64_t start = hp_now_ms();
    while (hp_now_ms() - start < cap) {
        hp_advance_ms(50);
        hp_tick();
        if (fake_mqtt_reconnect_calls() != calls) {
            return (int) (hp_now_ms() - start);
        }
    }
    return -1;
}

#endif
