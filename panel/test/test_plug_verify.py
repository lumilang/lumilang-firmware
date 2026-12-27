#!/usr/bin/env python3
"""Build and run test_plug_verify.c: panel/main/plug_verify.c checks rows that tools/mkstore.py signed with
throwaway RSA-3072 keys, against the real PSA library from the ESP-IDF tree (IDF_PATH), and each mutant of
plug_verify.c must make the same test fail.

    python3 panel/test/test_plug_verify.py            build and run
    python3 panel/test/test_plug_verify.py --qemu     the same checks on QEMU esp32s3, against the target's PSA crypto
    python3 panel/test/test_plug_verify.py --help     this text

Exits non-zero if the build fails, a check fails, or a mutant survives (host only; --qemu runs no mutants, and a
boot that prints no verdict within QEMU_SECONDS fails). The PSA objects are built once into a cache directory under
the system temporary directory. No key material is stored: keys are made per run.

@req PLG-108 @req DEV-58
"""
import concurrent.futures
import contextlib
import hashlib
import http.server
import json
import os
import re
import subprocess
import sys
import tempfile
import threading
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
for folder in ("plugin/host", "plugin", "tools"):
    sys.path.insert(0, str(ROOT / folder))

import harness  # noqa: E402  - for CC only
import imagefacts  # noqa: E402
import ota_signature  # noqa: E402
import mkstore  # noqa: E402
import plugc  # noqa: E402
import test_blend_pie  # noqa: E402  - its QEMU esp32s3 lookup and flash merge

VERIFY_SOURCE = ROOT / "panel" / "main" / "plug_verify.c"
HEX_TEXT = ROOT / "panel" / "components" / "hex_text"
PAYLOAD = bytes(range(200)) * 3
QEMU_SECONDS = 120

# Each mutant removes one check; the test must fail for it. `old` must occur once, so a refactor cannot neutralise a mutant.
MUTANTS = [
    ("the signature is never checked",
     "signature_verifies(digest, signature, key, key_length) ? PLUG_VERIFY_OK : PLUG_VERIFY_BAD_SIGNATURE",
     "PLUG_VERIFY_OK"),
    ("an unsigned native row passes", "if (signature_hex == NULL) {\n        return PLUG_VERIFY_UNSIGNED;",
     "if (signature_hex == NULL) {\n        return PLUG_VERIFY_OK;"),
    ("every kind is exempt", 'row->kind != NULL && strcmp(row->kind, "python") == 0', "row->kind != NULL"),
    ("the version is not signed", ' && hash_line(&hash, "version", row->version)', ""),
    ("the requires are not signed", ' && hash_list(&hash, "requires", row->requires, row->require_count)', ""),
    ("a missing key passes on", "key == NULL || key_length == 0", "0"),
    ("the fetched hash is not compared", " || memcmp(digest, expected, HASH_BYTES) != 0", ""),
    ("the fetched length is not compared", " || bytes->count != row->byte_count", ""),
    ("a manifest's signature is never checked", "if (!signature_verifies(digest, signature, key, key_length)) {", "if (0) {"),
    ("a manifest without its line passes", "|| memcmp(line, MANIFEST_SIGNATURE, sizeof MANIFEST_SIGNATURE - 1) != 0", ""),
    ("a manifest's line may join the JSON", "if (line[-1] != '\\n' || ", "if ("),
    ("a manifest passes without a key", "if (key_length == 0 || key == NULL) {", "if (0) {"),
    ("a signature in capitals is read", "hex_decode_lowercase(signature_hex,", "hex_decode(signature_hex,"),
    ("a manifest's signature in capitals is read", "hex_decode_lowercase(line + sizeof", "hex_decode(line + sizeof"),
    ("a digest in capitals is read", "hex_decode_lowercase(row->sha256_hex,", "hex_decode(row->sha256_hex,"),
    ("a manifest's signed bytes include its line", "*signed_length = length - line_length;", "*signed_length = length;"),
]


def run(command, **options):
    return subprocess.run(command, capture_output=True, text=True, **options)


def mbedtls_tree():
    """ESP-IDF's mbedTLS sources: the installed tree's (IDF_PATH), else the same commit fetched alone (deps/mbedtls.json)."""
    idf = os.environ.get("IDF_PATH")
    if idf:
        return Path(idf) / "components" / "mbedtls" / "mbedtls"
    return harness.fetchdep.source_dir(HERE / "deps" / "mbedtls.json")


def crypto_library():
    """libpsa.a of that mbedTLS's PSA crypto built for the host, cached by the tree's path and mbedtls version."""
    tree = mbedtls_tree() / "tf-psa-crypto"
    if not tree.is_dir():
        sys.exit(f"test_plug_verify: {tree} does not exist")
    cache = Path(tempfile.gettempdir()) / ("plug-verify-psa-" + hashlib.sha256(str(tree).encode()).hexdigest()[:10])
    library = cache / "libpsa.a"
    if library.exists():
        return library, crypto_includes(tree, cache)
    scratch = Path(tempfile.mkdtemp(prefix="psa-build-"))
    (scratch / "shim" / "mbedtls").mkdir(parents=True)
    for header in ("bignum.h", "ecp.h"):   # the ESP port's hardware hooks, which the host does not have
        (scratch / "shim" / "mbedtls" / header).write_text("")
    includes = crypto_includes(tree, scratch)
    sources = [source for folder in ("core", "drivers/builtin/src", "platform", "utilities", "extras")
               for source in sorted((tree / folder).glob("*.c"))
               if source.stem not in ("memory_buffer_alloc", "threading", "tf_psa_crypto_config")]

    def compile_source(source):
        done = run([harness.CC, "-O1", "-w", "-c", *includes, str(source), "-o", str(scratch / (source.stem + ".o"))])
        return source.name, done

    with concurrent.futures.ThreadPoolExecutor(max_workers=4) as pool:
        for name, done in pool.map(compile_source, sources):
            if done.returncode:
                sys.exit(f"test_plug_verify: compiling {name} failed:\n{done.stderr[-2000:]}")
    objects = [str(path) for path in sorted(scratch.glob("*.o"))]
    done = run(["ar", "rcs", str(scratch / "libpsa.a"), *objects])
    if done.returncode:
        sys.exit(f"test_plug_verify: ar failed: {done.stderr}")
    cache.parent.mkdir(exist_ok=True)
    try:
        scratch.rename(cache)
    except OSError:   # another run won the race; its cache is as good
        pass
    return library, crypto_includes(tree, cache)


def crypto_includes(tree, shim_parent):
    folders = ["include", "drivers/builtin/include", "drivers/builtin/include/mbedtls/private", "core",
               "drivers/builtin/src", "platform", "utilities", "dispatch", "extras", "drivers/everest/include",
               "drivers/p256-m", "drivers/p256-m/p256-m"]
    return [f"-I{tree / folder}" for folder in folders] + [f"-I{shim_parent / 'shim'}"]


def make_key(directory, name):
    path = directory / f"{name}.pem"
    done = run(["openssl", "genrsa", "-out", str(path), "3072"])
    if done.returncode:
        sys.exit(f"test_plug_verify: openssl genrsa failed: {done.stderr}")
    return path.read_text().strip()


def source_byte_array(name, data):
    return f"static const uint8_t {name}[] = {{{','.join(str(byte) for byte in data)}}};\n"


def source_string_array(name, items):
    return f"static const char *const {name}[] = {{{','.join(chr(34) + item + chr(34) for item in items)}}};\n"


def write_fixture(directory):
    release, dev = make_key(directory, "release"), make_key(directory, "dev")
    row = {"id": "demo-module", "kind": "wasm", "version": "1.2.3", "bytes": len(PAYLOAD),
           "sha256": hashlib.sha256(PAYLOAD).hexdigest(), "targets": ["esp32s3", "esp32c3"],
           "requires": ["display ^1", "network ^1"]}
    expected = ("plug-row-v1\nid=demo-module\nkind=wasm\nversion=1.2.3\nbytes=600\nsha256=" + row["sha256"]
                + "\ntarget=esp32s3\ntarget=esp32c3\nrequires=display ^1\nrequires=network ^1\n").encode()
    if mkstore.canonical_row(row) != expected:
        sys.exit("test_plug_verify: mkstore.canonical_row changed; panel/main/plug_verify.c hashes the old format")
    signature_release, signature_dev = mkstore.sign_row(row, release), mkstore.sign_row(row, dev)
    # The key bytes the image embeds are the ones plugc derives, so that derivation is under test too.
    keys = {}
    for name, pem in (("RELEASE_KEY", release), ("DEV_KEY", dev)):
        (directory / name).mkdir()
        flag = plugc.verify_key_flag(directory / name, pem)
        keys[name] = Path(flag.split("=", 1)[1].strip()).read_bytes()
    flipped = ("0" if signature_release[0] != "0" else "1") + signature_release[1:]
    text = '#include <stdint.h>\n' + source_byte_array("PAYLOAD", PAYLOAD)
    for name, key in keys.items():
        text += source_byte_array(name, key)
    text += (f'#define SIGNATURE_RELEASE "{signature_release}"\n#define SIGNATURE_DEV "{signature_dev}"\n'
             f'#define SIGNATURE_RELEASE_FLIPPED "{flipped}"\n#define SIGNATURE_RELEASE_SHORT "{signature_release[:-2]}"\n'
             f'#define SIGNATURE_RELEASE_UPPERCASE "{signature_release.upper()}"\n'
             f'#define ROW_ID "{row["id"]}"\n#define ROW_KIND "{row["kind"]}"\n#define ROW_VERSION "{row["version"]}"\n'
             f'#define ROW_SHA256 "{row["sha256"]}"\n#define ROW_SHA256_OTHER "{"0" * 64}"\n'
             f'#define ROW_SHA256_UPPERCASE "{row["sha256"].upper()}"\n')
    text += source_string_array("ROW_TARGETS", row["targets"]) + source_string_array("ROW_REQUIRES", row["requires"])
    # @req OTA-2 - the manifest as tools/imagefacts.py signs it: the JSON line, then `sig <hex>` over every byte before it.
    body = '{"version":"0.1.2+aa.bb","url":"panel.bin","target":"esp32s3"}\n'
    line = lambda pem, signed: f"{imagefacts.SIGNATURE_LINE}{imagefacts.sign_bytes(signed.encode(), pem)}\n"
    manifests = {"MANIFEST_BODY": body, "MANIFEST_RELEASE": body + line(release, body), "MANIFEST_DEV": body + line(dev, body),
                 "MANIFEST_UNSIGNED": body}
    manifests["MANIFEST_CHANGED"] = manifests["MANIFEST_RELEASE"].replace("0.1.2", "0.1.3")
    manifests["MANIFEST_TRAILING"] = manifests["MANIFEST_RELEASE"] + "\n"
    manifests["MANIFEST_RELABELLED"] = manifests["MANIFEST_RELEASE"].replace("\nsig ", "\nsix ")
    manifests["MANIFEST_UPPERCASE"] = body + imagefacts.SIGNATURE_LINE + imagefacts.sign_bytes(body.encode(), release).upper() + "\n"
    manifests["MANIFEST_JOINED"] = body.rstrip("\n") + line(release, body.rstrip("\n"))
    text += "".join(f"#define {name} {json.dumps(value)}\n" for name, value in manifests.items())
    (directory / "fixture.h").write_text(text)
    return release, dev


def check_plugc_embeds_only_with_a_signing_key(directory, pem):
    directory.mkdir()
    target = {"chip": "esp32s3"}
    ok = plugc.verify_key_flag(directory, plugc.signing_key(target, {plugc.SIGN_ENV: pem}))
    unsigned = plugc.verify_key_flag(directory, plugc.signing_key(target, {}))
    other_chip = plugc.verify_key_flag(directory, plugc.signing_key({"chip": "esp32"}, {plugc.SIGN_ENV: pem}))
    quad = plugc.verify_key_flag(directory, plugc.signing_key(target, {plugc.SIGN_ENV: pem, plugc.PSRAM_ENV: "quad"}))
    if not (ok.startswith("-DPLUG_VERIFY_KEY_FILE=/") and unsigned == other_chip == quad == "-DPLUG_VERIFY_KEY_FILE= "):
        sys.exit(f"test_plug_verify: the key is embedded off the signed-OTA condition: {ok!r} {unsigned!r} {other_chip!r} {quad!r}")


class Quiet(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *arguments):
        pass


def release_image(pem):
    """The last sector of an image `pem` signed: a signature block holding its key, as espsecure lays it out."""
    block = bytearray(imagefacts.SIG_SECTOR)
    block[0] = 0xE7
    block[imagefacts.KEY_AT:imagefacts.KEY_AT + imagefacts.KEY_LEN] = ota_signature.key_block(ota_signature.pem_modulus(pem), 65537)
    return bytes(block)


def check_lab_build_embeds_the_manifest_signer(directory, release, dev):
    """DEV-58: a lab build signed with the manifest's dev key embeds the release key, read off the site; nothing else does."""
    directory.mkdir()
    (directory / "release.bin").write_bytes(release_image(release))
    rows = [{"key": "release", "digest": ota_signature.pem_key_digest(release), "url": "release.bin"},
            {"key": "dev", "digest": ota_signature.pem_key_digest(dev), "url": "dev.bin"}]
    body = json.dumps({"version": "0.1.2+aa.bb", "url": "release.bin", "target": "esp32s3", "images": rows}) + "\n"
    for name, pem in (("good.json", release), ("forged.json", dev)):
        (directory / name).write_text(body + f"{imagefacts.SIGNATURE_LINE}{imagefacts.sign_bytes(body.encode(), pem)}\n")
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), lambda *arguments: Quiet(*arguments, directory=str(directory)))
    threading.Thread(target=server.serve_forever, daemon=True).start()
    origin = f"http://127.0.0.1:{server.server_address[1]}/"
    lab = lambda name, **more: {plugc.LAB_ENV: "lab", plugc.MANIFEST_ENV: origin + name, **more}
    try:
        expected = Path(plugc.verify_key_flag(directory, release).split("=", 1)[1].strip()).read_bytes()
        verdicts = {"a lab build signed with the dev row's key embeds the release key": plugc.manifest_signer(dev, lab("good.json")) == expected,
                    "a build signed with another key embeds its own": plugc.manifest_signer(release, lab("good.json")) is None,
                    "outside a lab nothing is fetched": plugc.manifest_signer(dev, {plugc.MANIFEST_ENV: origin + "good.json"}) is None,
                    "a manifest the release image's key did not sign is not trusted": plugc.manifest_signer(dev, lab("forged.json")) is None,
                    "an unreadable manifest embeds the signing key": plugc.manifest_signer(dev, lab("missing.json")) is None,
                    "the flag writes the signer it is given": Path(plugc.verify_key_flag(directory, dev, b"signer").split("=", 1)[1].strip()).read_bytes() == b"signer"}
    finally:
        server.shutdown()
    if failed := [what for what, ok in verdicts.items() if not ok]:
        sys.exit("test_plug_verify: " + "; ".join(failed))


def build_and_run(directory, library, includes, source, name, warnings_are_errors):
    binary = directory / name
    # The sanitizers catch a fixture read past its array, which the target turns into a crash; mutants skip them for speed.
    flags = ["-Wall", "-Wextra"] + (["-Werror", "-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
                                    if warnings_are_errors else [])
    command = [harness.CC, *flags, "-O1", "-g", "-o", str(binary), f"-I{directory}", f"-I{HERE.parent / 'main'}",
               f"-I{HEX_TEXT / 'include'}", *includes, str(HERE / "test_plug_verify.c"), str(source), str(HEX_TEXT / "hex_text.c"),
               str(library)]
    built = run(command)
    if built.returncode:
        sys.exit(f"test_plug_verify: build of {name} failed:\n{built.stderr}")
    return run([str(binary)])


def run_on_qemu():
    """Builds panel/test/plug_verify_target with a fresh fixture and boots it on QEMU esp32s3; 0 when every check passed."""
    build_directory = Path(tempfile.gettempdir()) / "plug_verify_target_build"
    with tempfile.TemporaryDirectory(prefix="plug-verify-") as scratch:
        write_fixture(Path(scratch))
        built = test_blend_pie.sh(f"idf.py -C {HERE / 'plug_verify_target'} -B {build_directory} "
                                  f"-DSDKCONFIG={build_directory}/sdkconfig -DFIXTURE_DIR={scratch} build",
                                  capture_output=True, text=True)
        if built.returncode:
            sys.exit(f"test_plug_verify: target build failed\n{built.stdout[-3000:]}{built.stderr[-2000:]}")
    console = []
    qemu = subprocess.Popen([test_blend_pie.qemu_bin(), "-nographic", "-M", "esp32s3", "-drive",
                             f"file={test_blend_pie.merge(build_directory)},if=mtd,format=raw", "-serial", "mon:stdio"],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL, text=True)
    deadline = threading.Timer(QEMU_SECONDS, qemu.kill)   # a hung image ends the read as a failure
    deadline.start()
    try:
        for line in qemu.stdout:
            console.append(line)
            if line.startswith("@@VERIFY exit") or re.search(r"Guru Meditation|abort\(\)|panic", line):
                break
    finally:
        deadline.cancel()
        qemu.kill()
    text = "".join(console)
    print("".join(line for line in console if "checks," in line or "FAIL" in line or line.startswith("@@VERIFY")), end="")
    if not re.search(r"^@@VERIFY exit 0$", text, re.M) or not re.search(r"^\d+ checks, 0 failures$", text, re.M):
        print(f"test_plug_verify: QEMU esp32s3 did not pass every check\n{text[-2000:]}", file=sys.stderr)
        return 1
    return 0


def main():
    if "-h" in sys.argv or "--help" in sys.argv:
        print(__doc__)
        return 0
    if "--qemu" in sys.argv:
        return run_on_qemu()
    library, includes = crypto_library()
    with tempfile.TemporaryDirectory(prefix="plug-verify-") as scratch:
        directory = Path(scratch)
        release, dev = write_fixture(directory)
        with contextlib.redirect_stdout(None):   # plugc says why it ignores a key
            check_plugc_embeds_only_with_a_signing_key(directory / "embed", release)
            check_lab_build_embeds_the_manifest_signer(directory / "signer", release, dev)
        done = build_and_run(directory, library, includes, VERIFY_SOURCE, "test_plug_verify", True)
        sys.stdout.write(done.stdout)
        sys.stderr.write(done.stderr)
        if done.returncode:
            print(f"test_plug_verify: the test exited {done.returncode}", file=sys.stderr)
            return 1
        source = VERIFY_SOURCE.read_text()
        survivors = []
        for name, old, new in MUTANTS:
            if source.count(old) != 1:
                sys.exit(f"test_plug_verify: mutant {name!r} no longer matches plug_verify.c")
            mutant = directory / "mutant.c"
            mutant.write_text(source.replace(old, new))
            result = build_and_run(directory, library, includes, mutant, "mutant", False)
            if result.returncode == 0 or "FAIL" not in result.stderr:
                survivors.append(name)
            print(f"mutant {'SURVIVED' if name in survivors else 'killed'}: {name}")
        if survivors:
            print(f"{len(survivors)} mutant(s) survived: the test does not guard that check", file=sys.stderr)
            return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
