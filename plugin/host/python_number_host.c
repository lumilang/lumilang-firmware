/* LumiLang's number functions for a host with no renderer: python_math.c's lumilang_python_number(), from the file lumilang.c
 * includes, the few names that file takes from the rest of LumiLang stubbed. @req PLG-176 */
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#define LUMILANG_AMALGAMATION 1
#define PANEL_PYTHON 1
#define LUMILANG_MATH 1   /* Python's number functions compute through the math part */
#define LUMILANG_COUNT(update) ((void) 0)
#define LUMILOG(level, number, ...) ((void) 0)
#define LUMILANG_SIZE_MAX 4096
#define LUMILANG_PX(value) (value)
#define LUMILANG_DENSITY 0
#define LUMIV_INLINE static inline __attribute__((always_inline))   // namecheck: ok LumiLang own macro (lumilang_internal.h), as lumilang_value_number.inc reads it
#define LUMIN_INT 1   // namecheck: ok the name lumilang_value_number.inc reads
#define LUMIN_NUMBER 2   // namecheck: ok the name lumilang_value_number.inc reads
typedef struct { const void *d; uint16_t h, s; } lumiv_t;   // namecheck: ok LumiLang's own type, stubbed
static int s_dpi = 150;
static bool lumiv_ok(lumiv_t value) { (void) value; return false; }   // namecheck: ok LumiLang's own name, stubbed
static int luminode_type(const void *document, uint16_t handle) { (void) document; (void) handle; return 0; }
static int32_t luminode_int(const void *document, uint16_t handle) { (void) document; (void) handle; return 0; }
static const char *luminode_span(const void *document, uint16_t handle, unsigned *length) { (void) document; (void) handle; *length = 0; return NULL; }
static int32_t size_in_range_int(int32_t value, int32_t low) { (void) low; return value; }

#include "cap_python.h"
#include "lumilang_math.h"
/* The opcodes number_function() and number_binary() read, in lumilang_value.inc's order (the ranges they test); test_python_math.py holds the results. */
enum {
    OP_LESS = 1, OP_GREATER, OP_LESS_EQUAL, OP_GREATER_EQUAL, OP_ADD, OP_SUBTRACT, OP_MULTIPLY, OP_DIVIDE, OP_REMAINDER,
    OP_MIN, OP_MAX, OP_POWER, OP_ATAN2, OP_HYPOT, OP_WRAP,
    OP_NEGATE, OP_COS, OP_SIN, OP_TAN, OP_ASIN, OP_ACOS, OP_FLOOR, OP_CEIL, OP_ROUND, OP_ABS, OP_SQRT, OP_SIGN, OP_LOG10, OP_RAND,
};
#include "lumilang_value_number.inc"
