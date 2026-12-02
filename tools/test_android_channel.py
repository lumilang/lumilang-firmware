#!/usr/bin/env python3
"""android_channel.py puts the public APK on the site and refuses the build's login in it, each check shown failing (APP-22).

    python3 tools/test_android_channel.py

@req APP-22
"""
import hashlib
import json
import sys
import tempfile
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import android_channel  # noqa: E402
from mkstore import ORIGIN, SLUG  # noqa: E402

CHANNEL_URL = f"{ORIGIN}{android_channel.CHANNEL}"


def make_apk(path, assets):
    with zipfile.ZipFile(path, "w") as archive:
        archive.writestr("classes.dex", b"dex")
        for name, text in assets.items():
            archive.writestr(f"assets/{name}", text)


def stage(root, assets):
    artifacts = Path(root) / "artifacts"
    artifacts.mkdir()
    make_apk(artifacts / "panel-dev-public.apk", assets)
    (artifacts / "panel-dev-public.json").write_text(json.dumps(
        {"versionCode": 29000001, "versionName": "0.1.0", "size": 1, "sha256": "0" * 64, "file": "panel-dev-public.apk"}))
    return artifacts, Path(root) / "site"


def refused(call, *arguments):
    try:
        call(*arguments)
    except android_channel.Refused as why:
        return str(why)
    raise AssertionError(f"{call.__name__}{arguments} was not refused")


def main():
    good = {"update.txt": CHANNEL_URL + "\n", "widget/clock.json": "{}"}
    with tempfile.TemporaryDirectory() as root:
        artifacts, site = stage(root, good)
        android_channel.assemble(artifacts, site)
        folder = site / SLUG / "android" / "dev"
        offered = json.loads((folder / "latest.json").read_text())
        data = (folder / offered["file"]).read_bytes()
        assert offered["file"] == "panel-dev-29000001.apk" and offered["size"] == len(data), offered
        assert offered["sha256"] == hashlib.sha256(data).hexdigest()
        android_channel.check(site)
        # the URL the app builds from assets/update.txt plus latest.json's file is the path the site holds
        assert f"{CHANNEL_URL}/{offered['file']}" == f"{ORIGIN}{(folder / offered['file']).relative_to(site / SLUG).as_posix()}"

        (folder / offered["file"]).write_bytes(data + b"x")
        assert "does not describe" in refused(android_channel.check, site)
        (folder / offered["file"]).write_bytes(data)
        android_channel.check(site)

        files = {f"{CHANNEL_URL}/latest.json": (folder / "latest.json").read_bytes(), f"{CHANNEL_URL}/{offered['file']}": data}
        android_channel.fetch = files.get
        assert "no login" in android_channel.readback(CHANNEL_URL, folder / "latest.json", tries=1, pause=0)
        files[f"{CHANNEL_URL}/{offered['file']}"] = data + b"x"
        assert "is not what latest.json says" in refused(android_channel.readback, CHANNEL_URL, folder / "latest.json", 1, 0)
        files[f"{CHANNEL_URL}/latest.json"] = b""
        assert "never served" in refused(android_channel.readback, CHANNEL_URL, folder / "latest.json", 1, 0)

        # a second assemble leaves one APK in the folder, not the history of every push
        make_apk(artifacts / "panel-dev-public.apk", good)
        (artifacts / "panel-dev-public.json").write_text(json.dumps({"versionCode": 29000002, "versionName": "0.1.0"}))
        android_channel.assemble(artifacts, site)
        assert [apk.name for apk in folder.glob("*.apk")] == ["panel-dev-29000002.apk"]

        # a channel more than the limit behind HEAD is refused, one inside it is not
        files[f"{CHANNEL_URL}/latest.json"] = json.dumps({"versionCode": 29000000}).encode()
        assert "days behind" in refused(android_channel.fresh, CHANNEL_URL, 29000000 + 3 * 24 * 60, 2)
        assert "0.0 days" in android_channel.fresh(CHANNEL_URL, 29000000, 2)
        assert "1.0 days" in android_channel.fresh(CHANNEL_URL, 29000000 + 24 * 60, 2)
        files[f"{CHANNEL_URL}/latest.json"] = b""
        assert "not served" in refused(android_channel.fresh, CHANNEL_URL, 29000000, 2)

        stray = site / "elsewhere"
        stray.mkdir()
        make_apk(stray / "panel.apk", {"broker.txt": "uri=mqtts://x\nid=a\npass=b\n"})
        assert "is the build's login" in refused(android_channel.check, site)

    for assets, why in (({**good, "broker.txt": "pass=x\n"}, "is the build's login"),
                        ({"update.txt": "https://example.org/other\n"}, "not the folder"),
                        ({"widget/clock.json": "{}"}, "None")):
        with tempfile.TemporaryDirectory() as root:
            artifacts, site = stage(root, assets)
            assert why in refused(android_channel.assemble, artifacts, site), why
            assert not site.exists(), "a refused APK left files on the site"
    print("android_channel: ok")


main()
