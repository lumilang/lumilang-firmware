# WEB-76 — The detect card makes Start detection its centre, shows the safety note and check strip only before the press, and demotes its other actions to links

## need

The maintainer decided that the detect card carries warnings, not instructions, and that the start button is its central element. After the press the question of the run stands alone.

## accepts

- before the press the card shows Start detection large and centred as its only primary control, the note on what detection does to a board, the check strip with the three safety lines (the mains line emphasised, not styled as an error) and one closed Details; Need help setting up? is a secondary button and Back a link below
- after the press (the probe running, the page busy or a question waiting) the note, the strip and the Details are hidden; going back to the card shows them again
- keyboard focus lands on Start detection, also when the service answers after the card opened, unless a field is being typed in; a callout on the card folds the note with the strip (WEB-82); at 400 px it is full width and the check strip ends above the fold
- the note and the strip are in English and German; the note's figure is the probe's 73 microampere pull, 0.07 milliampere
- the note and its strip exceed the safety card's sentence and word budget of WEB-69 on purpose (owner content kept, breach recorded)

## note

The note's line that no board was damaged in tests rests on the owner's account; no test or record in the repository establishes it. Unverified on glass.
