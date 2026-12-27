# WEB-51 — A proposal is worded as sure as its evidence: a weak one reads Possibly, pin-only evidence says so, and a tie asks which board is yours

## need

The measurement can rarely say which board it is: one sample of a kind, or several boards tied on the same pins. A card that says "This looks like" and offers Install reads as sure. The owner should read how sure the service is in plain words, and the default action on a weak proposal should be to decline it.

## accepts

- a weak proposal reads "Possibly {board}" and "Not this board" is the default action; a strong one reads "This looks like {board}" (test_page_fp.js, with a weak and a strong fake candidate, English and German)
- evidence of pins only reads "Only the pin pattern matches", never a chip, flash or touch match the answer does not carry
- no percentage is shown while the answer carries no calibrated figure
- an answer naming several boards the probe cannot tell apart shows them as a tie and asks which is the person's; none is recommended

## note

Words: reports/certainty/design.md section 5.4; tie: reports/probe-requirements/list.md G8. Whether the answer carries a weak flag or a calibrated figure is the service's (SRV-38); the page reads what it is given.
