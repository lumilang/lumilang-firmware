# WEB-36 — The site publishes only when every page, manifest, image and reference it should hold is there

## need

A publish replaces the whole site, so a build that skipped a chip, a class image or an artefact took it off
the site with nothing to notice; an incomplete build has been published before.

## accepts

- the pages job runs `tools/sitecheck.py site` before the push and fails red on any finding
- every page, the probe, panel and dev manifests and each manifest a page's data names exist and parse
- each part a manifest names exists with a plausible size, and its offsets equal its build's `flasher_args.json`
- a probe image for esp32, esp32c3, esp32s3 and esp32p4, and a panel image for each panel target and class
- every script, stylesheet, link and relative module import a page names resolves
- `--url` checks a published site the same way; `tools/test_sitecheck.py` shows each break named
- the pages job reads its update manifests (JSON line, then `sig`) only through `tools/pages_manifest.py`, and a pull request changing that script, `mksite.py` or `mkstore.py` runs it on a manifest signed with a throwaway key (`tools/test_mksite.py`), though the job itself runs on main only (#3093)
