# WEB-45 — Every state in which the page waits has a timeout and a visible next action, and a timeout never acts for the person

## need

The owner's runs ended on a card that waited for a probe, a port or a lamp answer with no end and no way on; the page looked frozen and a reload was the only exit. Every wait needs a limit and something to press at the limit. A limit must not decide for the person: it drives no pin, answers no question and posts nothing.

## accepts

- each wait (port chooser, download-mode sync, probe `hello`, a probe step, the local-network prompt, the glass test, the person's answer) has a timeout named in one table, and a test advances the clock past each
- at its timeout the page says what it waited for and shows one next action (try again, choose another port, hold BOOT, stop detecting); the state leaves `working` and the busy lock is released
- a timeout drives nothing, answers no question and posts no body to the service (a request log in the test)
- the consent card keeps no timer that acts: ten minutes on, nothing is driven and nothing answered for the person (test_page_fp.js, `consentNoTimer`)
- a lamp question's buttons stay for the probe's whole hold; one pressed after the probe closed the question says so and offers the step again, instead of sending a late answer

## note

Lamp holds: reports/lamp-search/report.md (a 20 s hold ended with answer null on every real board). A timed-out lamp answer is the service's to handle (reports/lamp-search fix a); this entry is the page's visible way on.
