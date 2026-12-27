# WEB-49 — Every string the page shows comes from the English and German string files, and the German page holds no English fragment

## need

German owners saw English sentences inside German cards: the BOOT card, button labels and the service's own text. A key-parity test passes while a literal English sentence in the page code sits beside the keys. The page has to take every owner-facing string from one pair of files, so a missing translation is found by a test and not by the owner.

## accepts

- every owner-facing string the page builds is a key in `tools/i18n/*.en.json` and `*.de.json`; both files hold the same keys and placeholders (test_page_fp.js, "en and de hold the same keys")
- a source scan of `tools/mksite.py` and `tools/fpflow.js` finds no English sentence literal outside the string files, apart from an allowlist of names (BOOT, RESET, board names); it fails on the current BOOT card
- a German run through each card kind (port, BOOT, write failures, probe, consent, not-found, confirm, help) shows no sentence from the English file
- a string with no German translation fails the build; it is not shown in English
- the sentences the flashing page raises after a press (banner, progress line, send and result card, status words) are keys in both files; `tools/test_page_strings.js` fails on a literal English word in a call that shows text, and on the mutant that adds one (under 2 s)

## note

Seen at tools/mksite.py (BOOT card) and reports/flash-retry/report.md (text defects). Nothing exists yet for the scan.
