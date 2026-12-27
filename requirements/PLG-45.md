# PLG-45 — SSDP discovery survives one lost M-SEARCH

## need

Neither the Android app nor a board could discover a real Samsung TV over SSDP. `cap_ssdp_search()` is the one discovery path both call through, and it sent one M-SEARCH and never retried. SSDP is UDP with no delivery guarantee, and OWNER/reference-implementations holds hardware evidence that one send is not enough: a playing Sonos zone answered only 9 of 12 solo M-SEARCHes, raising the burst from 3 to 8 bought nothing, and the Samsung reference client already sends 3.

Naive retries would regress `plugin/plugins/net-agent/net_agent.c`, the one caller that does not dedupe and reports every responder it hears. So `cap_ssdp_search()` dedupes by source address and calls back once per source; the other callers needed no change. `plugin/test/test_ssdp_wire.c` proves it on the host against a forked loopback UDP responder, and nothing about real hardware, an emulator or multicast: QEMU's user-mode stack carries none (an emulator mock is LAB-11).

## accepts

- a responder that answers only the 3rd of 3 retried M-SEARCH datagrams from cap_ssdp_search is still discovered, where a single send would have found nothing
- a responder that answers all 3 retried M-SEARCHes from one source invokes the search's callback exactly once, not three times
- a reply shaped exactly like a real UPnP responder's (status line, CACHE-CONTROL, a bare EXT:, LOCATION, SERVER, ST, USN) is parsed for a correct LOCATION and USN
- cap_ssdp_search returns ESP_ERR_INVALID_STATE only when all 3 send attempts fail, not the first
