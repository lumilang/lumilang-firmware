# WEB-37 — The install and bring-up pages offer Get help when setup ends and in My setups: publication consent, photos opted in one by one, and a ready-to-paste Home Assistant community post

## need

The support link is only useful posted where helpers are, with the facts a helper asks for first.

## accepts

- Get help shows when setup ends, kept or failed, when a write that had begun fails, and on every My setups entry; nothing is published before it is pressed with the unticked consent box ticked
- pressed, it opens the run's own session where the run measured the hardware now on the port, whatever board it was written as; else what the person gave in this tab for it; else the one help opened for it before; else a new one naming the board written (`tools/test_page_fp.js`)
- another hardware's session is not opened where the page can tell the two apart (WEB-115), text or photos given for another board start a session of their own, and help's new session never becomes the one the person is filling in; a deleted session, or one the service lost, gives way (`tools/test_page_fp.js`)
- the session's photos are listed unticked and only the ticked ones are published
- once made: the link, its expiry, the post in a read-only box with a Copy button, and a link to the forum category
- My setups keeps the link with the session; the owner adds an image (with consent), adds a note, or closes it there; an expired link reads as expired
- beside the form and beside a request for support stands the complete log of the visit: every line of the board, every line the page sent, its steps, versions, chip, hardware id and chosen board
- in that log only secret values are replaced (passwords, logins, codes, tokens, server addresses), each by one name; it says what a reader of the post can see, and the page sends it nowhere
- a password or login of small letters alone that only a sentence names (`using password dolphins`), or of digits alone in brackets (`pin (123456)`), is replaced there; in other lines once a field, quotes or the page name it too (`tools/test_serial_log.js`)
- page tests render the form, refuse without consent, and copy the post
