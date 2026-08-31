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
