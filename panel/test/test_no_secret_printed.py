#!/usr/bin/env python3
"""No firmware prints a password, a login's secret, a token or a claim, whatever it is asked and at any log level.

    python3 panel/test/test_no_secret_printed.py [--source-only]

Marked passwords (plain, percent-encoded, with quotes, spaces and signs, 63 characters, 64 hex digits) go through the panel's
serial door, the setup page's form, the keyboard's hand-over and the probe's console, all the real sources on the host with
every log level on: right, wrong, cut in two at every place as a reset or a lost byte cuts a line, at the wrong prompt, changed,
forgotten, restored, asked for by `keep`, `id`, `ident`, `help`. No four characters of one may stand in what was printed, in any encoding.
Then the source: no print call takes a value named for a secret, and ESP-IDF's own lines that print one are compiled out.
The one word after `wifi` is a network's name, which may be printed: a password typed there is taken for one.
panel/test/qemu_no_secret_printed.py runs the same on the whole panel image with ESP-IDF's logs at their most verbose.

@req SEC-60
"""
import base64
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


def source():
    wrong = []
    for folder in ("panel/main", "panel/components", "plugin/plugins", "plugin/caps", "loader/main", "probe/main", "probe/components", "components"):
        for path in sorted((ROOT / folder).rglob("*.[ch]")) + sorted((ROOT / folder).rglob("*.inc")):
            name = str(path.relative_to(ROOT))
            if not re.search(r"(^|/)(test|bench|managed_components|build)\w*(/|_)|/test_", name):
                wrong += [f"{found} is printed" for found in printed_secrets(name, path.read_text(errors="replace"))]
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


def selftest():
    """The searches find what they are for."""
    assert leaked("x Kx9W y", "Zq7Kx9Wv") and leaked(base64.b64encode(b"Zq7Kx9Wv").decode(), "Zq7Kx9Wv") and not leaked("nothing", "Zq7Kx9Wv")
    assert leaked("5a71374b78395776", "Zq7Kx9Wv") and leaked("Hj%2B4", "Zq%7K%41x9&Wv=Hj+4G#f2")
    for line in ('ESP_LOGI(TAG, "%s", pass);', 'printf("%s %s", name, s_wifi.password);', 'emit("{\\"p\\":\\"%s\\"}", printable(token));', 'ESP_LOGE(TAG, "a (%s)", have ? s_claim : "");',
                 'puts(pass);', 'fputs(token, stdout);', 'fwrite(s_pwd, 1, n, stdout);', 'ESP_LOG_LEVEL(level, TAG, "%s", bearer);'):
        assert printed_secrets("x", line), line
    for line in ('ESP_LOGI(TAG, "pass %s", pass ? "yes" : "no");', 'printf("%d", (int) token_length);', 'ESP_LOGI(TAG, "no password for %s", ssid);', 'emit("%s", esp_err_to_name(secret_error));'):
        assert not printed_secrets("x", line), line


def main():
    selftest()
    wrong = source()
    if "--source-only" not in sys.argv:
        with tempfile.TemporaryDirectory(prefix="no-secret-") as work:
            wrong += consoles(Path(work))
    print("\n".join("FAIL  " + line for line in wrong) or f"no secret printed: {len(PASSWORDS)} passwords through the door, the form, the keyboard and the probe")
    return 1 if wrong else 0


if __name__ == "__main__":
    sys.exit(main())
