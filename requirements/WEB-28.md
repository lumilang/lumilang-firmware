# WEB-28 — The install page queues an identify and delivers it idempotently, and uploads probe-level data only after the firmware gate

## need

A lost response or a closed tab must not lose or duplicate a record, and nothing may leave the page for a board running foreign firmware.

## accepts

- the entry is written to IndexedDB when Identify is pressed, with a client-made `client_id`, and is retried until the service answers 200; a repeat returns the same session
- only the sha256 of the session key is stored by the service, so a lost response never loses the key
- offline, the local match runs and nothing blocks setup
- the page does not forward the `setup` and `wifi` lines it sends the board, drops the probe's echoes and any line holding a credential-shaped `key=value` or a token, and counts the drops
- nothing is queued or sent until `hello` answers within 2 s with `fwk` probe or panel; an unanswered `hello` (an older firmware, vendor output) leaves identification local and says so once
- a record the page sends carries the board's `fwk` and `build` only as the device gave them and only in their typed shapes, and never its MAC; a MAC-shaped value in the probe log is replaced before the log is sent
- the probe's console log (without credential-shaped lines, echoes of `setup`, `wifi` and `mqtt`, and any line the page sent) and the typed questions, answers and proof events go to `/v1/identify/{id}/probe` only when `fwk` is probe and its `build` is on the probe build list the page was published with
- of every line the probe did not write, that log and the records of a search step (`/v1/setups/{id}/candidates`) carry what WEB-102 gives of a boot log and no more
- a record is the probe's when, between the port's opening or a start of the board and the next, the probe showed itself and no other firmware did
- what the probe repeats of a typed line is masked
- no word planted in such lines is in the address, headers or body of any request of the run (`tools/test_page_fp.js`, with a mutation for each route)
- that list is the ELF sha256 (16 hex) of each probe image the publish carries, also published as `install/probe-builds.json` for the service
- against a service that does not know `client_id`, the identify request is repeated once without it and no probe-level data is sent; the page works as before

