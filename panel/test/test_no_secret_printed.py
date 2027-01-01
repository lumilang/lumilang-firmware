#!/usr/bin/env python3
"""No firmware prints a password, a login's secret, a token or a claim, whatever it is asked and at any log level.

    python3 panel/test/test_no_secret_printed.py [--source-only]

Marked passwords (plain, percent-encoded, with quotes, spaces and signs, 63 characters, 64 hex digits) go through the panel's
serial door, the setup page's form, the keyboard's hand-over and the probe's console, all the real sources on the host with
every log level on: right, wrong, cut in two at every place as a reset or a lost byte cuts a line, at the wrong prompt, changed,
forgotten, restored, asked for by `keep`, `id`, `ident`, `help`. No four characters of one may stand in what was printed, in any encoding.
Then the source: no print call takes a value named for a secret, and ESP-IDF's own lines that print one are compiled out.
The one word after `wifi` is a network's name, which the door's answer may echo: a password typed there is taken for one.
And no log call prints a network's name, or an address or a host outside <Redact> (SEC-70).
panel/test/qemu_no_secret_printed.py runs the same on the whole panel image with ESP-IDF's logs at their most verbose.

@req SEC-60 @req SEC-70
"""
import base64
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path
from urllib.parse import quote

ROOT = Path(__file__).resolve().parents[2]
PANEL_TEST = Path(__file__).resolve().parent
sys.path.insert(0, str(ROOT / "plugin" / "test"))
sys.path.insert(0, str(PANEL_TEST))
from secretforms import door_lines, leaked  # noqa: E402

PASSWORDS = ["Zq7Kx9Wv", "Zq7Kx9Wv Hj4Gf2Ps Vb8Nc3Rt", 'Zq"7K\'x9\\Wv{Hj}', "Zq%7K%41x9&Wv=Hj+4G#f2", "Zq7=Kx9 Wv=Hj4 w=Gf2",
             "Zq\u00f67K\u00dfx9\u4e2dWvHj", "Zq7Kx9WvHj4Gf2PsVb8Nc3RtYm6Dk5LwQz1XgTjFhBnSrCvMpJkWdGqKzVxHyRf",
             "e9b1c7d35fa2480e9b1c7d35fa2480e9b1c7d35fa2480e9b1c7d35fa2480e9b1"]


def form_bodies(secret):
    word = quote(secret, safe="")
    return [f"ssid=Net&pass={word}", f"ssid=Net&pass={secret}", f"pass={word}", f"ssid=&pass={word}", f"ssid=Net&pass={word}%zz", f"ssid=Net&password={word}",
            f"ssid=Net&pass={word}{word}{word}", f"ssid=Net&pass=longenough1&server=mqtt://panel:{word}@192.168.1.10:1883%23{word}",
            f"ssid=Net&pass=longenough1&server=mqtt://panel:{word}", f"glass Net\t{secret}"]


def probe_lines(secret):
    return [secret, secret.split()[0], f"wifi Net {secret}", f"hello {secret}", f"boot {secret}", f"fingerprint {secret}", f"proof {secret}", f"listen {secret}",
            f"lamp map id=x pass={quote(secret, safe='')}", f"setup ssid=Net pass={quote(secret, safe='')}", f"gpio {secret}", f"display {secret}", f"@1 {secret}"]


def build(work):
    import fuzz_outside_text as host
    for name, target, source in (("door", "setup_line", "print_secrets_door.c"), ("form", "wifi_form", "print_secrets_form.c")):
        sources, includes, seeds = host.TARGETS[target]
        host.TARGETS[name] = ([PANEL_TEST / source, *sources[1:]], includes, seeds)
        if host.build(work, name, "cc", ["-fsanitize=address,undefined"])[1]:
            sys.exit(f"{source} does not build")
    # A folder of its own: other steps make into build/ at the same time (tools/ci_shard.py).
    subprocess.run(["make", "-s", "-C", str(ROOT / "probe" / "test" / "host"), "BUILD=build/nosecret", "build/nosecret/backtest"], check=True, stdout=subprocess.DEVNULL)
    return (("door", [work / "door"], door_lines), ("form", [work / "form"], form_bodies),
            ("probe", [ROOT / "probe/test/host/build/nosecret/backtest", "serve", "fp_t_display_s3"], probe_lines))


def ran(command, lines):
    done = subprocess.run([str(part) for part in command], input="\n".join(lines) + "\n", capture_output=True, text=True, errors="replace", timeout=300)
    return done.returncode, done.stdout + done.stderr


def consoles(work):
    wrong = []
    for name, command, lines_of in build(work):
        for secret in PASSWORDS:
            lines = lines_of(secret)
            code, output = ran(command, lines)
            piece = leaked(output, secret)
            if code or len(output.splitlines()) < len(lines) // 2:
                wrong.append(f"{name}: ended with {code} after {len(output.splitlines())} lines for {len(lines)}: {output[-600:]}")
            if piece:
                wrong.append(f"{name}: {piece!r} of {secret!r} was printed: " + next(line for line in output.splitlines() if piece in line)[:300])
    return wrong


CALL = re.compile(r"\b(ESP_(?:EARLY_|DRAM_)?LOG[EWIDV]|ESP_LOG_BUFFER_\w+|ESP_LOG_LEVEL(?:_LOCAL)?|esp_log_writev?|e?printf|fprintf|fputs|fwrite|esp_rom_printf|ets_printf|puts|emit|probe_emitf|probe_emit_line|reply)\s*\(")
SECRET = re.compile(r"(?i)^(?!RESYNC_TOKEN$|.*(count|length|_len|size|bytes|tries|have|kept|known|_is_|_ok|has_|expired|error|state|kind)\w*$)\w*(passw|passphrase|\bpass$|_pass$|psk|secret|token|credential|private_key|claim|pwd|bearer)\w*$")


def arguments(text, start):
    """The call's text between its parentheses, its strings and comments emptied."""
    depth, at, out = 1, start, []
    while at < len(text) and depth:
        character = text[at]
        if character in "\"'":
            end = at + 1
            while text[end] != character:
                end += 2 if text[end] == "\\" else 1
            out.append('""')
            at = end + 1
            continue
        if text.startswith("/*", at):
            at = text.index("*/", at) + 2
            continue
        depth += {"(": 1, ")": -1}.get(character, 0)
        out.append(character)
        at += 1
    return "".join(out)[:-1]


def printed_secrets(name, text):
    """`file:line name` for every print call that hands over a value named for a secret; a test of one (`pass ? a : b`) is no print."""
    found = []
    for call in CALL.finditer(text):
        for argument in re.split(r",(?![^(]*\))", arguments(text, call.end())):
            handed = re.sub(r"[^?]*\?", "", argument) if "?" in argument else argument
            handed = re.sub(r"\b(sizeof|strlen|strcmp|esp_err_to_name|\w*_(?:name|word))\b\s*\([^()]*\)|&&.*|==.*|!=.*", "", handed)
            if re.match(r"\s*\((unsigned|int|long|size_t)\b[^)]*\)", handed):
                continue
            found += [f"{name}:{text.count(chr(10), 0, call.start()) + 1} {word}" for word in re.findall(r"[A-Za-z_]\w*", handed) if SECRET.match(word)]
    return found


# @req SEC-70: a value that names a board, a network or a server, by the name of what is handed to the print call.
PRIVATE = re.compile(r"^(?![A-Z0-9_]+$)(?i:(?!.*(_len|_size|(?<!ac)count|state|kind|_ok|_id)$)(\w*(ssid|uri|url|host|origin|peer|location|addr|address|server|broker|subnet|account|uuid)|(\w*_)?(bin|base)|(\w*_)?(ip|mac|gw|gateway))(_str|_text|_string)?)$")
NAMES_A_NETWORK = re.compile(r"(?i)^\w*ssid\w*$")
CONVERSION = re.compile(r"%%|%[-+ #0]*(\*|\d+)?(?:\.(\*|\d+))?(?:hh|h|ll|l|z|j|t)?([a-zA-Z])")
LOGS = re.compile(r"\b(ESP_(?:EARLY_|DRAM_)?LOG[EWIDV]|ESP_RETURN_ON_\w+|ESP_GOTO_ON_\w+|e?printf|fprintf|esp_rom_printf|ets_printf|puts|say|reply)\s*\(")
LITERAL = re.compile(r'"((?:[^"\\\n]|\\.)*)"')


def split_call(text, start):
    """The call's arguments, split at the commas of its own parentheses, strings kept."""
    depth, at, parts, last = 1, start, [], start
    while at < len(text) and depth:
        character = text[at]
        if character in "\"'":
            at += 1
            while text[at] != character:
                at += 2 if text[at] == "\\" else 1
        elif text.startswith("/*", at):
            at = text.index("*/", at) + 1
        elif character in "([{":
            depth += 1
        elif character in ")]}":
            depth -= 1
        if depth == 1 and character == "," or not depth:
            parts.append(re.sub(r"/\*.*?\*/", " ", text[last:at], flags=re.S).strip())
            last = at + 1
        at += 1
    return parts


def log_form(name, parts):
    """The call's format with its macros as conversions, and the values handed to it; None for a call with none."""
    skip = 1 if re.match(r"ESP_(EARLY_|DRAM_)?LOG|fprintf", name) else 0
    at = next((i for i, part in enumerate(parts) if i >= skip and re.match(r'(IPSTR\b|MACSTR\b|")', part)), None)
    if at is None:
        return None
    pieces = re.findall(r'"((?:[^"\\\n]|\\.)*)"|\b(IPSTR|MACSTR)\b', parts[at])
    return "".join(literal or ("%" + {"IPSTR": "I", "MACSTR": "M"}[macro] if macro else "") for literal, macro in pieces), parts[at + 1:]


def printed_values(form, values):
    """(where in the format, conversion, the value's last name) for each value printed."""
    values = iter(values)
    for conversion in CONVERSION.finditer(form):
        if conversion.group() == "%%":
            continue
        for star in conversion.group(1, 2):
            if star == "*":
                next(values, None)
        value = next(values, "")
        names = re.findall(r"[A-Za-z_]\w*", re.sub(r"[^?]*\?", "", value) if "?" in value else value)
        yield conversion.start(), conversion.group(3), names[-1] if names else ""


def unmarked(name, text):
    """`file:line name` for every log line that prints an address or an id outside <Redact>, and every one that prints a network's name. A line a
    program reads (it begins with `@@` or `{`) is left as it is: whoever keeps it marks it."""
    found = []
    for call in LOGS.finditer(text):
        split = log_form(call.group(1), split_call(text, call.end()))
        if not split or split[0].startswith(("@@", "{")):
            continue
        for at, kind, last in printed_values(*split):
            where = f"{name}:{text.count(chr(10), 0, call.start()) + 1} {last or kind}"
            inside = split[0][:at].count("<Redact>") > split[0][:at].count("</Redact>")
            if kind == "s" and NAMES_A_NETWORK.match(last):
                found.append(f"{where} (a network's name is never printed)")
            elif (kind in "IM" or kind == "s" and PRIVATE.match(last)) and not inside:
                found.append(f"{where} is printed unmarked")
    return found


def source():
    wrong = []
    for folder in ("panel/main", "panel/components", "plugin/plugins", "plugin/caps", "loader/main", "probe/main", "components"):
        for path in sorted((ROOT / folder).rglob("*.[ch]")) + sorted((ROOT / folder).rglob("*.inc")):
            name = str(path.relative_to(ROOT))
            if not re.search(r"(^|/)(test|bench|managed_components|build)\w*(/|_)|/test_", name):
                wrong += [f"{found} is printed" for found in printed_secrets(name, path.read_text(errors="replace"))]
                wrong += unmarked(name, path.read_text(errors="replace"))
    for project in ("panel", "loader", "probe"):
        text = (ROOT / project / "CMakeLists.txt").read_text()
        if "tools/quiet_secrets.cmake" not in text[text.index("\nproject("):]:
            wrong.append(f"{project}/CMakeLists.txt does not include tools/quiet_secrets.cmake after project()")
        for config in sorted((ROOT / project).glob("sdkconfig.*")):
            bad = re.findall(r"^CONFIG_(?:MBEDTLS_DEBUG_LEVEL_(?:DEBUG|VERBOSE)|WPA_DEBUG_PRINT|ESP_WIFI_DEBUG_PRINT|ESP_WIFI_LOG_LEVEL_VERBOSE)=y", config.read_text(), re.M)
            if "CONFIG_MBEDTLS_DEBUG=y" in config.read_text() and "CONFIG_MBEDTLS_DEBUG_LEVEL_" not in config.read_text():
                bad.append("CONFIG_MBEDTLS_DEBUG without a level (verbose)")
            wrong += [f"{config.relative_to(ROOT)}: {line} prints keys or what is sent before it is encrypted" for line in bad]
    return wrong


CLIENT = """#include <stdio.h>
void esp_http_client_set_url(const char *link) { ESP_LOGE("client", "a link %s", link); }
void esp_http_client_set_redirection(const char *link) { ESP_LOGE("client", "a redirect (%s)", link); }
void elsewhere(const char *word) { ESP_LOGE("client", "failed: %s", word); }
int main(void) { esp_http_client_set_url("http://a/one"); esp_http_client_set_redirection("http://a/two"); elsewhere("timeout"); return 0; }
"""
LOG = """#pragma once
#define ESP_LOG_ERROR 1
#define ESP_LOG_LEVEL_LOCAL(level, tag, format, ...) printf(format "\\n", ##__VA_ARGS__)
"""


def client_lines(work):
    """tools/http_client_log.h over a client of the same function names, and, where ESP-IDF is, that those are its functions."""
    header = ROOT / "tools" / "http_client_log.h"
    (work / "esp_log.h").write_text(LOG)
    (work / "client.c").write_text(CLIENT)
    subprocess.run(["cc", "-std=gnu17", "-Wall", "-Werror", f"-I{work}", "-include", str(header), "-o", str(work / "client"), str(work / "client.c")], check=True)
    said = subprocess.run([work / "client"], capture_output=True, text=True, check=True).stdout.split("\n")[:-1]
    wrong = [] if said == ["link refused", "redirect refused", "failed: timeout"] else [f"tools/http_client_log.h: {said}"]
    client = Path(os.environ.get("IDF_PATH", "/opt/esp/idf")) / "components/esp_http_client/esp_http_client.c"
    if client.exists():
        bodies = re.split(r"^(?=[a-z][^;{]*\)\n\{)", client.read_text(), flags=re.M)
        takes = {re.search(r"(\w+)\(", body)[1] for body in bodies for call in re.findall(r"ESP_LOG[EWI]\((.*?)\);", body, re.S) if re.search(r",\s*(url|client->location)\b", call)}
        known = set(re.findall(r'HTTP_CLIENT_IN\("(\w+)"\)', header.read_text()))
        if takes != known:
            wrong.append(f"ESP-IDF's HTTP client takes up links in {sorted(takes)}, tools/http_client_log.h knows {sorted(known)}")
    return wrong


def selftest():
    """The searches find what they are for."""
    assert leaked("x Kx9W y", "Zq7Kx9Wv") and leaked(base64.b64encode(b"Zq7Kx9Wv").decode(), "Zq7Kx9Wv") and not leaked("nothing", "Zq7Kx9Wv")
    assert leaked("5a71374b78395776", "Zq7Kx9Wv") and leaked("Hj%2B4", "Zq%7K%41x9&Wv=Hj+4G#f2")
    for line in ('ESP_LOGI(TAG, "%s", pass);', 'printf("%s %s", name, s_wifi.password);', 'emit("{\\"p\\":\\"%s\\"}", printable(token));', 'ESP_LOGE(TAG, "a (%s)", have ? s_claim : "");',
                 'puts(pass);', 'fputs(token, stdout);', 'fwrite(s_pwd, 1, n, stdout);', 'ESP_LOG_LEVEL(level, TAG, "%s", bearer);'):
        assert printed_secrets("x", line), line
    for line in ('ESP_LOGI(TAG, "pass %s", pass ? "yes" : "no");', 'printf("%d", (int) token_length);', 'ESP_LOGI(TAG, "no password for %s", ssid);', 'emit("%s", esp_err_to_name(secret_error));'):
        assert not printed_secrets("x", line), line
    for line in ('ESP_LOGI(TAG, "following %s", url);', 'ESP_LOGI(TAG, "up " IPSTR, IP2STR(&ip));', 'printf("%s:%d failed", host, port);', 'say("fetching %s", order->url);',
                 'ESP_LOGW("x", "<Redact>%s</Redact> and %s", host, peer);', 'ESP_LOGI(TAG, "joining <Redact>%s</Redact>", ssid);', 'ESP_LOGI(TAG, "host %.28s", s->address);',
                 'ESP_LOGI(TAG, "%s from %s", version, bin);', 'ESP_LOGI(TAG, "account %s", s_account);'):
        assert unmarked("x", line), line
    for line in ('ESP_LOGI(TAG, "following <Redact>%s</Redact>", url);', 'ESP_LOGI(TAG, "up <Redact>" IPSTR "</Redact>", IP2STR(&ip));', 'ESP_LOGW("i2c_part", "0x%02x: %s", address, why);',
                 'printf("@@NET {\\"ip\\":\\"" IPSTR "\\"}", IP2STR(&ip));', 'ESP_LOGI(TAG, "%u hosts", (unsigned) host_count);'):
        assert not unmarked("x", line), line


def main():
    selftest()
    wrong = source()
    if "--source-only" not in sys.argv:
        with tempfile.TemporaryDirectory(prefix="no-secret-") as work:
            wrong += consoles(Path(work)) + client_lines(Path(work))
    print("\n".join("FAIL  " + line for line in wrong) or f"no secret printed: {len(PASSWORDS)} passwords through the door, the form, the keyboard and the probe")
    return 1 if wrong else 0


if __name__ == "__main__":
    sys.exit(main())
