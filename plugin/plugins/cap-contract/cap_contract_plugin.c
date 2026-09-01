/*
 * The capability contract, on the device.
 *
 * plugin/host/ stands in for every capability so that a plugin can be tested
 * in milliseconds on a developer's machine. That is only worth having if the
 * stand-ins refuse where the real capabilities refuse - a double that
 * truncated where cap_https_get returns ESP_ERR_INVALID_SIZE would make every
 * caller's overflow path pass on the host and fail on the panel, and the
 * harness would have become a machine for manufacturing false confidence.
 *
 * So the claim is executed rather than asserted. plugin/host/contract/
 * cap_contract.c is written against the capability headers and nothing else,
 * and it is compiled twice: into the harness, where it runs against the
 * doubles, and into this plugin, where it runs against the real thing. The
 * two runs printing the same verdicts is the evidence. Either run alone
 * proves only that something is consistent with itself.
 *
 * Compose it and ask:
 *
 *     python3 plugin/plugc.py build cap-contract --name contract
 *     espsim start && espsim send CONTRACT
 *
 * It is a diagnostic, not a product: it asks for every capability in the tree
 * and drags all of them into the image, which is exactly what a set that ships
 * must not do.
 */
/* @req PLG-21 */
/* @req PLG-20 */
#include <stdio.h>

#include "cap_contract.h"
#include "cap_control.h"
#include "plug.h"

static int s_checks;

static void report(bool ok, const char *cap, const char *what)
{
    s_checks++;
    /* Protocol, not diagnostics: the harness parses this, and a marker that
     * disappears when somebody turns the log level down is a marker nothing
     * can rely on. Same argument cap_tcp.c's @@LINK makes. */
    printf("@@CONTRACT {\"ok\":%s,\"cap\":\"%s\",\"what\":\"%s\"}\n",
           ok ? "true" : "false", cap, what);
}

static bool handle(const char *line)
{
    (void) line;
    s_checks = 0;
    int fails = cap_contract_run(report);
    /* `total` is what the host harness compares against. Two runs that agree
     * on the verdicts but not on the count are two different contracts. */
    printf("@@CONTRACTDONE {\"checks\":%d,\"failures\":%d,\"skipped\":%d,"
           "\"total\":%d}\n",
           s_checks, fails, cap_contract_skipped(),
           s_checks + cap_contract_skipped());
    fflush(stdout);
    return true;
}

static esp_err_t init(void)
{
    if (!cap_control_register("CONTRACT", handle)) {
        return ESP_ERR_INVALID_STATE;
    }
    printf("@@CONTRACTREADY {\"verb\":\"CONTRACT\"}\n");
    fflush(stdout);
    return ESP_OK;
}

/* No view. What this reports goes down the control channel, because what is
 * reading it is a harness rather than a person. */
const plug_api_t cap_contract_api = {
    .init = init,
};
