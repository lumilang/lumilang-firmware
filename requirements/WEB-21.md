# WEB-21 — A docs page keeps live renderer instances to the screens in view plus three, recycled as the reader scrolls and navigates, and a failed instantiate can be retried

## need

Every wasm instance reserves address space the browser gives back only once
the instance is collected, and a renderer process has room for about 125 of
them. The docs index draws 21 screens and the library page 35, each once
holding its own resident instance (WEB-8); a switch that changes which module
a screen asks for (2x pixels, the comparison) left the old one referenced,
and a page the browser keeps for back/forward held its instances while away.
Otherwise a reader who flips a switch, or keeps several tabs, meets `renderer
unavailable: out of memory` and only a reload helps. So the instances are one
pool sized to the screens on view plus three: one scrolled away is reset and
reused by one scrolling in, not made and dropped. When an instantiate does
fail, the page says why and lets the reader try again.

## accepts

- after a garbage collection, a docs page holds at most as many live renderer instances as it has screens in view plus three (plus the metered 1x one that sits beside a 2x panel, MEA-3), at every scroll position of the index and of a 35-screen page, through 2x on and off, the comparison on and off, and repeated navigation
- scrolling a long page top to bottom and back makes fewer instances than it has screens (they are recycled), each screen still draws its own document, and the count is the same at every visit to a page, even when the browser reports late which screens are in view (no screen leases a renderer before that report)
- a `pagehide` the browser keeps (back/forward cache) drops every instance of the page; the next frame makes new ones
- an instantiate that fails is shown with its reason (`renderer unavailable: ... Out of memory`) and a retry button; retry draws the picture once memory is free again, and a failed compile is not remembered

## note

docs/verify_memory.mjs (headless Chrome, WeakRef to each instance's memory) goes red on a build without the pool: index 21 live instances (18 MB) at any scroll, 42 (78 MB) after 2x on/off, library 35 (26 MB). Headless Chrome never keeps a page for back/forward, so the test sends the `pagehide` itself; that a real bfcache retains a page's instances is a hypothesis. A screen scrolled away draws cold at its own clock when it returns (WEB-8).
