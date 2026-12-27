# WEB-48 — Consent is asked once per candidate board, every step button is named for its step, and no raw service text reaches a card

## need

Asking before every step repeated presses, and one consent for the whole run drove pins of a board nobody agreed to. The owner agreed to one consent per candidate board with a button named for each step, and to cards free of the service's own English text and internal ids. The scan that runs before any candidate still clocks pins without the person having been told.

## accepts

- one agreement covers one candidate board's steps in one run; a restart asks again (test_page_fp.js, `consentTry`, `consentRestart`; DEC-140)
- a step button reads "Test background light", "Find background light", "Test the display" or "Test touch", in English and German, and nothing is driven before the press (`consentButtons`)
- the board's pins sit in a closed disclosure and "Not this board" has the focus (`consentCard`, `consentWords`)
- no card shows the service's `why`, in English or German; it stays in the trace and the support details (`consentHidesWhy`; DEC-141)
- the start card says before the first `i2cscan` line that the probe clocks pins, may click, flicker the screen or sound, and writes nothing to the board's memory; a test counts scan lines sent before that card: none

## note

Amends WEB-34 accept 2, whose `i2cscan` exemption let the scan run before any word to the owner (reports/probe-requirements/list.md G1, G21). The first four accepts are merged and tested, unverified on glass; the fifth is open.
