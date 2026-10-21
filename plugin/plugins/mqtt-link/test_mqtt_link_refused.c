/* @req WEB-16
 *
 * A broker that refuses the credentials is named as refused in the settings
 * sheet, through the DISCONNECTED that follows, until a connect succeeds; and
 * cap_mqtt_state() says where the connection is, for the glass. A refused
 * dn/ctrl subscription is a refusal too, never `mqtt up`.
 */
#include <string.h>

#include "cap_control.h"
#include "cap_mqtt.h"
#include "fakes.h"
#include "hostplug.h"

static void link_is(const char *want, const char *what)
{
    const char *n = cap_control_link_get();
    hp_check(n && strcmp(n, want) == 0, "%s (link state was: %s)", what, n ? n : "(none)");
}

static void state_is(cap_mqtt_state_t want, const char *why, const char *what)
{
    hp_advance_ms(1000);                  /* the network is asked at most once a second */
    const char *got_why = "unset";
    cap_mqtt_state_t got = cap_mqtt_state(&got_why);
    hp_check(got == want, "%s (state was %d, wanted %d)", what, (int) got, (int) want);
    hp_check(why ? got_why && strcmp(got_why, why) == 0 : got_why == NULL,
             "%s: why is %s", what, got_why ? got_why : "(null)");
}

int main(void)
{
    fake_reset_all();
    fake_ident_provision();
    fake_tcp_set_up(ESP_ERR_INVALID_STATE);
    hp_boot();
    state_is(CAP_MQTT_JOINING, NULL, "no address yet: joining");
    fake_tcp_set_up(ESP_OK);
    hp_advance_ms(1000);
    hp_tick();
    hp_eq_int(fake_mqtt_live_clients(), 1, "a client is dialling");
    state_is(CAP_MQTT_REACHING, NULL, "an address and no broker yet: reaching");

    fake_mqtt_refuse(5);                       /* mosquitto: not authorized */
    link_is("broker refused: wrong username or password", "a refused password is named, not \"mqtt down\"");
    state_is(CAP_MQTT_REFUSED, "wrong username or password", "a refusal is a state, with its reason");
    fake_mqtt_refuse(4);
    link_is("broker refused: wrong username or password", "and so is a bad username");
    fake_mqtt_refuse(3);
    link_is("broker refused: broker unavailable", "another refusal names its own reason");

    fake_mqtt_connect();
    state_is(CAP_MQTT_UP, NULL, "accepted: up");
    fake_mqtt_subscription_refused("disp/" FAKE_IDENT_ID "/dn/config/power");
    state_is(CAP_MQTT_UP, NULL, "a refused subscription to another topic leaves the link up");
    fake_mqtt_subscription_refused("disp/" FAKE_IDENT_ID "/dn/ctrl");
    link_is("broker refused: control topic", "a refused control topic is named, not \"mqtt up\"");
    state_is(CAP_MQTT_REFUSED, "control topic", "a deaf panel is refused, with the reason");
    fake_mqtt_disconnect();
    link_is("broker refused: control topic", "and stays named through the drop");
    fake_mqtt_connect();
    fake_mqtt_subscribed();
    state_is(CAP_MQTT_UP, NULL, "accepted: up");
    fake_mqtt_disconnect();
    link_is("mqtt down", "once accepted, a later drop is a drop again");
    state_is(CAP_MQTT_REACHING, NULL, "a drop with the network still there: reaching");
    fake_tcp_set_up(ESP_ERR_INVALID_STATE);
    state_is(CAP_MQTT_LOST, NULL, "the network gone after it was there: lost, not joining");
    fake_tcp_set_up(ESP_OK);
    state_is(CAP_MQTT_REACHING, NULL, "the network back: reaching again");

    return hp_done("mqtt-link names a broker refusal (plugin)");
}
