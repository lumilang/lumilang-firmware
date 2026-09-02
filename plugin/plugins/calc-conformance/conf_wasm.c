/* The same twenty checks, against the module. Same source, one define apart. */
#define CALC_ID "calculator-wasm"
#define main    calc_suite_wasm
#include "../calculator/test_calculator.c"
