# SEC-72 — An MQTT server a person typed may show designs on the panel and do nothing else

## need

Whoever types the address of an MQTT server on the panel wants to see designs from it. An MQTT server at home often has one
account for every device, so whatever can write to it could otherwise press, update, configure or restart the panel, or
switch its outputs. Home Assistant's server has shown by the code on the glass or its install link that it may.

## accepts

- from a typed server, or an mqtt:// line of the setup page that is no install link, the panel subscribes only to topics under `dn/lumilang/` and acts on no other, subscribed or not; a topic added later is closed until it is put there (`test_mqtt_link_own.c`: every closed topic sent, nothing answered, and the same topics answered for Home Assistant's)
- `docs/mqtt.md` names every topic of the sources and says of each whether a typed server may send it, as the code does (`panel/test/test_mqtt_topics.py`)
- the recovery image takes no order from such a server either (read in `loader/main/link.c`, no test)
- replacing a server leaves nothing of the earlier one: no claim, no pairing, no certificate check (`test_mqtt_link_own.c`)
- a server kept by an earlier firmware keeps what it could do (host tests over a kept server with no mark)
- the address, user and password are typed by hand, never confirmed by a press over the control topic (SEC-63, `test_hand_verbs.py`); the password is in no log line, screen state or report (`test_mqtt_link_own.c`, `test_wifi_picker.c`, `own_server_live.py`)
- where the connection is not encrypted, the password's screen and the waiting screen say so

## note

A server with a certificate no public authority signed is refused: accepting one by its fingerprint is open. The time zone and the brightness are closed too, which is the strict reading.
