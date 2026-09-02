/*
 * The smallest module that can fail.
 *
 * Nothing about this is interesting except that the firmware did not compile
 * it. It is built by wasi-sdk's clang for wasm32 with no libc and no entry
 * point, so what reaches the device is a few hundred bytes of bytecode with
 * one export and no imports at all — which makes it the honest first
 * measurement of what the runtime costs before any host API exists to blame.
 */
__attribute__((export_name("add")))
int add(int a, int b)
{
    return a + b;
}

/* The smallest module that can fail, actually failing.
 *
 * i32.div_s traps on a zero divisor - it does not return an error, it aborts
 * the instance - so this is a real WebAssembly trap raised from inside a
 * module, which is the thing PLG-16 says must not take the panel with it.
 * There is no way to write this in C that the compiler will not try to be
 * clever about, so the divisor arrives as an argument. */
__attribute__((export_name("boom")))
int boom(int a, int b)
{
    return a / b;
}
