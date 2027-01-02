# Python here and Python on a computer

The panel runs [MicroPython](https://micropython.org): the same language with a small library. Most code runs as it is. This table is
made by running each line on both.

<!-- generated: differences -->
<!-- end -->

Also different:

- A whole number above 1,073,741,823 raises `OverflowError`; on newer firmware an app with the network can go far beyond that.
- Numbers with a fraction have about seven digits. Count money in cents.
- There is no `pip`. An app is one script of its own.
- An error's text can differ. Compare its type, not its words.
