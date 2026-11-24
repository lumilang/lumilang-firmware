# What the Examples app looks like

<!-- @req PLG-115 -->

A column on the theme background: a title, a muted line saying what the app is doing or what went wrong, and a list that
scrolls with a scroll indicator. The first screen is the topics, the website's examples page in its order ("8 Shapes and
bound values", "3 Motion", ... "12 Art: 3D"): the title is "Examples" and each row is a topic's name led by the number of
its examples. A tap on one shows that topic's examples, titled by the topic's name, one row each. There is no pager and
no page count; a finger scrolls the list, however many rows it holds, and only the rows in view are drawn. Every row is
at least 7 mm tall and as wide as the glass allows; on a round glass the column is the inscribed 70 %.

Within a topic the examples checked for this glass come first, plain. After them come those not checked for it, each
key starting "? ", and last those that open nothing, each starting "! ". The line above the list says what the marks
mean ("? not checked for 800x480-colour, ! does not open") and is not there when every example is checked.

| moment | the glass |
|---|---|
| opening | the title and "Loading the examples..." |
| topics listed | the topic keys, no line |
| a glass no example is checked for (the Tab5's 1280x720 today) | "No example is checked for 1280x720-colour yet." above the topics, which are all listed; every example in them is marked "?" |
| a failure that may pass (no network, a short or cut body) | the line saying so, and a Retry key above the list; Retry reads the same thing again |
| tapped topic | "Loading <topic>..." until its examples arrive |
| tapped example | "Loading <name>..." until the document arrives |
| tapped "!" example | the reason in the line ("That example is too large to send to a panel."); nothing is read, the list stays |
| running | the example itself, full screen, with its sample state; what it emits goes nowhere |
| back | from an example: the topic's examples; from them: the topics; from the topics: the system's, to Home (each list is at its top again) |

An example not checked for this glass opens like any other; it may not look right. One this panel cannot hold (too large
to send, or the memory left cannot take it, or it was tried and could not be drawn) stays in its topic marked "!" and is
never hidden. While an example runs, a document Home Assistant sends waits: the app is in use until the person goes back.
