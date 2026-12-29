"""What the password checks share: every form a password can be printed in, and what the serial door is sent. @req SEC-60"""
import base64
import json
import re
from urllib.parse import quote

PIECE = 4


def encodings(secret):
    raw = secret.encode()
    return {secret, quote(secret, safe=""), quote(secret, safe="").lower(), quote(secret), json.dumps(secret)[1:-1],
            json.dumps(secret, ensure_ascii=False)[1:-1], raw.hex(), raw.hex().upper(), raw.hex(" "), base64.b64encode(raw).decode().rstrip("=")}


def leaked(output, secret):
    """The first piece of `secret` that stands in `output` in any encoding, or None."""
    for form in encodings(secret):
        width = 12 if re.fullmatch(r"(?i)([0-9a-f]{2} ?)+", form) and form != secret else PIECE   # shorter hex is any number
        for at in range(len(form) - width + 1):
            piece = form[at:at + width]
            if piece in output and not re.fullmatch(r"[0-9a-f]{4}" if form == secret else r"[%0-9A-Fa-f]{4}", piece):
                return piece
    if re.fullmatch(r"[0-9a-f]{64}", secret):
        return next((secret[at:at + 8] for at in range(57) if secret[at:at + 8] in output), None)
    return None


def door_lines(secret):
    """What a person, the page and a mistake send the serial door with this secret in it."""
    word = quote(secret, safe="")
    board = "setup id=qemu ctrl=ST7789 bus=spi w=320 h=240 sig=1,2,3,4,5,6,7"
    lines = [f"wifi Bench%20Net {secret}", f"wifi Bench%20Net {word}", secret, f"wiif Net {secret}",
             f"{board} ssid=Net pass={word}", f"{board} ssid=Net pass={secret}", f"setup ssid=Net pass={secret}", f"setup pass={word}", f"setup ssid=Net pass={word}x%zz",
             f"setup ssid=Net pass={word}{word}{word}", f"setup id=qemu pass={secret} w=320", f"setup password={word}", "id", "help", "ident", "ident reset", "setup restore",
             f"keep secret mqtt-link pass {secret}", "keep get mqtt-link pass", f"keep set mqtt-link pass {secret}", "keep get mqtt-link pass",
             f"keep set mqtt-link token {secret}", "keep get mqtt-link token", f"keep set mqtt-link uri mqtt://panel:{word}@broker.example:1883",
             "keep get mqtt-link uri", f"keep sett mqtt-link pass {secret}", f"keep secret mqtt-link pa\"ss {secret}", f"keep secret mqtt-link claim {secret}",
             "keep get mqtt-link claim", "keep erase mqtt-link pass", "wifi forget",
             f"setup {secret}", f"setup ssid=Net {secret}", f"setup {word}=1", f"keep secret mqtt-link {secret}", f"keep get mqtt-link {word}", f"keep get {word} pass",
             f"keep set mqtt-link claim {secret}", "keep get mqtt-link claim", f"keep set mqtt-link pairing {secret}", "keep get mqtt-link pairing",
             f"keep erase mqtt-link {word}", f"keep {word}",
             f"secret set gh api https://api.example {secret}", "secret list", f"secret set gh api {secret}", f"secret set gh {secret}", f"secret set gh api https://u:{word}@api.example x",
             f"secret sett gh api https://api.example {secret}", f"secret erase gh {word}", f"secret {secret}", "secret erase gh", "secret list", "id"]
    whole = [f"wifi Net {secret}", f"setup ssid=Net pass={word}", f"keep secret mqtt-link pass {secret}", f"secret set gh api https://api.example {secret}"]
    return lines + [half for line in whole for at in range(line.index(" ") + 1, len(line)) for half in (line[:at], line[at:])]
