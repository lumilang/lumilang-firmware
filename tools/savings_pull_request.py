#!/usr/bin/env python3
"""savings_pull_request - a pull request, with auto-merge, for the baseline files a scheduled run lowered.

    savings_pull_request.py --name NAME PATH...

Does nothing while PATHs are unchanged or a pull request of NAME is still open. Without BASELINE_BOT_TOKEN it
only says so: a pull request opened with GITHUB_TOKEN starts no checks, so the required ones would never
report and it could not merge. Never forced, never pushed to main. @req CI-40
"""
import argparse
import os
import subprocess
import sys
import time

COMMIT_IDENTITY = ("-c", "user.name=github-actions[bot]", "-c", "user.email=41898282+github-actions[bot]@users.noreply.github.com")
CREDENTIALS = ("-c", "credential.helper=", "-c", "credential.helper=!gh auth git-credential")


def run(*command, environment=None):
    return subprocess.run(command, check=True, text=True, capture_output=True, env=environment).stdout.strip()


BODY = "Figures below their baselines past the tolerance, lowered by `lower`; none rises (CI-40)."


def main(argv=None):
    try:
        return open_pull_request(argv)
    except subprocess.CalledProcessError as failure:
        print(f"savings_pull_request: {' '.join(failure.cmd[:3])} failed: {failure.stderr.strip()}", file=sys.stderr)
        return 1


def open_pull_request(argv):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--name", required=True, help="what was lowered; branches are record-savings/NAME/TIME")
    parser.add_argument("paths", nargs="+")
    arguments = parser.parse_args(argv)
    if not subprocess.run(["git", "diff", "--quiet", "--", *arguments.paths]).returncode:
        print("savings_pull_request: nothing was lowered")
        return 0
    token = os.environ.get("BASELINE_BOT_TOKEN")
    if not token:
        print("::warning::savings were found and BASELINE_BOT_TOKEN is not set, so no pull request records them; "
              "run the `record` lines the checks print")
        return 0
    environment = {**os.environ, "GH_TOKEN": token}
    prefix = f"record-savings/{arguments.name}/"
    open_heads = run("gh", "pr", "list", "--state", "open", "--json", "headRefName", "--jq", ".[].headRefName",
                     environment=environment).split()
    if any(head.startswith(prefix) for head in open_heads):
        print(f"savings_pull_request: a pull request of {arguments.name} is still open")
        return 0
    branch = prefix + time.strftime("%Y%m%d-%H%M%S", time.gmtime())
    title = f"The scheduled run records the baseline savings of {arguments.name}."
    run("git", "switch", "-c", branch)
    run("git", "add", "--", *arguments.paths)
    run("git", *COMMIT_IDENTITY, "commit", "-m", f"{title}\n\n{BODY}")
    run("git", *CREDENTIALS, "push", "origin", branch, environment=environment)
    url = run("gh", "pr", "create", "--base", "main", "--head", branch, "--title", title,
              "--body", BODY, environment=environment)
    run("gh", "pr", "merge", "--auto", "--squash", url, environment=environment)
    print(f"savings_pull_request: {url}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
