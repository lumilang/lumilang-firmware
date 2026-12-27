# LAB-11 — SSDP discovery exercised without multicast

## need

SSDP is where every UPnP plugin starts, and it was the one capability the
emulator could not run at all: QEMU's user-mode stack carries no
multicast, so the M-SEARCH never left and the log said so. The client
never joins the group - it sends, then reads unicast replies on its own
ephemeral port - so the group address is doing nothing but addressing.
Moved to the host address SLIRP already provides, every line downstream
of the send runs against mock responders rather than against silence.
The address is a build-time choice so a shipped image is unaffected.

## accepts

- a set composed with a target searches it, with no edit to capability source
- one search returns several responders, and the LOCATION each names is fetched and parsed
- a set composed without a target searches the real multicast group

## note

Three things this does not reach, so a green suite is not read as more than it is. Unsolicited NOTIFY is untested: announcements arrive unrequested and SLIRP is NAT, so nothing outside can open a socket to the guest (a tap device would fix it). IGMP membership and multicast TTL are never exercised, because the client never joins, and the responders answer in fixture order, immediately, so the fan-in a real network produces inside the MX window is not reproduced (both need real hardware). The status is `next` rather than `gap` and nothing is re-anchored: `plugin/plugc.py` still turns `SSDP_TARGET` into `-DCAP_SSDP_ADDR`, but every accepts line is about a search exercised against responders, and there are none.

