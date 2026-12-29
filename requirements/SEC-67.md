# SEC-67 — A person lends a Python app a secret, and only that app's requests to one address carry it

## need

An app that shows figures from a service signs in there with a token. Until now the token stood in the app's script or
document, so everybody who could read, copy or list the app had it, and a script developed through MCP put it into the
conversation.

A person stores it at the panel's own door instead: `secret set <app> <name> <https://host> <value>`. The app names it,
`lumilang.secret("name")`, and passes what it gets to `lumilang.http.request()` as a bearer, a password or a header's value.
The script never holds the characters, so neither its prints nor its screen nor an agent that writes it can show them.

## accepts

- an app's request to the origin its secret was stored for carries the value; to any other scheme, host or port the request is refused before it is sent
- a secret prints as its name, and a script can not read, join or measure its characters
- an app asking for another app's secret gets the same answer as for one that was never stored; an installed app is known by the id the store opened it under, a dev run by PYRUN's `app=<id>`
- the door and the dev session's `SECRETS` line list app, name and origin, and no command, answer, event or log line holds a value (SEC-60)
- a secret is there after a restart, and removing the app erases it
- a value with a space, a line end or a byte outside printable ASCII is refused, and so is a seventh secret; nothing is kept then

## note

The value is in NVS as every other credential of the panel: not encrypted, since no image turns flash encryption on, so
someone who takes the flash chip's contents has it. A server at the stored origin that repeats a request's header in its
answer hands the value to the script; the origin is chosen by the person for that reason.

A secret belongs to an app's id, not to one version of its script: a new copy under the same id asks for the network again
(PLG-150) and then has the secret. A dev session names any id, so whoever may run a script on an armed dev image can make a
request with any app's secret to that secret's origin; dev sessions are in no published image.
