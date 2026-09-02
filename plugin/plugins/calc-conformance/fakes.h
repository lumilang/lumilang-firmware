#pragma once
/* On a device there are no fakes.
 *
 * The host harness replaces every capability under a plugin; this run replaces
 * nothing, because the whole point of it is that the module executes in the
 * real runtime on the real machine. The calculator asks for no capabilities at
 * all, so the only thing plugin/plugins/calculator/test_calculator.c needs from
 * plugin/host/fakes/fakes.h is the reset call, and here there is nothing to
 * reset. It is a no-op rather than absent so the test source can be included
 * unmodified - a test that had to be edited to run on the device would stop
 * being the same test. */
static inline void fake_reset_all(void) { }
