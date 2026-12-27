# DEV-12 — A debug board logs to a broker, off the device

## need

A wall board has a UART nobody holds. A store failure survived because the
network stack had never been seen connecting on silicon and the one attempt
returned a single code for DNS failure, TCP refusal and handshake timeout. The
board has to say which.

So a debug board publishes its log to a broker over a deliberately plaintext
transport, since debugging TLS over TLS shares a failure mode with the thing
measured. Authentication is kept (a device cannot write outside its own
subtree), so what is given up is confidentiality, not access control. It is
inert unless a build turns it on, and the credential stays in the build
environment, not this public tree. The wire carries one thing back: a downlink
message runs one OTA check at once, through the function a button calls, so
OTA-2's guarantees hold and a spoofed publish only makes a check early.

## accepts

- an image built with no broker configured carries the sink inert and says so once, and no shipped image publishes anything
- no credential for the broker appears anywhere in the repository
- the console keeps working unchanged when the sink is active - it is an addition to the log, not a replacement
- a full log queue drops lines rather than blocking the task that logged, and the number dropped is reported in the stream
- the device authenticates to the broker and cannot publish outside its own device subtree
- a message on the device's own dn/ota topic starts an OTA check immediately, over the same TLS-verified, probation-and-rollback path OTA-2 already requires, and the terminal sees a line when the check starts and a line with its result

## note

The development images that the store publishes carry a broker address and one credential, built in by CI (DEV-13); that overrides the first accepts line until the production revisit.
