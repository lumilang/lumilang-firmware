/* @req PLG-47
 *
 * plug_requires.c asked directly, on the host tier, with no MQTT wire
 * protocol and no real esp_partition storage anywhere in sight - the same
 * reason panel/test/test_pluginfs.c tests pluginfs.c's own allocator
 * against a mock block device (panel/test/pluginfs_mock.c) instead of only
 * through panel_plug_mqtt.c's real receiver. This is the "does this
 * begin's requires resolve against the running set" decision on its own:
 * present in a fake "running image" (an injected predicate, not a real
 * composed plug_entry_t table), already installed in a mock-backed
 * PluginFS, or part of the very same push's own primary id / "set"
 * siblings.
 *
 *     python3 panel/test/test_plug_requires.py       (finds cc, builds, runs)
 */
#include <stdio.h>
#include <string.h>

#include "plug_requires.h"
#include "pluginfs_mock.h"

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond)                                                                 \
    do {                                                                            \
        g_checks++;                                                                 \
        if (!(cond)) {                                                              \
            g_failures++;                                                          \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
        }                                                                            \
    } while (0)

/* A tiny fake "running image's linked set" - deliberately not a real
 * composed plug_entry_t table (nothing here needs plug.h at all), proving
 * plug_requires.c really takes this as data rather than reaching for a
 * global. */
static const char *g_fake_image_ids[] = { "calculator", "launcher" };

static bool fake_in_image(const char *plugin_id)
{
    for (size_t i = 0; i < sizeof(g_fake_image_ids) / sizeof(g_fake_image_ids[0]); i++) {
        if (!strcmp(plugin_id, g_fake_image_ids[i])) {
            return true;
        }
    }
    return false;
}

static bool refuse_everyone(const char *plugin_id)
{
    (void) plugin_id;
    return false;
}

#define TEST_TOTAL_BLOCKS 20u

static void fresh(pluginfs_mock_t *m, pluginfs_t *fs) {
    pluginfs_mock_init(m, TEST_TOTAL_BLOCKS);
    pluginfs_mock_backend(m);
    pluginfs_format(&m->backend, TEST_TOTAL_BLOCKS);
    pluginfs_mount(fs, &m->backend, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT, &pluginfs_mock_digest);
}

static void test_satisfied_by_running_image(void)
{
    pluginfs_mock_t m;
    pluginfs_t fs;
    fresh(&m, &fs);
    char none[1][PLUGINFS_PLUGIN_ID_LEN];
    CHECK(plug_requires_satisfied(&fs, fake_in_image, "calculator", "pusher", none, 0));
    CHECK(!plug_requires_satisfied(&fs, fake_in_image, "not-anywhere", "pusher", none, 0));
    pluginfs_mock_free(&m);
}

static void test_satisfied_by_already_installed(void)
{
    pluginfs_mock_t m;
    pluginfs_t fs;
    fresh(&m, &fs);
    uint8_t one[1] = { 9 };
    pluginfs_write_handle_t *h = NULL;
    CHECK(pluginfs_write_begin(&fs, "dep-lib", "dep-lib.wasm", 1, "1", NULL, NULL, NULL, &h) == PLUGINFS_OK);
    CHECK(pluginfs_write_chunk(&fs, h, one, 1) == PLUGINFS_OK);
    CHECK(pluginfs_write_end(&fs, h) == PLUGINFS_OK);

    char none[1][PLUGINFS_PLUGIN_ID_LEN];
    CHECK(plug_requires_satisfied(&fs, refuse_everyone, "dep-lib", "pusher", none, 0));
    /* A merely-reserved (dirty, not yet occupied) entry does not satisfy a
     * requires check - only a settled install does. */
    pluginfs_set_member_t members[1] = { { "reserved-only", "r.wasm", 1, "1", NULL } };
    CHECK(pluginfs_write_begin_set(&fs, members, 1, NULL, NULL) == PLUGINFS_OK);
    CHECK(!plug_requires_satisfied(&fs, refuse_everyone, "reserved-only", "pusher", none, 0));
    pluginfs_mock_free(&m);
}

static void test_satisfied_by_self_or_set_sibling(void)
{
    char set_ids[2][PLUGINFS_PLUGIN_ID_LEN];
    snprintf(set_ids[0], sizeof(set_ids[0]), "sibling-a");
    snprintf(set_ids[1], sizeof(set_ids[1]), "sibling-b");

    /* No fs at all (NULL) and an in_image predicate that refuses everyone -
     * satisfied purely by being the primary id or a sibling in the same
     * push, exactly PLG-47's "resolving requires can mean installing more
     * than one plugin as a unit". */
    CHECK(plug_requires_satisfied(NULL, refuse_everyone, "pusher", "pusher", set_ids, 2));
    CHECK(plug_requires_satisfied(NULL, refuse_everyone, "sibling-a", "pusher", set_ids, 2));
    CHECK(plug_requires_satisfied(NULL, refuse_everyone, "sibling-b", "pusher", set_ids, 2));
    CHECK(!plug_requires_satisfied(NULL, refuse_everyone, "sibling-c", "pusher", set_ids, 2));
}

static void test_first_unsatisfied_names_the_right_one(void)
{
    char reqs[3][PLUGINFS_PLUGIN_ID_LEN];
    snprintf(reqs[0], sizeof(reqs[0]), "calculator");   /* satisfied - in the fake image */
    snprintf(reqs[1], sizeof(reqs[1]), "nowhere");      /* unsatisfied - the one that should be named */
    snprintf(reqs[2], sizeof(reqs[2]), "launcher");     /* would also be satisfied, never reached */
    char none[1][PLUGINFS_PLUGIN_ID_LEN];

    int idx = plug_requires_first_unsatisfied(NULL, fake_in_image, reqs, 3, "pusher", none, 0);
    CHECK(idx == 1);
}

static void test_no_requires_is_trivially_satisfied(void)
{
    char none_r[1][PLUGINFS_PLUGIN_ID_LEN];
    char none_s[1][PLUGINFS_PLUGIN_ID_LEN];
    int idx = plug_requires_first_unsatisfied(NULL, refuse_everyone, none_r, 0, "pusher", none_s, 0);
    CHECK(idx == -1);
}

int main(void)
{
    test_satisfied_by_running_image();
    test_satisfied_by_already_installed();
    test_satisfied_by_self_or_set_sibling();
    test_first_unsatisfied_names_the_right_one();
    test_no_requires_is_trivially_satisfied();

    printf("plug_requires: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
