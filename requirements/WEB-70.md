# WEB-70 — The not-recognised end card offers a support request for the board that asks for the person's words and three labelled pictures, shows exactly what goes before it is sent, and the page shows the request's status on a later visit

## need

The person whose board cannot be set up yet should be able to ask for it where they already are, say in their own words what they did and what went wrong, show the board and the error, and see on a later visit whether it has become supported, without an account or a mail. A request with only a log is of no use to the maintainer who reads it (owner request R66).

## accepts

- the not-recognised end card shows Ask for support for this board beside the forum help link; the touch-issue card opens the same form
- the form asks first, in a text field with a prompting example, what the person did and what went wrong (at least 10 characters)
- then three labelled, optional picture places: front of the board, back of the board (it helps tell similar boards apart) and the error; each takes a chosen or dropped file, and a pasted screenshot goes to the error's place
- under the text field one line says not to write passwords, Wi-Fi passwords or anything private, who reads the request and how long it is kept; there is no name, address or consent field
- each picture is drawn on a canvas in the browser and sent as a JPEG of at most 1600 px on its longer side, so no metadata block (location included) leaves the page; a picture the browser cannot read says so and is not sent
- Check what will be sent shows the words, the pictures with their labels and the whole log of the visit as it will go, its secrets replaced as in WEB-37 (the Wi-Fi password never appears); nothing is sent before Send
- Send posts one multipart request with the words, the log (its last 1 MiB) and the pictures to the support-request route with the session key; the card then says the request is sent
- on a later visit My setups shows each request's state: recorded, answered, or now supported with a link to set the board up; and a forget action that deletes the session and its request
- every string is in English and German; page tests render the form, refuse too few words, send words, a picture and the log as shown, show that an unreadable picture is not sent, and show that a Wi-Fi password in the board's log is replaced in what is shown and sent
