/* The same twenty checks, against the generic module host. Same source, one
 * define apart - which is the whole claim wasm-host makes on its first day: a
 * host that was not written for the calculator runs the calculator's module
 * exactly as the shim written for it does. */
#define CALC_ID "wasm-host"
#define main    calc_suite_host
#include "../calculator/test_calculator.c"
