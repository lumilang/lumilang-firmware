#!/usr/bin/env python3
"""The install page of a main commit as GitHub release install-<run>, only once the commit's whole `build` run is green.  @req CI-60

    release_publish.py decide <sha>             prints ready=true|false, run=, build=, journeys=, also to $GITHUB_OUTPUT
    release_publish.py publish <sha> <folder> [<images>]
                                                decides again, then releases <folder> as lumilang-site.zip and the panel
                                                images the page was built from (<images>) as firmware-images.zip
    release_publish.py built <sha>              exit 0 when the commit's newest `build` run on main is green (build.yml's `changes` job)
    release_publish.py selftest

.github/workflows/release-publish.yml runs it whenever `build` or `release image` ends on main. The release is a draft, which
no reader without write access sees and lumilang-web skips, until its files are uploaded. lumilang-web takes a release for the live
page only where its text says `journeys: passed`: written when the page's journeys ran in that build, not when they were skipped.
"""
import hashlib
import io
import json
import os
import re
import sys
import urllib.request
import zipfile
from pathlib import Path

BUILD, IMAGES, ASSET = "build.yml", "release-image.yml", "lumilang-site.zip"
IMAGES_ASSET = "firmware-images.zip"   # the release-page-* artifacts as built: what lumilang-installer builds its page from (R56)
JOURNEYS_JOB, JOURNEYS_STEP = "the page's journeys", "The page's journeys, against the firmware's own console"


def call(path, data=None, method=None, kind="application/json"):
    url = path if path.startswith("https://") else f"{os.environ['GITHUB_API_URL']}/repos/{os.environ['GITHUB_REPOSITORY']}/{path}"
    body = data if data is None or isinstance(data, bytes) else json.dumps(data).encode()
    request = urllib.request.Request(url, body, {"Authorization": "Bearer " + os.environ["GH_TOKEN"], "Content-Type": kind,
                                                 "Accept": "application/vnd.github+json"}, method=method)
    with urllib.request.urlopen(request, timeout=300) as answer:
        return json.loads(answer.read() or b"null")


def newest_run(call, workflow, sha):
    """The newest push run of `workflow` for the commit on main; None when it never started."""
    runs = call(f"actions/workflows/{workflow}/runs?head_sha={sha}&event=push&branch=main&per_page=100")["workflow_runs"]
    return max((run for run in runs if run["head_sha"] == sha), key=lambda run: run["id"], default=None)


def journeys_ran(call, run):
    jobs, page = [], 1
    while True:
        got = call(f"actions/runs/{run['id']}/jobs?filter=latest&per_page=100&page={page}")["jobs"]
        jobs, page = jobs + got, page + 1
        if len(got) < 100:
            break
    return any(job["name"] == JOURNEYS_JOB and job["conclusion"] == "success" and
               any(step["name"] == JOURNEYS_STEP and step["conclusion"] == "success" for step in job.get("steps") or []) for job in jobs)


def why_not_green(name, run, sha):
    if run is None:
        return f"{name} has no run for {sha[:8] or 'no commit'}"
    green = run["status"] == "completed" and run["conclusion"] == "success"
    return "" if green else f"{name} run {run['id']} is {run['conclusion'] or run['status']}"


def why_not_built(call, sha):
    return why_not_green("build", newest_run(call, BUILD, sha) if re.fullmatch("[0-9a-f]{40}", sha) else None, sha)


def decide(call, sha):
    """(images run, build run, journeys ran) when both runs of the commit are green, else (None, why, False)."""
    images, build = newest_run(call, IMAGES, sha), newest_run(call, BUILD, sha)
    for name, run in (("release image", images), ("build", build)):
        why = why_not_green(name, run, sha)
        if why:
            return None, why, False
    return images, build, journeys_ran(call, build)


def body_of(images, build, journeys):
    return "\n".join([f"The lumilang.ai install page of run {images['id']}, release images only.", f"build: {build['id']} green"]
                     + (["journeys: passed"] if journeys else ["The page's journeys did not run in that build: nothing they read had changed."]))


def archived(folder, name):
    with zipfile.ZipFile(name, "w", zipfile.ZIP_DEFLATED) as archive:
        for path in sorted(Path(folder).rglob("*")):
            archive.write(path, path.relative_to(folder))
    return Path(name).read_bytes()


def publish(call, sha, folder, images_folder=None):
    images, build, journeys = decide(call, sha)
    if images is None:
        return build
    tag = f"install-{images['id']}"
    held = [release for release in call("releases?per_page=100") if release["tag_name"] == tag]
    if any(not release["draft"] for release in held):
        return f"{tag} is published already"
    for release in held:   # a draft an earlier try left without its file
        call(f"releases/{release['id']}", method="DELETE")
    if not (Path(folder) / "index.html").is_file():
        raise SystemExit(f"{folder} holds no page: nothing is published")
    if images_folder is not None and not any(Path(images_folder).glob("panel-*")):
        raise SystemExit(f"{images_folder} holds no panel image: nothing is published")
    content = archived(folder, ASSET)
    images_content = archived(images_folder, IMAGES_ASSET) if images_folder is not None else None   # both ready before anything is written
    release = call("releases", {"tag_name": tag, "target_commitish": sha, "draft": True, "make_latest": "false",
                                "body": body_of(images, build, journeys)})
    uploads = [(ASSET, content)] + ([(IMAGES_ASSET, images_content)] if images_content is not None else [])
    for name, data in uploads:
        asset = call(release["upload_url"].split("{")[0] + "?name=" + name, data, kind="application/zip")
        if asset["size"] != len(data):
            raise SystemExit(f"{tag}: GitHub holds {asset['size']} B of {len(data)} of {name}; it stays a draft")
    call(f"releases/{release['id']}", {"draft": False, "make_latest": "false"}, method="PATCH")
    return {"repository": os.environ.get("GITHUB_REPOSITORY"), "tag": tag, "commit": sha, "run": images["id"], "asset": ASSET,
            "sha256": hashlib.sha256(content).hexdigest(),
            **({"images": IMAGES_ASSET, "images_sha256": hashlib.sha256(images_content).hexdigest()} if images_content is not None else {})}


def output(**values):
    lines = "".join(f"{key}={value}\n" for key, value in values.items())
    print(lines, end="")
    if os.environ.get("GITHUB_OUTPUT"):
        with open(os.environ["GITHUB_OUTPUT"], "a") as out:
            out.write(lines)


def fake_github(sha, build="success", images="success", step="success", job="success", releases=(), size=None, older=None, stuck=False, other=False,
                name=JOURNEYS_JOB):
    """The GitHub API as publish sees it, and the log of what was asked: (method, path, data)."""
    log = []

    def run(number, conclusion):
        return {"id": number, "head_sha": "b" * 40 if other else sha, "status": "completed" if conclusion else "in_progress", "conclusion": conclusion}

    def uploaded(data):
        if stuck:
            raise TimeoutError("the upload stopped")
        return {"size": len(data) if size is None else size(data) if callable(size) else size}
    answers = (
        (f"actions/workflows/{BUILD}/", lambda data: {"workflow_runs": ([run(1, older)] if older else []) + ([run(2, build)] if build != "none" else [])}),
        (f"actions/workflows/{IMAGES}/", lambda data: {"workflow_runs": [run(7, images)]}),
        ("actions/runs/", lambda data: {"jobs": [{"name": name, "conclusion": job, "steps": [{"name": JOURNEYS_STEP, "conclusion": step}]}]}),
        ("releases?", lambda data: list(releases)),
        ("releases/", lambda data: None),
        ("releases", lambda data: {"id": 5, "upload_url": "https://up/5{?name}"}),
        ("https://up", uploaded))

    def answer(path, data=None, method=None, kind=None):
        if "/workflows/" in path and not ("event=push" in path and "branch=main" in path):
            raise AssertionError(f"{path}: a pull request's or a manual run would count")
        log.append((method or ("POST" if data is not None else "GET"), path if path.startswith("https://up") else path.split("?")[0], data))
        return next(give for start, give in answers if path.startswith(start))(data)
    return answer, log


def tried(sha, images_folder=None, **how):
    """publish of folder site (and images) against fake_github(**how): its result or refusal, and what it wrote."""
    answer, log = fake_github(sha, **how)
    try:
        result = publish(answer, sha, "site", images_folder)
    except (SystemExit, TimeoutError) as error:
        result = str(error)
    return result, [entry for entry in log if entry[0] != "GET"]


def selftest_page(sha, check):
    for name, how in {"a red build": {"build": "failure"}, "a cancelled build": {"build": "cancelled"}, "a build still running": {"build": None},
                      "no build at all": {"build": "none"}, "red images": {"images": "failure"},
                      "a red build after an older green one": {"build": "failure", "older": "success"}}.items():
        result, wrote = tried(sha, **how)
        check(f"{name}: nothing is written: {result}", isinstance(result, str) and not wrote)
    result, wrote = tried(sha)
    check("both green: a draft, its file, and only then the release", [entry[0] for entry in wrote] == ["POST", "POST", "PATCH"]
          and wrote[0][2]["draft"] is True and wrote[2][2]["draft"] is False and result["tag"] == "install-7")
    check("the release is of the commit both runs are of", wrote[0][2]["target_commitish"] == sha)
    check("another commit's run is not this one's", tried(sha, other=True)[1] == [])
    check("its text says the journeys passed, on a line of its own", "journeys: passed" in wrote[0][2]["body"].split("\n"))
    for name, how in {"skipped": {"step": "skipped"}, "red": {"job": "failure"}, "of another job": {"name": "the planted faults are caught"}}.items():
        check(f"journeys {name}: the text does not say they passed", "journeys: passed" not in tried(sha, **how)[1][0][2]["body"])
    for name, how in {"an upload that stops": {"stuck": True}, "a file cut short": {"size": 1}}.items():
        check(f"{name} leaves a draft", "PATCH" not in [entry[0] for entry in tried(sha, **how)[1]])
    result, wrote = tried(sha, releases=[{"id": 4, "tag_name": "install-7", "draft": False}])
    check("another run's release is no reason to stop", len(tried(sha, releases=[{"id": 4, "tag_name": "install-6", "draft": False}])[1]) == 3)
    check(f"a second try publishes nothing twice: {result}", not wrote)
    check("a draft left behind is replaced", tried(sha, releases=[{"id": 4, "tag_name": "install-7", "draft": True}])[1][0][:2] == ("DELETE", "releases/4"))


def selftest_images(sha, check):
    Path("images").mkdir()
    Path("images/panel-ota-esp32s3.bin").write_bytes(b"image")
    result, wrote = tried(sha, images_folder="images")
    check("with the images: the page, then the images, and only then the release",
          [(entry[0], entry[1]) for entry in wrote] == [("POST", "releases"), ("POST", "https://up/5?name=" + ASSET),
                                                         ("POST", "https://up/5?name=" + IMAGES_ASSET), ("PATCH", "releases/5")])
    names = zipfile.ZipFile(io.BytesIO(wrote[2][2])).namelist() if len(wrote) > 2 else []
    check(f"the images file holds the images and not the page: {names}", names == ["panel-ota-esp32s3.bin"])
    check("its hash is in what the release says", isinstance(result, dict) and len(wrote) > 2 and result.get("images_sha256") == hashlib.sha256(wrote[2][2]).hexdigest())
    short = tried(sha, images_folder="images", size=lambda data: 1 if b"panel-ota" in data else len(data))[1]
    check("an images file cut short leaves a draft, after the page went up whole",
          "PATCH" not in [entry[0] for entry in short] and len(short) == 3)
    Path("noimages").mkdir()
    check("an images folder without a panel image publishes nothing", tried(sha, images_folder="noimages")[1] == [])


def selftest():
    import tempfile
    sha, fails = "a" * 40, []

    def check(name, ok):
        print(("  ok    " if ok else "  FAIL  ") + name)
        if not ok:
            fails.append(name)

    with tempfile.TemporaryDirectory() as folder:
        os.chdir(folder)
        Path("site").mkdir()
        Path("site/index.html").write_text("page")
        selftest_page(sha, check)
        selftest_images(sha, check)
        Path("site/index.html").unlink()
        check("an empty folder is not published", tried(sha)[1] == [])
        os.chdir("/")
    global call
    asked, call = call, fake_github(sha, build="failure")[0]
    red = main(["built", sha])
    call = fake_github(sha)[0]
    check("`built` says so by its exit code, which the workflow reads", (red, main(["built", sha])) == (1, 0))
    call = asked
    for name, how, green in (("a green build is a base", {}, True), ("a red one is not", {"build": "failure"}, False), ("nor one never built", {"build": "none"}, False)):
        check(name, (why_not_built(fake_github(sha, **how)[0], sha) == "") is green)
    check("nor is no commit, and GitHub is not asked", why_not_built(None, "") != "")
    print(f"release_publish: {len(fails)} failure(s)")
    return 1 if fails else 0


def main(arguments):
    if arguments == ["selftest"]:
        return selftest()
    if len(arguments) == 2 and arguments[0] == "decide":
        images, build, journeys = decide(call, arguments[1])
        if images is None:
            print(f"no release: {build}")
            output(ready="false")
        else:
            output(ready="true", run=images["id"], build=build["id"], journeys=str(journeys).lower())
        return 0
    if len(arguments) == 2 and arguments[0] == "built":
        why = why_not_built(call, arguments[1])
        print(why or f"the build of {arguments[1][:8]} is green", file=sys.stderr)
        return 1 if why else 0
    if len(arguments) in (3, 4) and arguments[0] == "publish":
        result = publish(call, arguments[1], arguments[2], *arguments[3:])
        text = result if isinstance(result, str) else "lumilang-web vendor/install/SOURCE.json:\n```json\n" + json.dumps(result, indent=1) + "\n```"
        print(text)
        if os.environ.get("GITHUB_STEP_SUMMARY"):
            with open(os.environ["GITHUB_STEP_SUMMARY"], "a") as summary:
                summary.write(text + "\n")
        return 0
    print(__doc__, file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
