#!/usr/bin/env python3
"""live_panel - the panel's own code as a Linux process on the real network: it finds, joins and obeys a real server.

    python3 plugin/host/live_panel.py --out FILE [--with PLUGIN ...]   build the panel and copy it to FILE
    FILE [WIDTH HEIGHT [rect|round]]                    run it; host_live.c lists the commands on stdin

panel/main, mqtt-link and lumilang-remote are compiled unchanged; the browse, the pairing's arithmetic and the TLS with
mqtt-link's certificate checks (ESP-IDF's mbedTLS: test_plug_verify.mbedtls_tree()), the MQTT client (real_esp_mqtt.c: mqtt(s):// and
ws(s)://) and the kept values (CAP_KEEP_DIR) are real, the display, the radio and NVS are the host tier's. PANEL_SEED gives
the panel its identity, so a restart with the same one is the same panel; PANEL_AUTHORITIES names the PEM file of the
authorities it knows in place of the system's. What it cannot show: ESP-IDF, target RAM and timing. @req PROV-2 @req SEC-36 @req SEC-37
"""
import argparse
import concurrent.futures
import fcntl
import hashlib
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path[:0] = [str(HERE), str(ROOT / "panel" / "test"), str(ROOT / "tools")]
import harness  # noqa: E402
import test_plug_verify  # noqa: E402  - crypto_library()

LINK = ROOT / "plugin" / "plugins" / "mqtt-link"
SET = ("launcher", "mqtt-link", "lumilang-remote")


def dates_judged():
    """Whether the panel's own sdkconfig has mbedTLS judge a certificate's dates (SEC-65): the host library is built as the image is."""
    defaults = (ROOT / "panel" / "sdkconfig.defaults").read_text().splitlines()
    return "CONFIG_MBEDTLS_HAVE_TIME_DATE=y" in defaults


def tls_library(crypto_includes, dates_on=None):
    """libtls.a of ESP-IDF's mbedTLS for the host, beside its PSA library; and what its headers need. `dates_on` None: as the image."""
    tree = test_plug_verify.mbedtls_tree()
    includes = [f"-iquote{tree / 'include'}", f"-I{tree / 'include'}", f"-I{tree / 'library'}", *crypto_includes]
    dates_on = dates_judged() if dates_on is None else dates_on
    stamp = hashlib.sha256((str(tree) + ("dates" if dates_on else "")).encode()).hexdigest()[:10]
    folder = harness.BUILD / ("tls-" + stamp)   # as crypto_library(): by the tree, and by whether the dates are judged
    dates = folder / "dates.h"   # as ESP-IDF builds it
    includes.append(f'-DTF_PSA_CRYPTO_USER_CONFIG_FILE="{dates}"')
    library = folder / "libtls.a"
    if library.exists():
        return library, includes
    folder.mkdir(parents=True, exist_ok=True)
    dates.write_text("#ifndef MBEDTLS_HAVE_TIME_DATE\n#define MBEDTLS_HAVE_TIME_DATE\n#endif\n" if dates_on else "#undef MBEDTLS_HAVE_TIME_DATE\n")
    sources = sorted((tree / "library").glob("ssl*.c")) + sorted((tree / "library").glob("x509*.c")) + [tree / "library" / "debug.c"]

    def compile_source(source):
        built = folder / (source.stem + ".o")
        subprocess.run([harness.CC, "-O1", "-w", "-c", *includes, str(source), "-o", str(built)], check=True)
        return str(built)

    with concurrent.futures.ThreadPoolExecutor(max_workers=4) as pool:
        objects = list(pool.map(compile_source, sources))
    subprocess.run(["ar", "rcs", str(library), *objects], check=True)
    return library, includes


def build(plugins=()):
    """The live panel's binary, with `plugins` beside its own set."""
    library, crypto_includes = test_plug_verify.crypto_library()
    harness.MANAGED_ON_HOST["espressif/mqtt"] = lambda: [HERE / "real" / "real_esp_mqtt.c", HERE / "real" / "real_tls.c"]
    harness.HOST_ONLY_SOURCES["mqtt-link"] = [LINK / "mqtt_link_lan.c", LINK / "mqtt_link_mac.c", LINK / "mqtt_link_pair.c"]
    tls, tls_includes = tls_library(crypto_includes)
    harness.HOST_ONLY_DEFS["mqtt-link"] = []   # no build broker: the panel starts with no server
    compose = harness.compose_os

    def composed(ids, name, **choices):
        result, directory, sources, includes, fakes, flags, extra = compose(ids, name, net="real", keep="real", **choices)
        flags[LINK / "mqtt_link_mac.c"] = flags[LINK / "mqtt_link_pair.c"] = list(crypto_includes)
        flags[LINK / "mqtt_link_lan.c"] = ["-U_FORTIFY_SOURCE", "-Drecvfrom=host_receive"]   # host_live.c's, which lets the screen go on
        flags[LINK / "mqtt_link_guest.c"] = ["-Desp_fill_random=host_fill_random"]   # the pairing's code and numbers, from the machine
        for source in (LINK / "mqtt_link.c", LINK / "mqtt_link_tls.c", HERE / "real" / "real_tls.c"):
            flags[source] = [*flags.get(source, []), *tls_includes]
        return result, directory, sources, includes, fakes, flags, [*extra, str(tls), str(library)]

    harness.compose_os = composed
    try:
        return harness.build_os([*SET, *(name for name in plugins if name not in SET)], "live", driver="host_live.c")[0]
    finally:
        harness.compose_os = compose


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--out", type=Path, required=True, help="where the binary goes")
    parser.add_argument("--with", dest="plugins", action="append", default=[], metavar="PLUGIN", help="add this plugin to the set (repeatable)")
    args = parser.parse_args()
    harness.BUILD.mkdir(parents=True, exist_ok=True)
    with open(harness.BUILD / "live.lock", "w") as lock:   # two panels build in one folder, each its own set
        fcntl.flock(lock, fcntl.LOCK_EX)
        shutil.copy(build(args.plugins), args.out)
    print(f"live panel: {args.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
