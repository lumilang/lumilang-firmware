"""Every issue of this checkout's own repository as JSON, number to state and title, for held.js. @req WEB-111"""
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
import github_api

pages = github_api.api_pages("/repos/%s/issues?state=all" % github_api.slug())
print(json.dumps({issue["number"]: {"state": issue["state"].upper(), "title": issue["title"]}
                  for page in pages for issue in page if "pull_request" not in issue}))
