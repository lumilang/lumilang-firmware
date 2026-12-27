# REG-14 — The lab image and the firmware build with the same version of each dependency, and what is behind its latest release is listed every week

## need

The maintainer decided on 2026-12-23 that the project uses the latest released version of each dependency. A tinylab
seeds LVGL with the newest tag of the firmware pin's minor, so when LVGL 9.6.1 came out the labs carried 9.6.1 while
the firmware pinned 9.6.0, patch 0001 stopped applying and host builds failed in every new lab. Nothing said so
before an agent hit it.

## accepts

- `python3 tools/dependency_freshness.py check` (CI `validate`, offline) fails when two files that must agree spell a version
  differently (LVGL pins, the ESP-IDF base image, node, gh, ccache, the Actions runner, chrome, puppeteer-core,
  Pillow), and in a lab when `$LVGL_DIR` holds another LVGL than `panel/main/idf_component.yml` pins
- `dependency_freshness.py list` prints each pinned third-party version (registry components, pins, npm and Python packages,
  GitHub Actions, the lab image's toolchain) against its latest release, and fails on a disagreement only, also the
  seed's resolution of the LVGL pin; an upstream that does not answer is printed as unknown
- the daily `dependency freshness` workflow keeps one issue, labelled `dependencies-behind`, listing what is behind;
  it never runs on a pull request
- `tools/test_dependency_freshness.py` covers each rule with upstream answers replayed from `tools/testdata/dependency-freshness-upstream.json`
