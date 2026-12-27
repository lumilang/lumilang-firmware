# WEB-47 — A failure card names the cause the page saw and the one action that follows from it

## need

Early failure cards sent every write error to the BOOT card and gave no cause. People then did the wrong thing: unplugged a working board or held BOOT for a lost cable. A failure card must say what failed and what to do about exactly that.

## accepts

- a write that dies before its first block shows "The write failed before the first block was confirmed", the detail once, then "Hold BOOT, press RESET, release BOOT, then press Try again", in English and German (test_page.js, `stubLeft`)
- a lost cable or USB connection says so, offers Try again (test_page.js, the lost-cable scenario)
- an error that merely contains "connect" in a later stage ("Unable to verify flash chip connection") shows the write card with its percentage, not the BOOT card (test_page.js, the verify scenario)
- a panel that started its earlier firmware again after an install or update is named as that: the page says which version runs, which one was left, and the reason the panel recorded, with one next step; with no recorded reason it says the reason is not known (WEB-109): NOT HELD, the page does not say it today

## note

reports/flash-retry/report.md. The retry from a fresh connection with the stub left running is WEB-39. Merged and tested on a mock port under WEB-35 and WEB-39 markers; unverified on glass.
