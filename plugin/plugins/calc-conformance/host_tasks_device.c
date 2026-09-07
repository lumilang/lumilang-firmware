/* @req PLG-12
 *
 * The other thing plugin/host/core/host_plug.c needs that only the host
 * harness has, alongside host_clock.c's clock: a body for the five
 * host_task_* functions plugin/host/shim/freertos/task.h declares for tier
 * 1 (host_task_pump/pending/refuse, plus host_tasks.c's own
 * host_task_created/host_task_stack_bytes). On the host these drive a
 * cooperative scheduler a test pumps one turn at a time; that scheduler
 * (plugin/host/core/host_tasks.c) is not linked into this plugin at all.
 *
 * Stubbed rather than left undefined, because the real calculator (native
 * and module) starts no async work - PLG-12's own note: "calculator has no
 * capabilities at all - pure logic" - so plugin/plugins/calculator/
 * test_calculator.c never calls hp_pump()/hp_settle()/hp_tasks_pending()/
 * hp_refuse_next_task(). They exist in host_plug.c only because its API is
 * generic across every plugin it can drive, not just this one. A future
 * device-side conformance run of a plugin that *does* start async work
 * would need a real implementation, not this one - flagged, not solved,
 * here.
 */
#include <stdint.h>

int host_task_pump(void) { return 0; }
int host_task_pending(void) { return 0; }
void host_task_refuse(int n) { (void) n; }
int host_task_created(void) { return 0; }
uint64_t host_task_stack_bytes(void) { return 0; }
