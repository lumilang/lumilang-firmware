# WEB-95 — Each main build publishes the LumiLang examples as files named by their bytes under the store origin, and the site proves it serves them

## need

The Examples app of a panel (PLG-115) reads documents the site serves. The generator turns lumilang/examples into one
file per glass class and one per document and state, as a panel is sent them, and the site keeps what a panel that
fetched the previous index may still ask for. A document the panel cannot be offered is left out by name, never silently.

## accepts

- tools/examples_site.py build writes an index naming a class file per glass key read from renders.conf, and every file is named by the first 16 hex digits of its sha256 (tools/test_examples_site.py)
- a second build of the same tree is byte for byte the first, and an example whose renders differ only by theme is listed once (tools/test_examples_site.py)
- a document over 256 KiB or linking a picture over http is left out and listed in skipped.json with the reason, and a class over 96 examples or 16 KiB is refused by name (tools/test_examples_site.py)
- a topics file lists the website's topics (docs/src/groups.js) in order, each naming a file of its examples whether or not checked for a glass, with a mask of the glasses and a code for one left out; class files older panels read are unchanged (tools/test_examples_site.py)
- publish writes the index last, keeps the previous index's files, prunes every other, and refuses a name already published with other bytes (tools/test_examples_site.py)
- readback reads the served index, every class file and one document and state per class from outside, and refuses a file that is not the bytes the index names (tools/test_examples_site.py)
- the pages job publishes the examples after the site and reads them back from outside with no token

## note

Layout version 1, under <store origin>examples/: index.json, <name>.json, skipped.json; the topics file and the topic files are additions older panels never read. A panel in the field asks for these
paths for as long as it runs, so the site and any later store must serve them.
