/*
 * The smallest module that exercises PLG-38's three new import shapes.
 *
 * wasm-add is the phase-1 measurement for "does a module the firmware never
 * compiled load and run" with no imports at all. This is the same idea for
 * the shapes that came after: a module that imports one of each of
 * CAP_WASM_HOST_I, CAP_WASM_HOST_SI and CAP_WASM_HOST_BUF and folds their
 * answers into one export a host can check deterministically. It exists so
 * plugin/test/wasm_conformance.c has something to run the new shapes
 * through end to end, against a real WAMR instance - not so a plugin ships
 * it. There is no plug_ export here and no document; that is what
 * REGISTER's kind="raw" already means for wasm-add and it means the same
 * thing here.
 *
 * -nostdlib, no libc, no WASI: the import list is exactly the three names
 * below, which is what makes it countable.
 */
/* @req PLG-38 */

__attribute__((import_module("env"), import_name("probe_i")))
extern int probe_i(void);

__attribute__((import_module("env"), import_name("probe_si")))
extern int probe_si(const char *s);

__attribute__((import_module("env"), import_name("probe_buf")))
extern int probe_buf(char *buf, int cap);

/* Folds all three answers into one number a host can check without decoding
 * a document: probe_i() and probe_si("probe") are fixed by the test's own
 * host functions (see wasm_conformance.c), and probe_buf() is summed byte by
 * byte so the buffer's *contents* - not just its length - crossed the
 * boundary intact. */
__attribute__((export_name("probe_sum")))
int probe_sum(int a, int b)
{
    char buf[64];
    int n = probe_buf(buf, (int) sizeof buf);
    int total = a + b + probe_i() + probe_si("probe");
    for (int i = 0; i < n; i++) {
        total += (unsigned char) buf[i];
    }
    return total;
}
