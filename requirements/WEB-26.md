# WEB-26 — Detection starts only when the person asks for it, and one link says what the page sends, for how long it is kept and how to stop it

## need

Identifying a board is a service the person asks for: it needs the board's
measurements, and it improves by keeping them for a while. A person who does
not want that must still be able to set up a board fully, by picking it from
the list, and must be able to read what the page sends on either path. The identify button must not be buried under a disclaimer, but
what it records must be one tap away.

## accepts

- the first stage is the board list (WEB-24); detection opens from "Can't find your board? Detect it" (WEB-35) with one Start detection button; a pick starts no search for the board's name and asks the service to rank no boards; the fingerprint is still taken during the install (WEB-107)
- a pick needs the service for the setup line: when it does not answer, nothing is written, and the page says why with Try again (`tools/test_page.js`)
- the safety card that holds Start detection has one closed disclosure, "What identification records →", with the explanation of probe/FINGERPRINT.md §5.2: what is recorded, for how long, how to delete it, and that identification is experimental
- a pick asks the service for that board's setup line in one setup session (WEB-98), and how the install ended on the glass, kept or failed, is stored once with that session; with the sharing box ticked it is not sent (`tools/test_page_fp.js`; WEB-30, WEB-119)
- the same explanation says, in English and German, that the page reads the board before it writes and sends a separate report: what is in it, that it names the chip and not the board, that nobody can find it to delete it, that it goes after 90 days, and that the sharing box stops it (WEB-102)
- with the sharing box ticked before the install, that report is not sent (`tools/test_page_evidence.js`)
- every identify request is built by the package's allow-list file (`allow.json`); a test passes an SSID, a password, a MAC and NVS bytes and finds none of them, the MAC in any spelling included, in any request
- "Delete this setup's record" is on every later stage and deletes, by the session key, what this browser sent
- on apparent success the page links the fingerprint to the board configuration and asks for a QR scan "to add this display to the database", with typed digits or skip as the lower-scoring alternatives
- the optional contribution step comes last with Skip, and cannot be submitted until its tick box (probe/FINGERPRINT.md §5.7) is ticked
- when the service is unreachable the page says so and counts it, identifies nothing locally, and offers the list of boards built into the panel firmware; the pin sweep runs only in an identify session (there is no probe mode that keeps its result on the computer)

## note

Identification is a normal API operation, not telemetry;
no disclaimer at the identify step, only the link. The terms of service carry
the usage sentence (§5.2, [lawyer]).

A configuration kept or reverted on the glass is reported to
`/v1/screen-reports` on both paths unless the person ticks the opt-out box
(WEB-30, HW-72). After a pick it carries the board's fingerprint and goes under the pick's session.
First written as "a pick sends nothing"; since WEB-98 a pick opens a setup session, because the setup line comes from the service (WEB-29).
