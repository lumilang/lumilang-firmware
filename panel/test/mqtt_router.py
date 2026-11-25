"""An MQTT 3.1.1 broker for tests that need what a recorder does not: a publish reaches the clients subscribed, retained messages are kept and
replayed with the retain flag on SUBSCRIBE, and a client's last will is published when its connection drops without a DISCONNECT.

    router = Router(); router.start(); ...dial router.port...; router.inject(topic, payload, retain=False); router.stop()
    python3 panel/test/mqtt_router.py PORT      # in a process of its own

A Recorder with three hooks (see mqtt_recorder.py): no authentication, QoS 1 acknowledged and delivered at QoS 0, no keepalive timers, a dead peer is a
closed socket. `topics` is every topic published, will included. @req MEA-19
"""
import struct

from mqtt_recorder import Recorder, packet, topic_matches


class Router(Recorder):
    def __init__(self, port=0):
        super().__init__(port)
        self.retained = {}
        self.topics = set()

    def published(self, topic, payload, retain):
        self.inject(topic, payload, retain)

    def subscribed(self, connection, filters):
        for topic, payload in list(self.retained.items()):
            if any(topic_matches(wanted, topic) for wanted in filters):
                body = struct.pack("!H", len(topic.encode())) + topic.encode() + payload
                self.send(connection, packet(0x31, body))   # 0x31: PUBLISH with the retain flag

    def closed(self, client, clean):
        entry = next((item for item in reversed(self.clients) if item["client"] == client and item["will"]), None)
        if entry and not clean and self.running:
            self.inject(entry["will"], entry["will_payload"], entry["will_retain"])

    def inject(self, topic, payload, retain=False):
        """Publish as the broker: keep it when retained, deliver it to each subscriber whose filter matches."""
        self.topics.add(topic)
        if retain:
            self.retained[topic] = payload
        self.deliver(topic, payload)


if __name__ == "__main__":   # a router of its own process, so a test's threads and the router do not share one interpreter
    import sys
    import time
    router = Router(int(sys.argv[1]))
    router.start()
    while True:
        time.sleep(60)
