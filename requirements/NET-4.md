# NET-4 — The device's network, reachable as tools

## need

An agent working a customer's integration needs a socket on the
customer's segment, and the panel is already standing on it - a scan run
from a laptop somewhere else answers a different question. The verbs are
the ones a person would use by hand: what link do I have, what is on this
segment, resolve this, open that, send, receive. They belong on the
control channel the harness already drives, so an MCP server is one more
consumer of it rather than a second interface into the device, and they
are composed in rather than always present: an image whose plugins never
touch the network should carry neither the sockets nor a way to ask them
questions.

## accepts

- an agent can read the device's link and Wi-Fi state, resolve a name through the device's resolver, and discover the segment
- an agent can open TCP and TLS connections through the device and move bytes both ways, binary included
- TLS terminates on the device, not on the host running the server
- a tool naming a host refuses before sending when no scope is declared or the target is outside it, and the refusal is audited
- a set composed without the agent has neither the verbs nor the code

## note

Two defects found by running it, neither visible in review. TCPOPEN reset the device ("a stack overflow in task sim_ctrl") because a 2 KB buffer and 672 bytes of scratch sat on a 6 KB stack that lwIP had to share; the buffers are static now and a set carrying the verbs gets a 10 KB stack. And scope was checked against the hostname, which netscout refuses to accept: a scope is a set of networks, and checking a name rather than the address it resolves to is advisory at best. The check resolves through the device first and refuses on the address. One gap remains, stated rather than closed: `https_request` checks the resolved address and then fetches by name, because the device resolves again itself to verify the certificate. The guarantee is "the name resolved into scope when it was checked", not "the packet went where this server looked".

