# DEV-35 — Two boards sharing a broker username never share a session, a namespace or a push

## need

The broker username was the board's identity: client id, topic namespace and ACL. Two boards holding one credential (an `admin` Guition 4848S040 and an NM-EPD-420, 2026-10-12) took over each other's session, their retained `up/*` alternated, and a `dn/*` push, an OTA included, reached whichever held the session. The ident id (SEC-10) is collision-safe and is the identity; the username is an account and an alias.

## accepts

- mqtt-link's and the log sink's client ids are the ident id (`<ident>`, `<ident>-log`) and never the username (DEV-40; a QEMU boot of two images sharing one account shows two sessions and no `session taken over`)
- the log sink's publisher and session-opening tasks have internal-RAM stacks, because a flash access on a PSRAM stack asserts and resets the board (Tab5, every 2.1 minutes); `tools/stackcheck.py` fails CI and pre-push for a PSRAM-stack task beside a flash call (`selftest`)
- a task whose stack is in PSRAM is a `psram` task in `tools/stackbound.json`, and `tools/stackbound.py check` fails when its call graph reaches a flash write, erase, NVS, partition or OTA call or the cache-off entry `spi_flash_disable_interrupts_caches_and_other_cpu`; `stackcheck.py` refuses a PSRAM-stack creation that is not one (`selftest` of both)
- a board's topics are `disp/<ident>/` from its first message (DEV-40); no probe, no grant and no username namespace remain, and a grant an older image kept moves nothing (host test)
- the announce carries `id` (the namespace), `account` (the username) and `ident`; `ALIVE` answers `@@HERE {"ident":"<id>"}`
- `tools/boardident.py <name>` lists every live board answering to a username, ident id or announced name; otaflash (push and approve), setupline, live_push and lumilang_deploy refuse, sending nothing, while more than one answers, and follow a name to the one namespace it moved to (`test_boardident.py`, `test_otaflash.py`)
- `labctl ident bind <ident> <account>` grants exactly that account `disp/<ident>/` (write `up/#`, read `dn/#` and `up/probe`), refuses an ident id bound to another account (id-taken), an unknown account, `server` and `homeassistant`; `unbind` withdraws it; the hourly reap re-applies the table after a broker restart, reloading only on a change (`labctl_ident_test.sh`)
- an ACL sync holds the same flock as the account sync; a broker ACL that is empty or lost a rule of ConfigMap `mosquitto-config` is rebuilt from it with a warning; an unreadable table or ConfigMap fails the sync and leaves the ACL; two binds at once both land, and unbinding the last one withdraws it (`labctl_ident_test.sh`)

## note

2026-10-19: the probe and the fallback to the username are removed by DEV-40; `labctl ident bind` stays for accounts that are not `admin`. Registered 2026-10-12 from the `admin` incident; the maintainer decided the same day to use the long board id. The design and the inventory of every short-id use were recorded on 2026-10-12. A bound namespace is reachable by every holder of the account's password, as the username's always was; mTLS (SEC-10 `certified`, CN = ident id as `%u`) needs only the probe pattern this adds. Home Assistant's follow-up (device registry by announce `id`, alias by `account`) is lumilang-ha's.
