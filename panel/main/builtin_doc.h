/* The panel's own screen documents (screens/<name>.lumi.json), packed deflated into one bundle at build time. */
#pragma once

/* Entry `name`'s text inflated into a heap buffer the caller frees; NULL, logged with the reason, when it cannot be.
 * The inflate borrows about 11 KB of heap for as long as it runs. @req FMT-31 */
char *builtin_doc(const char *name);
