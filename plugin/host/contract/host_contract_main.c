/* @req PLG-21
 *
 * The contract, run against the doubles.
 *
 *     python3 plugin/host/harness.py contract
 *
 * The same file also goes into a firmware and runs against the real
 * capabilities (plugin/plugins/cap-contract). Both runs printing the same
 * verdicts is the evidence that the doubles refuse where the capabilities
 * refuse; either run alone proves only that something is self-consistent.
 */
#include <stdio.h>
#include <string.h>

#include "cap_contract.h"
#include "fakes.h"

static int s_checks;
static bool s_verbose;

static void report(bool ok, const char *cap, const char *what)
{
    s_checks++;
    if (!ok) {
        printf("  FAIL  [%s] %s\n", cap, what);
    } else if (s_verbose) {
        printf("  ok    [%s] %s\n", cap, what);
    }
}

int main(int argc, char **argv)
{
    s_verbose = argc > 1 && !strcmp(argv[1], "-v");
    fake_reset_all();
    /* The doubles start refusing, and the contract is mostly about refusals,
     * so almost nothing needs arranging. What does is arranged in the case
     * that needs it. */
    /* The harness's own model first. If a task is not what this thinks it is,
     * every verdict below is about something else. */
    extern int host_selftest_run(cap_contract_report_t report);
    int self_checks_before = s_checks;
    int fails = host_selftest_run(report);
    printf("harness task model: %d checks, %d failures\n",
           s_checks - self_checks_before, fails);

    s_checks = 0;
    fails += cap_contract_run(report);
    /* The total is the number to compare across the two runs. The device
     * executes fewer cases and skips the rest, and checks + skipped has to
     * come to the same number on both sides - otherwise one of them is
     * quietly running a different contract, which is the failure this whole
     * arrangement exists to make impossible. */
    printf("capability contract (host doubles): %d checks, %d failures, "
           "%d skipped, %d cases in total\n",
           s_checks, fails, cap_contract_skipped(),
           s_checks + cap_contract_skipped());
    return fails ? 1 : 0;
}
