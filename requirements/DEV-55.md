# DEV-55 — A lab's push to a board dials as the account the board is logged in as, refuses what cannot confirm there, and moves at a pace the board's reports can follow

## need

A lab image dials as one broker account, and the broker lets only the account a board is logged in as speak on its namespace. So a push
from a lab whose account is not the board's would install an image that stays silent, cannot confirm and is rolled back about ten minutes
later. For a lab build the push therefore builds the image as the board's current account, read from the board's retained announce, so it
just works; where that account's credential is not in this lab, it stops before building with one line saying where to put it. Bytes that
already name a wrong account cannot change it, so they are refused before a byte moves. One that embeds the wrong manifest key never
confirms either. The push window is sized from the board's report interval, so it never waits for a report that cannot come.

## accepts

- a lab build for a board logged in as another lab account `lab-x` is built with that account and its credential (PANEL_MQTT_USER/PASS, MQTT_LINK_ID/PASS) and goes ahead with no `labctl ident bind`; the credential is a file named `lab-x` in the accounts folder (`OTAFLASH_ACCOUNT_DIR`), never printed (test_otaflash.py)
- with no such file it stops before building, in one line naming the file and the lab whose shell holds the credential, and sends nothing (test_otaflash.py)
- `--image` bytes that dial as another account than the board is logged in as are refused before any byte, saying the board would stay silent and roll back after about 10 min; an ident on `admin` or no account still names `labctl ident bind` (test_otaflash.py)
- a build whose bytes do not name the account it was asked to dial as is refused (test_otaflash.py)
- the same checks apply to `--image` and chain orders; an ident the board holds under another account than `admin` is refused for bytes that name a different account; a board naming no ident id, and bytes just built in a lab that name no lab account, are refused too (test_otaflash.py)
- it refuses a signed lab image this run built whose bytes do not hold the dev manifest signer's public key; a board on another channel is not judged by that manifest (test_otaflash.py)
- no flag overrides a refusal (DEV-58), and a check that cannot reach the broker or the manifest refuses too; a push window under the report interval plus one chunk is refused, and the default (65536 B window, 2048 B chunk) is above it (test_otaflash.py)
- a boot log from a board logged in as another lab account shows a push from this lab confirm

## note

2026-11-26, display-fleet#4670. The 131072 B window with 4096 B chunks stalled twice on the Waveshare 86 box; 65536/2048 pushed. The stall's
cause is not isolated: the default now matches what worked, and the guard holds only the floor that arithmetic proves.
