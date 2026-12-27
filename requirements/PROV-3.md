# PROV-3 — Every network a scan finds can be chosen on the panel, and a hidden one can be typed

## need

A person in a block of flats sees twenty or more networks. The picker drew the strongest eight and kept no
more, so a home network ninth or weaker could not be chosen on the glass, and a hidden network could not be
chosen at all. This is the first thing a new panel asks of its owner.

## accepts

- every distinct network name a scan finds is a row of the picker, strongest first, up to the 64 rows a LumiLang list holds; past that the status line says how many are not shown and the panel logs it (`panel/test/test_wifi_picker.c`, 1, 8, 9, 30, 64 and 80 networks)
- a name heard from several access points is one row with the strongest signal; when some of them are open and some secured the row says so and asks for a password, which may be left empty
- a name of 32 bytes or with JSON's special characters reaches the stored credentials exactly as the radio reported it
- the row Other network takes a typed name and then the password page, for a network that hides its name
- the scan's records and the rows are heap held while the picker needs them; the picker adds no static RAM
