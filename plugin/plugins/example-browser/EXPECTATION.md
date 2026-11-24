# What the Examples app looks like

<!-- @req PLG-115 -->

A column on the theme background: the title "Examples", a muted line saying what the app is doing or what went wrong,
and up to five keys, one per example, each titled by the example's name. With more than five, a row below them holds
"<", the page ("2/9") and ">". Every key is at least 7 mm tall and as wide as the glass allows; on a round glass the
column is the inscribed 70 %. The list scrolls on a glass too small for five keys; the pager never does.

| moment | the glass |
|---|---|
| opening | the title and "Loading the examples..." |
| listed | the keys, no line |
| a failure that may pass (no network, a short or cut body) | the line saying so, and a Retry key above the list |
| the glass has no checked example | "No example is checked for 1024x600-colour yet." and no key |
| tapped | "Loading <name>..." until the document arrives |
| running | the example itself, full screen, with its sample state; what it emits goes nowhere |
| back | the list again, on the same page; back once more is the system's, to Home |

While an example runs, a document Home Assistant sends waits: the app is in use until the person goes back.
An example this panel cannot draw (too large for its memory) is said in the line above the list.
