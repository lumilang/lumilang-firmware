/* @req PLG-107
 * @req PLG-79
 *
 * The store's Python apps on the panel: apps.json read beside device.json, an Install tap that fetches the app
 * and hands its bytes and sha256 to the installer, Remove, and every refusal the screen owns.
 *
 *     python3 plugin/host/harness.py test plugin-manager
 *
 * The installer is the capability's double (fake_cap_plugins.c), which compares what apps.json declared with the
 * file the store really holds; the real hash check is panel/test/test_plug_install.py. plugin/test/redcheck_store_install.py
 * removes each guard of plugin_manager.c and requires this file to go red.
 */
/* host-def: -DPM_HOST_CHIP=esp32s3 */
#include <stdio.h>
#include <string.h>

#include "cap_plugins.h"
#include "fakes.h"
#include "hostplug.h"

#define SHA "bd8748b401294cc82fd871f87623a58c6900b778f44bb973c9e148f8efb18c64"
#define OTHER_SHA "0000000000000000000000000000000000000000000000000000000000000000"

static const char CATALOGUE[] =
    "{\"sets\":[{\"id\":\"home\",\"title\":\"Home screen\",\"state\":\"published\"}]}";

static char s_apps[2400];

/* One apps.json entry as the store writes it. */
static void entry(char *out, size_t room, const char *id, const char *targets, const char *url, const char *sha)
{
    snprintf(out, room,
             "{\"id\":\"%s\",\"kind\":\"python\",\"version\":\"0.1.0\",\"requires\":[\"python ^0.1.0\"],"
             "\"url\":\"%s\",\"bytes\":15836,\"sha256\":\"%s\",\"targets\":%s}", id, url, sha, targets);
}

static void apps_of(const char *entries)
{
    snprintf(s_apps, sizeof s_apps, "{\"apps\":[%s]}", entries);
    fake_https_reply("apps.json", s_apps);
}

static void flappy_only(void)
{
    char one[400];
    entry(one, sizeof one, "flappy", "[\"esp32p4\",\"esp32s3\",\"esp32s3-4mb-quad\"]", "apps/flappy.json", SHA);
    apps_of(one);
}

/* Ask the store again and let both fetches land. */
static void reload(void)
{
    hp_emit("reload");
    hp_tick();
    hp_tick();
    hp_settle(5000);
    hp_tick();
}

/* A panel that can install, a store with these apps, the screen opened and its fetches finished. */
static void open_with(void (*apps)(void))
{
    hp_settle(5000);        /* the previous case can leave a job in flight, and its answer untaken */
    hp_tick();
    fake_reset_all();
    fake_store_provide_defaults();
    fake_store_set_origin("https://store.example/");
    fake_plugins_provide_defaults();
    fake_plugins_announce("python");
    fake_plugins_serve(15836, SHA);
    fake_https_reply("device.json", CATALOGUE);
    apps();
    hp_open("plugin-manager");
    reload();
}

static bool shows(const char *needle) { return strstr(hp_doc(), needle) != NULL; }

static void note_has(const char *needle, const char *what)
{
    const char *note = hp_state_str("note");
    hp_check(note && strstr(note, needle), "%s (the panel said: %s)", what, note ? note : "(nothing)");
}

static void tap_install(void)
{
    hp_emit("get.flappy");
    hp_settle(5000);
    hp_tick();
}

static void a_listed_app_installs_with_what_the_store_declared(void)
{
    open_with(flappy_only);
    hp_eq_int(fake_https_call_count(), 2, "device.json and apps.json are the only two requests");
    hp_eq_str(fake_https_url_at(1), "https://store.example/apps.json", "apps.json sits beside device.json");
    hp_check(shows("\"id\":\"pm_get_flappy\""), "the app has an Install button");
    hp_check(shows("0.1.0 15 kB"), "and says its version and size");
    hp_check(shows("Home screen"), "the sets are still listed");

    hp_emit("get.flappy");
    hp_eq_int(hp_tasks_pending(), 1, "a tap starts the install on the worker");
    hp_check(shows("installing 0%") && !shows("pm_get_flappy"), "the row says it is installing and offers nothing meanwhile");
    fake_plugins_request_state("arriving", 5000, 10000);     /* never asked: the double has no request to move */
    hp_settle(5000);
    hp_tick();
    hp_eq_int(fake_plugins_install_count(), 1, "the installer was called once");
    hp_eq_str(fake_plugins_last_install(), "flappy", "for that app");
    hp_eq_str(fake_plugins_last_install_url(), "https://store.example/apps/flappy.json", "from a url inside the origin");
    hp_eq_str(fake_plugins_last_install_sha256(), SHA, "with the store's sha256");
    hp_eq_int((int) fake_plugins_last_install_bytes(), 15836, "and its byte count");
    hp_eq_str(fake_plugins_last_install_caps(), "python", "and the capability names, not their versions");
    note_has("installed flappy", "the panel says it is installed");
    hp_check(shows("\"id\":\"pm_del_flappy\"") && shows("\"text\":\"installed\""), "and the row offers Remove");
    hp_eq_int(fake_https_call_count(), 3, "the tap asked the store again for the entry it installs");
}

static void progress_is_the_installers_written_share(void)
{
    open_with(flappy_only);
    hp_emit("get.flappy");
    cap_plugins_request("flappy", NULL, 0);                    /* the double's only way to hold a request */
    fake_plugins_request_state("arriving", 5000, 10000);
    hp_tick();
    hp_check(shows("installing 50%"), "bytes written over bytes declared are drawn as a percentage");
    hp_settle(5000);
}

static void a_file_that_differs_from_apps_json_installs_nothing(void)
{
    open_with(flappy_only);
    fake_plugins_serve(15836, OTHER_SHA);
    tap_install();
    note_has("sha256", "a hash mismatch is refused in words");
    hp_check(shows("pm_get_flappy") && !shows("pm_del_flappy"), "and nothing is installed");

    fake_plugins_serve(15000, SHA);
    tap_install();
    note_has("shorter", "a file of other length is refused too");
}

static void other_panels_apps_are_not_offered(void)
{
    char both[900], one[400];
    entry(one, sizeof one, "pocket", "[\"esp32c3\",\"esp32p4\"]", "apps/pocket.json", SHA);
    entry(both, sizeof both, "flappy", "[\"esp32s3-4mb\"]", "apps/flappy.json", SHA);
    snprintf(s_apps, sizeof s_apps, "{\"apps\":[%s,%s]}", one, both);
    open_with(flappy_only);
    fake_https_reply("apps.json", s_apps);
    reload();
    hp_check(!shows("pm_get_pocket"), "an app for another chip is not listed");
    hp_check(shows("pm_get_flappy"), "a class of this chip is");
    hp_emit("get.pocket");
    hp_eq_int(hp_tasks_pending(), 0, "a tap on the unlisted app starts nothing");
}

static void an_app_needing_what_the_panel_lacks_is_not_offered(void)
{
    char needy[500], one[400];
    entry(one, sizeof one, "camera-app", "[\"esp32s3\"]", "apps/camera-app.json", SHA);
    char *requires = strstr(one, "\"python ^0.1.0\"");
    memcpy(requires, "\"camera ^1.0\"  ", 15);              /* same length: the entry's own requires, one that is not announced */
    snprintf(needy, sizeof needy, "%s", one);
    apps_of(needy);
    open_with(flappy_only);
    apps_of(needy);
    reload();
    hp_check(!shows("pm_get_camera-app"), "an app needing an unannounced capability is not offered");
}

static void a_store_that_changed_after_the_list_is_checked_again(void)
{
    open_with(flappy_only);
    char moved[400];
    entry(moved, sizeof moved, "flappy", "[\"esp32c3\"]", "apps/flappy.json", SHA);
    apps_of(moved);
    tap_install();
    note_has("not built for this chip", "the tap re-checks the target");
    hp_eq_int(fake_plugins_install_count(), 0, "and the installer is not called");
}

static void an_address_outside_the_store_is_not_offered(void)
{
    const char *bad[] = { "https://evil.example/x.json", "/x.json", "apps/../../x.json", "//evil.example/x.json" };
    for (size_t index = 0; index < sizeof bad / sizeof bad[0]; index++) {
        char one[400];
        entry(one, sizeof one, "flappy", "[\"esp32s3\"]", bad[index], SHA);
        apps_of(one);
        open_with(flappy_only);
        apps_of(one);
        reload();
        hp_check(!shows("pm_get_flappy"), "a url that leaves the origin is not offered (%s)", bad[index]);
    }
}

static void a_list_over_the_bounds_is_refused_whole(void)
{
    char five[2000] = "", one[400];
    for (int count = 0; count < 5; count++) {
        char id[16];
        snprintf(id, sizeof id, "app%d", count);
        entry(one, sizeof one, id, "[\"esp32s3\"]", "apps/x.json", SHA);
        snprintf(five + strlen(five), sizeof five - strlen(five), "%s%s", count ? "," : "", one);
    }
    open_with(flappy_only);
    apps_of(five);
    reload();
    hp_check(!shows("pm_get_app0") && shows("more apps than this panel shows"), "five entries are refused, not cut to four");
    hp_check(shows("Home screen"), "and the sets are unharmed");

    fake_https_reply_of_size("apps.json", 2048);
    reload();
    hp_check(shows("over the 2048 bytes"), "a list of 2048 bytes or more is refused with the bound named");
    hp_check(shows("Home screen"), "and the sets are unharmed");
}

static void a_panel_that_cannot_run_python_asks_nothing_more(void)
{
    open_with(flappy_only);
    int before = fake_https_call_count();
    fake_plugins_announce("");
    reload();
    hp_check(!shows("store apps") && !shows("pm_get_"), "no store section on a panel without python");
    hp_eq_int(fake_https_call_count() - before, 1, "and apps.json is not asked for (device.json only)");

    fake_plugins_reset();
    before = fake_https_call_count();
    reload();
    hp_eq_int(fake_https_call_count() - before, 1, "an image with no installer fetches device.json only");
}

static void a_store_app_is_removed_by_a_tap(void)
{
    open_with(flappy_only);
    tap_install();
    hp_emit("del.other");
    hp_eq_int(fake_plugins_remove_count(), 0, "a row that is not in the list removes nothing");
    hp_emit("del.flappy");
    hp_eq_int(fake_plugins_remove_count(), 1, "Remove reaches the board");
    hp_eq_str(fake_plugins_last_remove(), "flappy", "for that app");
    note_has("removed flappy", "and says so");
    hp_check(shows("pm_get_flappy"), "the row offers Install again");
}

static void one_install_at_a_time(void)
{
    open_with(flappy_only);
    hp_emit("get.flappy");
    hp_emit("get.flappy");
    hp_eq_int(hp_tasks_pending(), 1, "a second tap starts no second install");
    hp_settle(5000);
    hp_tick();
    hp_eq_int(fake_plugins_install_count(), 1, "and the installer ran once");
}

int main(void)
{
    hp_boot();
    a_listed_app_installs_with_what_the_store_declared();
    progress_is_the_installers_written_share();
    a_file_that_differs_from_apps_json_installs_nothing();
    other_panels_apps_are_not_offered();
    an_app_needing_what_the_panel_lacks_is_not_offered();
    a_store_that_changed_after_the_list_is_checked_again();
    an_address_outside_the_store_is_not_offered();
    a_list_over_the_bounds_is_refused_whole();
    a_panel_that_cannot_run_python_asks_nothing_more();
    a_store_app_is_removed_by_a_tap();
    one_install_at_a_time();
    return hp_done("plugin-manager apps");
}
