# PLAB-9 — Secrets are redacted at record time, and replaced with something the same shape

## need

Redaction happens when the transcript is written, not before it is committed. A secret that reached disk unredacted has already leaked, to a backup or an editor's undo history, and "we scrub it before pushing" describes a process, not a property. Credentials have already been pasted into working transcripts here, and nothing would have stopped one reaching a fixture.

The replacement must be the same shape. A token replaced by zeroes changes its length, character set and sometimes whether it parses, so the fixture stops exercising the path it was recorded for. A same-shaped substitute (same length, alphabet and structure, derived deterministically) keeps the transcript honest.

Where a response's content decides behaviour, redacting it changes the behaviour under test. Such content is not a secret; where a value is genuinely both, the recording is unusable and says so when taken.

## accepts

- a value matching a declared secret pattern never reaches disk in a transcript, in the same write that produced it
- a redacted value keeps the length, alphabet and structure of what it replaced, and one input always redacts to one substitute
- a redaction that would change a value the plugin's behaviour depends on refuses the recording and names the field
- the suite fails if any transcript in the tree contains a value matching a secret pattern

## note

The last accept is held for device captures by `tools/capturecheck.py`: identities of the shapes it knows, device replies outside the fixture root and images the recording does not declare as stand-ins.
