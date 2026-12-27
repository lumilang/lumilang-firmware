# WEB-55 — The page's requests go to the fleet API and the firmware origin only, and never to an AI provider

## need

Detection may use an AI model. A key on the page would be public, uncapped and unlogged. The decision keeps the key, the caps and the audit in the API server, so the page must not hold a key or reach a provider directly.

## accepts

- a test page run through detection, install and help records every request host; each is the build's fleet API, the firmware origin or the esptool script origin, and none is an AI provider
- the page source and its string files hold no provider host and no key-shaped string (a scan fails on a planted one)
- a candidates answer that says `ai: pending` or `ai: ready` changes no request the page makes

## note

DEC-132. SRV-36 holds the key only in its note; its accepts do not yet state it (reference for the server's register owner). WEB-35 already restricts the board service to the build.
