# SEC-34 — The flashing and install pages run only scripts the site itself serves, third-party ones pinned by hash

## need

A script on these pages holds the board's USB port and the typed Wi-Fi password, and can write any firmware, the first
image that brings the update key included. The pages loaded three libraries from a public CDN with nothing checking what
arrived.

## accepts

- esptool-js and yaml are fetched at their pins (`tools/deps/`, the archive's sha256 and a digest of the files served) and served from the site with their licences; files that do not hash to their pin are not published (`tools/test_mksite.py`)
- no page or script of the published site names a script of another origin in a script tag, a preload, an import map or an import (`tools/sitecheck.py` on the site before it publishes; `tools/test_sitecheck.py` shows each form named; `tools/test_mksite.py` on the built pages)
- the install page, at each address, carries a policy naming its own inline scripts by hash and otherwise only the site's (`tools/test_mksite.py`); in headless Chromium the libraries load under it, no other host is asked for a script and an injected script does not run (owner flow T9)
