#!/usr/bin/env python3
"""github_api - this repository's GitHub API reads, for the CI tools that ask GitHub about runs, jobs and pull requests.

Through `gh` and the shared ETag cache (github_cache) when `gh` is here, over https when it is not. Moved out of
reqtrace's id check when the register tools moved to lumilang-interfaces.
"""
import json
import os
import re
import shutil
import subprocess
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

import github_cache

ROOT = Path(__file__).resolve().parent.parent


class CannotAsk(Exception):
    """The question could not be asked. Never an answer of `no collision`."""



def git(*args, check=True, root=ROOT):
    try:
        done = subprocess.run(["git", "-C", str(root), *args],
                              capture_output=True, text=True, timeout=60)
    except (OSError, subprocess.SubprocessError) as error:
        raise CannotAsk(f"git could not run: {error}") from error
    if check and done.returncode != 0:
        raise CannotAsk(f"git {' '.join(args)} failed: "
                        f"{done.stderr.strip() or done.returncode}")
    return done.stdout


def slug():
    """owner/repo, from the environment CI sets or from the remote."""
    env = os.environ.get("GITHUB_REPOSITORY")
    if env and "/" in env:
        return env
    url = git("remote", "get-url", "origin", check=False).strip()
    m = re.search(r"[:/]([^/:]+/[^/]+?)(?:\.git)?$", url)
    if not m:
        raise CannotAsk("cannot tell which GitHub repository this is: no "
                        "GITHUB_REPOSITORY and no parseable origin remote")
    return m.group(1)


class CredentialStaysHome(urllib.request.HTTPRedirectHandler):
    """A redirect off api.github.com (a job's log is on blob storage) carries no token there."""

    def redirect_request(self, req, fp, code, msg, headers, newurl):   # namecheck: ok urllib's override signature
        follow = super().redirect_request(req, fp, code, msg, headers, newurl)
        if follow is not None and urllib.parse.urlsplit(newurl).netloc != urllib.parse.urlsplit(req.full_url).netloc:
            follow.remove_header("Authorization")
        return follow


def api(path, text=False, kept=False):
    """One API read, through `gh` and the shared ETag cache (`github_cache`) when
    `gh` is here, over https when it is not. `gh` first because CLAUDE.md says
    GitHub operations go through it, and because it already holds the credential
    a developer has. `text`: the body as it came, not JSON. `kept`: the answer
    is pinned to a sha and never changes."""
    if shutil.which("gh"):
        try:
            body = github_cache.read(path, accept="application/vnd.github+json", kept=kept, timeout=120)
            return body if text else json.loads(body)
        except github_cache.GithubError as error:
            refusal = str(error)
    else:
        refusal = "gh is not installed"
    token = (os.environ.get("GH_TOKEN") or os.environ.get("GITHUB_TOKEN")
             or os.environ.get("GH_PAT"))
    if not token:
        raise CannotAsk(f"cannot reach the GitHub API: {refusal}, and no GH_TOKEN, "
                        f"GITHUB_TOKEN or GH_PAT in the environment")
    request = urllib.request.Request(
        f"https://api.github.com{path}",
        headers={"Authorization": f"token {token}",
                 "Accept": "application/vnd.github+json",
                 "User-Agent": "github_api"})
    try:
        with urllib.request.build_opener(CredentialStaysHome).open(request, timeout=60) as response:
            body = response.read().decode()
            return body if text else json.loads(body)
    except (urllib.error.URLError, OSError, ValueError) as error:
        raise CannotAsk(f"cannot reach the GitHub API: {error}. `gh` said: {refusal}") from error


def api_pages(path):
    """Every page of a paged listing, one batch at a time. A short batch ends
    it, which is the API's own signal and needs no count from the caller."""
    page = 1
    while True:
        sep = "&" if "?" in path else "?"
        batch = api(f"{path}{sep}per_page=100&page={page}")
        if not isinstance(batch, list):
            raise CannotAsk(f"{path} came back as {type(batch).__name__}, "
                            f"not a list")
        yield batch
        if len(batch) < 100:
            return
        page += 1

