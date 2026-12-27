# WEB-52 — An ask step is rendered from its question key in the page's own words, and the service's or the AI's text fills only a slot

## need

The next-step chooser will ask the person things the probe cannot measure: the diagonal, the resolution, a photo. If the service sends the question text, the card prints its English and internal ids (DEC-141). The page needs its own text per question, in both languages, and a safe way out for a question it does not know.

## accepts

- the page announces `step_ask` in `panel.caps` of its candidates request; the service sends an `ask` step only then (test_page_ask.js reads the request body)
- an `ask.diagonal` card shows the text of its `question_key` from the string files, English and German, one button per size the step offers (a short list without options), a number field in inches mapped to the size that holds it, and "I don't know"; the pick is posted as `diagonal` to `/v1/identify/{id}/answers`
- an `ask.photo` card asks for the back of the board or anything with markings, takes several photos (`image/*`, the camera on phones, none required) with a preview, sends them to `/v1/setups/{id}/evidence` only after the photo consent is ticked, and has Skip
- every ask ends with a `{"t":"asked","id"}` line in the next candidates request, answered or skipped, so the service does not ask it again; skipping needs no consent and the loop goes on
- an ask card has one primary action and holds the owner-waits state (no bar, no spinner); no pins are driven and no drive consent is asked for it
- an unknown `question_key` shows "The service asks a question this page does not know" and Skip; text from the service (`question_key`, `options`, `why`) never reaches a card, which a test shows with hostile values in English and German

## note

reports/ai-next-step/design.md (page ask and photo cards). Open: whether any AI-written sentence may be shown on a card at all, or the trace and support details only (design open question 1).

Photo wording (owner input): the AI usually wants the back of the board, or any marking (chip labels, printed text, stickers); the front is not required. The step's `question_key` and any side hint name an i18n key only. The simulated owner answers or skips from the true board (WEB-43). Built against a fake service in test_page_ask.js; the pinned lumilang-fleet-api and a glass are not yet seen.
