# DEV-45 — The development MCP server lists the panels on the broker and sends them allow-listed control verbs, for the signed-in users on its list

## need

An agent that builds a screen needs to see which panels are on the development broker and to drive one (read it, tap it, read its log) without a cable or a lab. The public MCP serves no debug capability; the maintainer decided on 2026-10-20 that the development instance is the one exception, for the users on a list, and DEC-185 records it. The code lives in the private repository, never in a published artifact.

## accepts

- with LUMILANG_MCP_PANELS unset the server registers no panel tool and opens no broker connection; with it set, the server refuses to start without sign-in, a user list and broker credentials (host test)
- a user outside LUMILANG_MCP_PANELS_USERS sees no panel tool; an anonymous call to one gets the sign-in challenge (host test)
- panel_list, panel_ctrl and panel_log reach the broker and the retained state only through panelsVisibleTo(user) and canAccess(user, id); a policy that returns a subset hides the others from all three, and a hidden id is refused with the error of an id that does not exist (host test; a mutation that bypasses the policy fails it)
- panels are keyed by their ident id, the id in disp/<id>/, never by name or MAC
- panel_ctrl sends one line to dn/ctrl only if its first word, whole, is on the allow list; every other verb is refused naming it, CHAIN, LOADER, PLUGRM, CRASH, WDOG, MADCTL, PPADEV and a POWER or EPDVARIANT with a value included (host test; a mutation that widens the list fails it)
- at most one panel_ctrl call is in flight per panel; a second is refused at once with the panel's name, and a call that ends without its end marker keeps the panel busy until its replies are quiet (host test against an in-process broker)
- a verb that starts DEV-41's five-minute control period is answered with that fact and the way to end it, FOLLOW RELEASE
- panel_list gives for each panel its id, model, board, firmware, online or offline and up_ms with the age of that reading, and calls it alive only when up_ms advanced between two live readings
- the broker account lumilang-mcp reads disp/+/up/# and writes disp/+/dn/ctrl only; a publish to dn/ota or dn/setup is refused by the broker (dev broker, one test against a non-existent id)
- panel_http(id, method, url, headers, body) sends the request through the same switch, user list and policy as the other tools, and panel_ctrl keeps refusing HREQ, HCANCEL, HTTPS and OPEN (host test)
- the frames are reassembled and checked: a gap, a repeated or reordered frame, an end frame that disagrees with what arrived, and a stall each end the call with a named error (host tests on shared vectors; a mutation that drops the sequence check fails)
- a body over LUMILANG_MCP_PANELS_HTTP_MAX_BYTES (default 8 MiB) is stopped with HCANCEL and the call says how many bytes had arrived; nothing is truncated
- a text body of at most 64 KiB comes back inline; any other body as a signed link that expires, served as an attachment (host test)
- a request needs LUMILANG_MCP_PANELS_HTTP_SCOPE, networks and host names with no default and no wildcard (NET-2); a target outside it is refused before anything is sent; every request is logged with method, host, status and bytes, never a header value
- `render` with `panel` shows the verified document on a panel the user may use, through DEV-49's session (`lumilang.render`), verified on the panel's own board within 64 KiB and 16 KiB: an unarmed panel is armed for 5 minutes, an armed one left alone; a panel that cannot is refused in `preview.reason`, and the render still answers (host test, in-process broker)
- hypothesis: on a live dev panel, ALIVE, INFO and TREE are answered through the deployed server, then one TAP and FOLLOW RELEASE (glass); panel_http fetches a LAN endpoint, an https URL and a body larger than any panel buffer (glass); a `render` preview's picture stays after the script ends (glass)

## note

2026-10-20: the maintainer decided that the development MCP instance may enumerate and interface with every panel on the broker, with no per-account scoping, for the users on LUMILANG_MCP_PANELS_USERS. Binding panels to accounts comes later (display-fleet#2895). The lookup is already one policy function so that change is one function body.

2026-10-20: panel_http reaches whatever the panel can reach, so it is a request forged from inside the user's network; the maintainer accepted that for the development instance, behind the scope above and the user list.

2026-11-16: the maintainer decided that `render` may preview on the user's own allowed dev panels through the dev Python session, with no broker ACL change and no firmware change (a private issue, merged and deployed as c11f7c5).
