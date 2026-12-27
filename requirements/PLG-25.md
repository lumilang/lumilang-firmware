# PLG-25 — A plugin keeps things through a capability, and reaching past one fails a build

## need

samsung-tv persisted its pairing token by calling ESP-IDF's key/value API in a
namespace of its own choosing, found only through a host shim. That is a
disclosure risk: `nvs_open` checks nothing about the namespace, and the Wi-Fi
password sits in plain text in namespace `wifi`, so the same three lines could
read it.

Two things were wrong. There was no persistence capability, though a plugin
that pairs holds a fact it cannot re-derive. And
`plugin/test/test_boundaries.py` let every header it did not recognise through
(all of ESP-IDF) and matched only the quoted include spelling.

So `keep` is the capability: credentials marked secret, a namespace
assigned from the plugin's id, and a bounded allowance, refused rather than
truncated. And the check is turned round: a header is refused unless granted,
by an exception in the manifest's `uses` with a written reason. This is a
compose-time boundary, not a runtime one.

## accepts

- a plugin persists a value across a reboot without naming a storage namespace, and the namespace it lands in is derived from its own id
- a plugin source including an ESP-IDF header it was not granted fails test_boundaries.py, whether it is spelled with quotes or angle brackets
- an exception is declared in the plugin's own manifest with a reason, and is printed by the check on every run whether or not it passes
- a header a capability has replaced cannot be re-granted by declaring it as an exception
- a value written as a secret is not returned by the ordinary read, and the set of sources that can read one back is a grep for one name
- a write that would take a plugin past its allowance is refused, and writes nothing
- no plugin source in the tree includes nvs.h
## note

The first run of the new check found nine of twelve plugins reaching past a
capability. Most are benign (a log tag, a JSON parser, the task scheduler) and
are now declared. Two are not and are recorded here, not fixed under this
requirement: net-agent holds `esp_wifi.h`, whose read-only use is one call but
whose other half can take the panel off the network, and it uses raw
`send`/`recv` on the descriptor `cap_tcp_connect` returns, so cap_tcp's four
published functions are a boundary its header describes and its return type
does not. Reopen to close those two.
