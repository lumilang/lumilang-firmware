/* @req PWR-2
 * No `rev` within three seconds of the link, or a rev nobody can read, fetches the screen all the same.
 */
#include "test_lumilang_remote_wake.h"

int main(void)
{
    s_known = true;
    start();
    wake(2000);
    hp_check(!screen_subscribed(), "two seconds without a rev is still waiting");
    wake(2000);
    hp_check(screen_subscribed(), "four seconds without one fetches the screen");
    hp_eq_int(s_skips, 0, "and skips nothing");
    return hp_done("lumilang-remote wake, no revision (plugin)");
}
