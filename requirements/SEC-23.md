# SEC-23 — A document's image link never makes the panel fetch from itself, its link-local neighbours or a metadata address

## need

An `image` node's `src` may be an http(s) link, written in the document or bound to state, and the panel fetches it (PLG-95). A document from the store, a share, MCP or an AI - or a state an attacker publishes - could point it at the panel's own loopback, a link-local neighbour or the cloud metadata address 169.254.169.254 (an audit finding), and the panel would make that request for it. Home Assistant's camera links are on the LAN, so a private address has to stay reachable.

## accepts

- a link whose host is, or resolves to, an address in 0/8, 127/8, 169.254/16 or 224/3, or the IPv6 unspecified, loopback, link-local (fe80::/10) or multicast (ff00::/8) address, or an IPv4-mapped one of those, is not fetched; it is counted, and reported once a link on up/lumilang/report as `{"t":"refused","what":"image","why":"address"}` (`plugin/plugins/lumilang-remote/test_lumilang_remote.c`'s `link_addresses()`: literal, `user@` and resolved names)
- a link to a private LAN address (Home Assistant's) is still fetched
- the name is resolved once: the fetch connects to the IPv4 address that was checked and never resolves the name again, so an answer that changes in between (DNS rebinding) cannot move it (`link_addresses()`: a fake resolver answering a LAN address, then loopback); a name that does not resolve is not fetched
- a kept camera connection stays with the address checked when it was opened (PLG-194)
- the fetch keeps the link's name as its Host header, and for https as its SNI and certificate name: libcurl by `CURLOPT_CONNECT_TO` (`plugin/test/test_cap_https_stream_wire.c`'s `case_pinned_address()`), ESP-IDF's `cap_https.c` by esp-tls's `common_name` and a Host header
- a link whose authority is not plain `[userinfo@]host[:port]` is not fetched by address (ESP-IDF), so the client cannot parse a different host out of it than the one checked

## note

On ESP-IDF the pinned https handshake (SNI, certificate name through `common_name`) is read from esp-tls's source and compiled, not yet seen on QEMU or a board: no tier here has a TLS server the certificate bundle trusts.
