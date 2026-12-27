# WEB-32 — The install page takes a guess, a shop link or title and board photos as setup evidence, and shows a QR code to add photos from a phone

## need

A person with an unknown board often has its shop listing and a phone camera. The page has to collect both into the setup session without a login, and say what happens to a photo before it is taken.

## accepts

- the page opens one session with `POST /v1/setups` when the person first gives a guess, a link, a pasted title or photos, sends the rest as evidence, and the fingerprint of a detection joins that session as evidence
- it shows the session's upload QR code (`/u/{token}`), asks for a new link by itself 30 s before the token's `expires`, and lists the photos received
- beside every photo input: board only, no room or faces; photos are kept and used to identify boards; with the WEB-30 box ticked, for this session only
- every photo input has an unticked consent box with the API's current consent text; nothing is uploaded until it is ticked, and the upload names the text's version
- the page keeps each session's id, key and delete-only token in local storage (`df.identify`) and lists them under "My setups", with a delete action per session and per photo
- a guess, link or title given before a detection is evidence of the session its fingerprint joins; why the AI source did not run (`ai_reason`, or `pending`) is never shown (DEC-141)

## note

Contract: lumilang-fleet-api `contract/setups.md`. Host tests: `tools/test_page_session.js`; against the real service on PGlite: `tools/e2e_identify.py` (evidence, one link renewal). Not yet seen on the published page.
