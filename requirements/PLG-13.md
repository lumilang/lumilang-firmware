# PLG-13 — A plugin can answer the control channel, and the MCP server is the example

## need

An agent given tools that act on a customer's network through the panel is the first thing built on this architecture that somebody outside this repository would want to build again, so it is a worked example. The whole device side is a plugin: `net-agent` requires control, tcp, tls, https and ssdp, claims fourteen verbs in its `init()` and answers them; the core names none. The MCP server in `mcp/` is a host-side client of that channel.

A plugin also calls out to any capability it declared, and verb registration is such a call: `cap_control` owns a verb registry, the core offers an unrecognised line to it through a weak symbol, and no fifth entry point is needed. The split to copy: a capability owns machinery, linked once; a plugin is an application over capabilities named in a manifest; the core owns the channel and console.

## accepts

- an agent can drive the device's network through documented tools, with no code in the core specific to that agent
- the verbs are a plugin's: composed in, absent otherwise, and never named in core
- a plugin adds a verb without changing PLUG_API_ENTRY_POINTS
- two plugins claiming one verb is refused at registration rather than decided by link order

## note

One thing a field-built plugin inherits rather than owns: the console
strip that makes the activity visible. NET-3 asks that a person at the
panel can see the device being used, and an app that could replace the
console could remove it - so the core owns the strip and cap_control
lends plugins a line into it.
