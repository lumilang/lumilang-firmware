"""mocks.py - what an app meets that the python capability does not lend in a document build: lumilang.http, lumilang.websocket and
the panel clock. The same text runs ahead of an app on CPython and on the panel, so both meet the same answers. @req PLG-172"""
import json
import re

# Keys a writer assumed a platform clock fills (the feature sheet names none): preset on both sides, as the sheet leaves unsaid.
CLOCK = {"today": '"2026-12-02"', "date": '"2026-12-02"', "utc": "1764672000", "tz_offset": "60", "weekday": "2",
         "clock_date": '"2026-12-02"', "clock_wday": "2", "clock_hm": '"08:15"', "clock": '"08:15"'}


def _readings():
    return json.dumps({"samples": [{"ts": 1764672000 + 60 * step, "temp": round(21.4 + 0.2 * step, 1)} for step in range(12)]})


def _meters():
    names = ["fridge", "oven", "heater", "washer", "dryer", "tv", "lights", "pump", "desk", "router", "kettle", "ev"]
    return json.dumps({"meters": [{"id": name, "watts": 120 * (step % 4), "kwh_today": round(0.9 + 0.3 * step, 1)}
                                  for step, name in enumerate(names)]})


def _forecast():
    return json.dumps({"city": "Testville", "days": [{"date": "2026-12-0%d" % (3 + step), "hi": 7.5 - step, "lo": -1.2 - step,
                                                      "rain_mm": 0.0 if step % 2 else 2.4, "code": 3 + step} for step in range(5)]})


ROUTES = [
    ("/api/readings", _readings()),
    ("status.json", '{"ssid":"home","rssi":-61,"ip":"192.168.1.44","mac":"AA:BB:CC:00:11:22","uptime_s":93784,"tx_bytes":123456789,"rx_bytes":987654321}'),
    ("/forecast", _forecast()),
    ("/light", '{"on":true,"brightness":80,"color_temp":3200}'),
    ("/relay/", '{"ison":false,"power":12.5}'),
    ("/meters", _meters()),
    ("/logs", "\n".join(["2026-12-02T08:15:03 WARN sensor timeout id=7", "2026-12-02T08:15:09 INFO link up if=eth0",
                         "2026-12-02T08:16:41 ERROR disk full path=/var", "2026-12-02T08:17:00 INFO job done id=12"])),
    ("export.csv", 'name,room,kwh\nOven,kitchen,3.2\n"Fridge, big",kitchen,1.8\nLamp,hall,0.4\n"Desk ""A""",office,1.1\n'),
    ("/state", '{"temperature": 19.5, "target": 21}'),
    ("/value", "21.5"),
]
FALLBACK = b"ok"

_TEMPLATE = '''import lumilang as _real
_ROUTES = %s
class _Reply:
    def __init__(self, body):
        self.status = 200
        self.length = len(body)
        self.content_type = "text/plain"
        self._body = body
    def read(self, size=-1):
        body = self._body
        if size < 0 or size >= len(body):
            self._body = b""
            return body
        self._body = body[size:]
        return body[:size]
    def close(self):
        pass
class _Socket:
    def send(self, data):
        pass
    def recv(self, timeout_ms=0):
        return None
    def close(self):
        pass
class _Http:
    def request(self, method, url, headers=None, body=None, auth=None, timeout_ms=15000):
        for part, reply in _ROUTES:
            if part in url:
                return _Reply(reply)
        return _Reply(%r)
class _Websocket:
    def connect(self, url, timeout_ms=15000):
        return _Socket()
class _LumiLang:
    http = _Http()
    websocket = _Websocket()
    def set(self, *arguments, **keywords):
        return _real.set(*arguments, **keywords)
    def get(self, *arguments):
        return _real.get(*arguments)
    def on(self, verb, handler):
        return _real.on(verb, handler)
    def every(self, milliseconds, handler):
        return _real.every(milliseconds, handler)
    def emit(self, *arguments):
        return _real.emit(*arguments)
    def uptime(self):
        return _real.uptime()
lumilang = _LumiLang()
'''


def compose(source: str) -> tuple[str, int]:
    """(prelude + the app with its `import lumilang` lines dropped, the prelude's line count)."""
    routes = [(part, body.encode()) for part, body in ROUTES]
    prelude = _TEMPLATE % (repr(routes), FALLBACK)
    return prelude + re.sub(r"^(\s*)import lumilang\s*$", r"\1pass", source, flags=re.M), prelude.count("\n")
