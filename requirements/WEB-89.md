# WEB-89 — A photo question says in one sentence why the page asks for it now, what to photograph, what happens to the photo, and that it is optional

## need

A photo card came up between two lamp tests with no reason, and a person cannot tell whether it is needed or what it is used for. An owner stopped at it because its first sentence ("cannot yet name your board") read as a failed identification.

## accepts

- the photo card opens with one sentence naming why it is asked, by the last lamp or picture answer before it: none yet, the lamp showed nothing, or a picture's answer fits no setting; each sentence names the back of the board and its printed markings, never the screen
- a second sentence says the photo is optional, is kept to recognise boards, is read by an AI service and can be deleted under My setups
- the card keeps its one primary button and Skip, and shows no other callout (`tools/test_page_steps.js`, `tools/test_page_cards.js --browser` budget)
- both languages carry each sentence (`tools/test_page_strings.js`); a card that always gives the first reason turns `tools/test_page_fp.js` red
- Skip is a button beside the primary one, and no sentence says the board is not named or the probe failed (`tools/test_page_fp.js`)

## note

The AI reads printed markings, never the colours of a screen, so the card does not promise that. Retention is the consent text's (SRV-39): the photo is kept as identification data, not for this detection only. The service puts the photo before a lamp or rail step; SRV-110 keeps it out of a picture.
