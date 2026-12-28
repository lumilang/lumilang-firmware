# FMT-34 — A server document may travel as a deflated bundle of one entry to a panel that announces it reads one

## need

The maintainer decided on 2026-12-23 that a document's size is its compressed size. A screen's minified JSON deflates to
a fifth to a quarter (35,341 B to 7,636 B for one example), and the panel's ROM already holds the decoder FMT-14's
bundles use. A document sent compressed must not break a sender or a panel in the field, must not need the
compressed, inflated and parsed document in memory at once, and must not let a small message expand without bound.

## accepts

- the compressed form is an FMT-14 bundle of one unsigned entry on the same topic as plain JSON; its first byte `F`, which cannot start JSON, tells the two apart
- `lumibundle.py`'s `pack([Entry("doc", "document", text, "deflate4k")])` writes it: raw deflate whose distances stay within 4,096; a stored entry is read too
- a panel that reads it lists `doc_bundle` in its announce's `caps`; a sender sends the bundle only to such a panel, plain JSON to any other
- `panel/main/plug_doc.c` holds the bundle until it is whole, checks it with FMT-14's reader and inflates it through a 4 KB window into the parse plain JSON takes, under the parse's memory rule; the decoded text is never held whole
- the document's fingerprint is that of its decoded text, so the document guard (SEC-22) bars it as it bars the plain text
- a bundle or entry of more than 512 KB is refused before its decoder is allocated, one declaring more on its first piece (`too_large`); no room for the bundle or the decoder is `no_memory`, and the sender then sends the plain text
- a cut, a wrong digest, a distance past what the window holds, bytes after the deflate stream or the bundle, decoding past the declared size or a second entry is `bundle_corrupt`; the panel keeps its last screen and reports it
- `panel/test/test_lumibundle.py` pours texts that end and repeat on the window's edges, and each refusal; the lumilang-remote host test sends bundles through MQTT in pieces, and each refusal frees what it took
- `panel/test/qemu_doc_bundle.py` draws screens sent compressed as their plain text draws them, one refused `no_memory` drawn from the plain text sent after it, a 32 KB window and a match the full window cuts refused, and the guard bars a crashing one sent compressed

## note

The bundle, tinfl's 11 KB and a 5 KB window are held while the entry is parsed; without PSRAM that is internal RAM
on top of the parse, so a large document can build as plain text and be refused `no_memory` as a bundle. A 4 KB
window costs 3 to 8 % in size against 32 KB. The window slides by 1 KB, so a distance between 4 and 5 KB is
either decoded right or refused; a farther one is always refused. Every view reader takes a bundle, not only the
server's document. A signature is neither needed nor checked. Figures are in the pull request.
