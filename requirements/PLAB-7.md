# PLAB-7 — Every exchange with a real service is recorded, and the recording is the suite

## need

A plugin is written against something that answers (a renderer, a television's
websocket, an HTTP API), and none of those last: the device is replaced, the
account lapses, the endpoint changes shape, and the test stops proving
anything. What was true at the moment of writing is the only data anyone will
have about that service, so it must be kept then.

This tree already does that for hardware and the shape is right:
`probe/test/runs/*.jsonl` are recorded sessions with real boards, replayed by
`test_replay.py`, which asserts what the probe concluded, so a pasted session
becomes a regression test. Network traffic is the same problem. The part worth
copying most: the transcript records what was concluded, not only what was
exchanged, because a suite that asserts bytes went back and forth passes on a
plugin that read them wrongly.

## accepts

- a run against a real service writes a transcript a later run can be driven from, with no edit
- a transcript becomes a test by being added to the tree, not by being wired into anything
- a transcript records what the plugin concluded, so the assertion is about the conclusion and not only about the bytes
- a transcript of behaviour that was wrong can be marked as such, and stays failing until somebody re-marks it

## note

Half built 2026-09-02: the recording exists and drives a suite; the recorder
does not. `plugin/host/fixtures/sonos-remote/` holds eleven exchanges captured
off a real Sonos SYMFONISK Bookshelf by
OWNER/reference-implementations at 958d3a0, redacted by
`.claude/skills/plugin/redact.py`, with `recording.json` stating what was and
was not recorded. `test_sonos_remote.c` is driven from it through the doubles
(40 checks). Two accepts are met (the transcript records conclusions; a plugin
cannot tell recording from service). Two are not: a real run writes response
bodies only, not a transcript a later run can be driven from, and a transcript
becomes a test only through typed `fake_https_fixture()` calls. Both need a
recorder that writes an exchange and a double that reads `recording.json`;
The mock rule: same gap. No SSDP reply has ever been recorded, so tests script
the hit (`not_recorded` says so). The setup session trace (SRV-36, WEB-34) records
runs now.

