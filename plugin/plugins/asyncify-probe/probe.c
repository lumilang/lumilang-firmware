/*
 * A module that waits, written the way a plugin author writes waiting.
 *
 * The claim PLG-64 makes is that nothing new has to be written to get
 * suspension, so this file is deliberately ordinary: a loop, a helper two
 * frames down, a local held across the wait, and a call to an import that
 * does not answer straight away. No callback, no state machine, no flag
 * saying which step we are on, and nothing here mentions asyncify.
 *
 * The one thing a real plugin also has to have is the buffer. Asyncify
 * spills unwound frames into the module's OWN linear memory, because the host
 * never allocates inside a module; 512 bytes is eight times what
 * research/asyncify-cost.md measured a realistic handshake peaking at. It is
 * data, so it lands below __heap_base and costs nothing unless it pushes the
 * module over a 4 KiB step.
 *
 * Not a plugin anybody installs: wasm-add's role for suspension.
 */
/* @req PLG-64 */

/* The one verb that waits. Nothing about this declaration says so: whether a
 * verb waits is the capability author's knowledge, and it is written on the
 * verb (cap_wasm_host_t's fourth field), not here. */
__attribute__((import_module("env"), import_name("probe_wait")))
extern int probe_wait(const char *what);

/* The host reads this descriptor's address once and hands it back to
 * asyncify_start_unwind; it never writes into either field. */
static struct { unsigned begin, end; } g_unwind;
static char g_unwind_buf[512];

__attribute__((export_name("probe_unwind_data")))
int probe_unwind_data(void)
{
    g_unwind.begin = (unsigned) (unsigned long) g_unwind_buf;
    g_unwind.end = g_unwind.begin + sizeof g_unwind_buf;
    return (int) (unsigned long) &g_unwind;
}

/* How far into the buffer the deepest unwind reached. Read by the host after
 * the module is suspended, so the RAM figure in @@ASYNCIFY is measured on the
 * device rather than carried over from a host-tier sweep. */
__attribute__((export_name("probe_unwind_used")))
int probe_unwind_used(void)
{
    return (int) (g_unwind.begin - (unsigned) (unsigned long) g_unwind_buf);
}

/* One frame below probe_hello, with a local that has to survive the wait: if
 * `held` came back wrong, the total would be wrong and nothing would trap -
 * which is the failure this whole exercise exists to make impossible to ship
 * unnoticed. */
static int step(int n)
{
    int held = n * 10;
    int got = probe_wait("step");
    return held + got;
}

/* Three waits, a loop, and an accumulator across all of them. Straight-line
 * code: `total` and `i` are live at each suspension too. */
__attribute__((export_name("probe_hello")))
int probe_hello(int a, int b)
{
    int total = a + b;
    for (int i = 1; i <= 3; i++) {
        total += step(i);
    }
    return total;
}

/* Something else to ask this instance while it is logically blocked. It calls
 * no import, so asyncify does not instrument it - and it answering while the
 * three frames above sit unwound is the difference between a suspended module
 * and a stalled panel. */
__attribute__((export_name("probe_live")))
int probe_live(void)
{
    return 4242;
}
