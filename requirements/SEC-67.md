# SEC-67 — A person lends a Python app a secret, and only that app's requests to one address carry it

## need

An app that shows figures from a service signs in there with a token. Until now the token stood in the app's script or
document, so everybody who could read, copy or list the app had it, and a script developed through MCP put it into the
conversation.

A person stores it at the panel's own door instead: `secret set <app> <name> <https://host> <value>`. The app names it,
`lumilang.secret("name")`, and passes what it gets to `lumilang.http.request()` as a bearer, a password or a header's value.
The script never holds the characters, so neither its prints nor its screen nor an agent that writes it can show them.

## accepts

- an app's request to the origin its secret was stored for carries the value; to any other scheme, host or port the request is refused before it is sent (`test_cap_python_dev.c`)
- one reading of the address decides both where the request goes and which origin a secret is asked for, whatever the script writes: userinfo, `?`, `#`, a backslash, percent forms or a NUL; it agrees with the client's own parser (`test_python_url.py`)
- the question before an app gets the network (PLG-150) names each secret stored for it and the address it goes to, and a new copy under the same id is asked about again with them (`test_python_host.c`, `test_consent_fit.py`)
- the door's `keep` refuses every row of the store, so none loses its value and keeps its name (`test_setup_door.c`)
- a secret prints as its name, and a script can not read, join or measure its characters
- an app asking for another app's secret gets the same answer as for one that was never stored; an installed app is known by the id the store opened it under, a dev run by PYRUN's `app=<id>`
- the door and the dev session's `SECRETS` line list app, name and origin, and no command, answer, event or log line holds a value (SEC-60)
- a secret is there after a restart, and removing the app erases it
- a value with a space, a line end or a byte outside printable ASCII is refused, and so is a seventh secret; nothing is kept then

## note

Weak points. The value is in NVS unencrypted, as every credential of the panel: no image turns flash encryption on, so
someone who takes the flash chip's contents has it. A development session names any app, so whoever may run a script on
an armed one can use any app's secret towards its origin; no published image has such a session:
`plugc.py` refuses `PANEL_DEV_PYTHON=1` beside the release signing key. A server at the origin that repeats a request's
header hands the value to the script, and an `http://` origin sends it readable: the person chooses the origin.

A secret belongs to an app's id. The network question is asked once a copy, so one stored after the yes is used without
another: storing it for that app is the person's own act. Only an image that can run a network app (S3 with PSRAM, P4)
has `secret` at the door.
