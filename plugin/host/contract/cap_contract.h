#pragma once
/* @req PLG-21
 *
 * The capability contract, as assertions that can be run against either
 * implementation.
 *
 * A test double is only worth having if it refuses where the real capability
 * refuses. That claim is easy to write down and easy to let rot, so it is a
 * program: this file's cases are written against the capability *headers*
 * only, with no knowledge of what is behind them, and they are compiled twice.
 * Once into the host harness, where they run against
 * plugin/host/fakes/. Once into a firmware, where they run against the real
 * capabilities on the device. Both runs have to agree.
 *
 * That is only possible because the interesting half of a capability's
 * behaviour is the half that does not depend on the environment. "A response
 * that does not fit is refused", "an unresolvable host yields NULL", "the
 * fifth argument is written before anything else can fail" - none of those
 * need a network to be true, which is exactly why they are the ones a double
 * can be held to.
 *
 * Cases that *do* need the environment are marked CONTRACT_HOST_ONLY and are
 * skipped on the device, with the count reported rather than hidden.
 */
#include <stdbool.h>

/* Called once per case. `ok` is the verdict, `cap` the capability's name and
 * `what` the property in words. */
typedef void (*cap_contract_report_t)(bool ok, const char *cap,
                                      const char *what);

/* Run every case that can run here. Returns the number that failed. */
int cap_contract_run(cap_contract_report_t report);

/* How many cases this build left out, because they need a world only the host
 * can arrange - programming a response of an exact size, or taking the store
 * back to having no application behind it. Reported rather than hidden: a
 * device run that silently checked half as much would be the most flattering
 * possible lie. */
int cap_contract_skipped(void);
