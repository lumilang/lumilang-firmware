/*
 * Proves PLG-38's resource registry rather than its import shapes:
 * wasm-caps-probe showed a value crossing the boundary, this shows a native
 * resource the host opened on this module's behalf getting closed even when
 * the module traps before it ever asks it to.
 *
 * `open` starts something host-side that outlives the call that opened it -
 * a stand-in for the connection an https/websocket bridge would hold - and
 * `boom` traps unconditionally. Nothing here closes what `open` opened; the
 * point is that nothing has to.
 */
/* @req PLG-38 */

__attribute__((import_module("env"), import_name("res_open")))
extern int res_open(void);

__attribute__((import_module("env"), import_name("res_poll")))
extern int res_poll(void);

__attribute__((import_module("env"), import_name("res_result")))
extern int res_result(char *buf, int cap);

__attribute__((import_module("env"), import_name("res_close")))
extern void res_close(void);

__attribute__((export_name("do_open")))
int do_open(void)
{
    return res_open();
}

__attribute__((export_name("do_poll")))
int do_poll(void)
{
    return res_poll();
}

__attribute__((export_name("do_result")))
int do_result(void)
{
    char buf[32];
    return res_result(buf, (int) sizeof buf);
}

__attribute__((export_name("do_close")))
int do_close(void)
{
    res_close();
    return 0;
}

/* The divisor arrives as an argument rather than a literal or a static 0,
 * for wasm-add's own reason (see add.c): the compiler can see a static never
 * written to is always 0 and fold the whole function to something that never
 * emits a div instruction at all, which traps nothing. An argument is opaque
 * until the call, so this is a real WebAssembly trap raised at run time. */
__attribute__((export_name("boom")))
int boom(int a, int b)
{
    return a / b;
}
