/* Included before every source of this component (CMakeLists.txt). An image built with silent asserts
 * (CONFIG_COMPILER_OPTIMIZATION_ASSERTIONS_SILENT) passes its assert no file, line or text; cap_python.c's wrap tells a
 * MicroPython check from ours by the file, and its report names the line, so here file and line stay. The expression
 * and the function name go, as everywhere else in such an image. @req PLG-136 */
#pragma once
#if defined(ESP_PLATFORM) && !defined(__ASSEMBLER__)
#include <assert.h>
#if CONFIG_COMPILER_OPTIMIZATION_ASSERTIONS_SILENT && !defined(NDEBUG)
#undef assert
#define assert(check) (__builtin_expect(!!(check), 1) ? (void) 0 : __assert_func(__FILENAME__, __LINE__, NULL, NULL))
#endif
#endif
