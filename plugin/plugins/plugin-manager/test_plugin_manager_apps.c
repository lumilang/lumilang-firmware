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

static char s_apps[6000];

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

static void scarf_only(void)
{
    char one[400];
    entry(one, sizeof one, "scarf-hare", "[\"esp32p4\",\"esp32s3\",\"esp32s3-4mb-quad\"]", "apps/scarf-hare.json", SHA);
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
    hp_emit("get.scarf-hare");
    hp_settle(5000);
    hp_tick();
}

static void a_listed_app_installs_with_what_the_store_declared(void)
{
    open_with(scarf_only);
    hp_eq_int(fake_https_call_count(), 2, "device.json and apps.json are the only two requests");
    hp_eq_str(fake_https_url_at(1), "https://store.example/apps.json", "apps.json sits beside device.json");
    hp_check(shows("\"id\":\"pm_get_scarf-hare\""), "the app has an Install button");
    hp_check(shows("0.1.0 15 kB"), "and says its version and size");
    hp_check(shows("Home screen"), "the sets are still listed");

    hp_emit("get.scarf-hare");
    hp_eq_int(hp_tasks_pending(), 1, "a tap starts the install on the worker");
    hp_check(shows("installing 0%") && !shows("pm_get_scarf-hare"), "the row says it is installing and offers nothing meanwhile");
    fake_plugins_request_state("arriving", 5000, 10000);     /* never asked: the double has no request to move */
    hp_settle(5000);
    hp_tick();
    hp_eq_int(fake_plugins_install_count(), 1, "the installer was called once");
    hp_eq_str(fake_plugins_last_install(), "scarf-hare", "for that app");
    hp_eq_str(fake_plugins_last_install_url(), "https://store.example/apps/scarf-hare.json", "from a url inside the origin");
    hp_eq_str(fake_plugins_last_install_sha256(), SHA, "with the store's sha256");
    hp_eq_int((int) fake_plugins_last_install_bytes(), 15836, "and its byte count");
    hp_eq_str(fake_plugins_last_install_caps(), "python", "and the capability names, not their versions");
    note_has("installed scarf-hare", "the panel says it is installed");
    hp_check(shows("\"id\":\"pm_del_scarf-hare\"") && shows("\"text\":\"installed\""), "and the row offers Remove");
    hp_eq_int(fake_https_call_count(), 3, "the tap asked the store again for the entry it installs");
}

static void progress_is_the_installers_written_share(void)
{
    open_with(scarf_only);
    hp_emit("get.scarf-hare");
    cap_plugins_request("scarf-hare", NULL, 0);                    /* the double's only way to hold a request */
    fake_plugins_request_state("arriving", 5000, 10000);
    hp_tick();
    hp_check(shows("installing 50%"), "bytes written over bytes declared are drawn as a percentage");
    hp_settle(5000);
}

static void a_file_that_differs_from_apps_json_installs_nothing(void)
{
    open_with(scarf_only);
    fake_plugins_serve(15836, OTHER_SHA);
    tap_install();
    note_has("sha256", "a hash mismatch is refused in words");
    hp_check(shows("pm_get_scarf-hare") && !shows("pm_del_scarf-hare"), "and nothing is installed");

    fake_plugins_serve(15000, SHA);
    tap_install();
    note_has("shorter", "a file of other length is refused too");
}

static void other_panels_apps_are_not_offered(void)
{
    char both[900], one[400];
    entry(one, sizeof one, "pocket", "[\"esp32c3\",\"esp32p4\"]", "apps/pocket.json", SHA);
    entry(both, sizeof both, "scarf-hare", "[\"esp32s3-4mb\"]", "apps/scarf-hare.json", SHA);
    snprintf(s_apps, sizeof s_apps, "{\"apps\":[%s,%s]}", one, both);
    open_with(scarf_only);
    fake_https_reply("apps.json", s_apps);
    reload();
    hp_check(!shows("pm_get_pocket"), "an app for another chip is not listed");
    hp_check(shows("pm_get_scarf-hare"), "a class of this chip is");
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
    open_with(scarf_only);
    apps_of(needy);
    reload();
    hp_check(!shows("pm_get_camera-app"), "an app needing an unannounced capability is not offered");
}

/* A network-granted row as mkstore writes it, beside Scarf Hare, with what else it requires. @req PLG-124 @req PLG-191 */
static const char *s_also = "";
static void scarf_and_sonos(void)
{
    char both[900], one[400], sonos[500];
    entry(one, sizeof one, "scarf-hare", "[\"esp32s3\"]", "apps/scarf-hare.json", SHA);
    entry(sonos, sizeof sonos, "sonos-app", "[\"esp32s3\"]", "apps/sonos-app.json", SHA);
    char *after = strstr(sonos, "\"python ^0.1.0\"") + strlen("\"python ^0.1.0\"");
    char tail[300];
    snprintf(tail, sizeof tail, "%s", after);
    snprintf(after, sizeof sonos - (size_t)(after - sonos), ",\"python-net ^0.1.0\"%s%s", s_also, tail);
    snprintf(both, sizeof both, "%s,%s", one, sonos);
    apps_of(both);
}

static void a_network_app_is_offered_only_where_python_network_is_announced(void)
{
    open_with(scarf_and_sonos);
    hp_check(shows("pm_get_scarf-hare") && !shows("pm_get_sonos-app"), "a panel announcing python alone offers Scarf Hare, not Sonos");
    fake_plugins_announce("python,python-net");
    reload();
    hp_check(shows("pm_get_scarf-hare") && shows("pm_get_sonos-app"), "announcing python-net offers both");
    const char *reach = strstr(hp_doc(), "home network and internet");
    hp_check(reach && reach > strstr(hp_doc(), "\"text\":\"sonos-app\"") && !strstr(reach + 1, "home network and internet"),
             "and only the app that asks for the network says before Install what it may reach");
}

static void an_async_app_is_offered_only_where_python_async_is_announced(void)
{
    s_also = ",\"python-async ^0.1.0\"";
    open_with(scarf_and_sonos);
    fake_plugins_announce("python,python-net");
    reload();
    hp_check(shows("pm_get_scarf-hare") && !shows("pm_get_sonos-app"), "a panel without python-async does not offer an app that needs it");
    fake_plugins_announce("python,python-net,python-async");
    reload();
    hp_check(shows("pm_get_sonos-app") && strstr(hp_doc(), "home network and internet"), "one that announces it does, and says what the app may reach");
    s_also = "";
}

static void a_store_that_changed_after_the_list_is_checked_again(void)
{
    open_with(scarf_only);
    char moved[400];
    entry(moved, sizeof moved, "scarf-hare", "[\"esp32c3\"]", "apps/scarf-hare.json", SHA);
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
        entry(one, sizeof one, "scarf-hare", "[\"esp32s3\"]", bad[index], SHA);
        apps_of(one);
        open_with(scarf_only);
        apps_of(one);
        reload();
        hp_check(!shows("pm_get_scarf-hare"), "a url that leaves the origin is not offered (%s)", bad[index]);
    }
}

/* `count` entries for this chip, app0 to app<count - 1>, appended to s_apps' entry list `list`. */
static void runnable(char *list, size_t room, int count)
{
    for (int index = 0; index < count; index++) {
        char id[16], one[400];
        snprintf(id, sizeof id, "app%d", index);
        entry(one, sizeof one, id, "[\"esp32s3\"]", "apps/x.json", SHA);
        snprintf(list + strlen(list), room - strlen(list), "%s%s", list[0] ? "," : "", one);
    }
}

/* Twelve rows, five this panel runs: three for another chip, two needing a camera, one leaving the store, one without a sha256. */
static void twelve_rows_five_runnable(void)
{
    char list[5600] = "", one[400];
    runnable(list, sizeof list, 5);
    const char *foreign[][3] = {
        { "c3a", "[\"esp32c3\"]", "apps/c3a.json" }, { "c3b", "[\"esp32c3\"]", "apps/c3b.json" },
        { "p4", "[\"esp32p4\"]", "apps/p4.json" }, { "camera1", "[\"esp32s3\"]", "apps/camera1.json" },
        { "camera2", "[\"esp32s3\"]", "apps/camera2.json" }, { "outside", "[\"esp32s3\"]", "/outside.json" },
    };
    for (size_t index = 0; index < sizeof foreign / sizeof foreign[0]; index++) {
        entry(one, sizeof one, foreign[index][0], foreign[index][1], foreign[index][2], SHA);
        char *requires = strstr(one, "\"python ^0.1.0\"");
        if (!strncmp(foreign[index][0], "camera", 6)) {
            memcpy(requires, "\"camera ^1.0\"  ", 15);
        }
        snprintf(list + strlen(list), sizeof list - strlen(list), ",%s", one);
    }
    entry(one, sizeof one, "nosha", "[\"esp32s3\"]", "apps/nosha.json", "");
    snprintf(list + strlen(list), sizeof list - strlen(list), ",%s", one);
    apps_of(list);
}

static int listed_count(void)
{
    int count = 0;
    for (const char *at = hp_doc(); (at = strstr(at, "\"id\":\"pm_get_")) != NULL; at++) {
        count++;
    }
    return count;
}

static void only_the_rows_this_panel_runs_are_kept(void)
{
    open_with(twelve_rows_five_runnable);
    hp_eq_int(listed_count(), 5, "five of the twelve rows are listed");
    hp_check(shows("pm_get_app0") && shows("pm_get_app4"), "the five this panel runs");
    hp_check(!shows("pm_get_c3a") && !shows("pm_get_camera1") && !shows("pm_get_outside") && !shows("pm_get_nosha"),
             "and none of the seven it does not");
    hp_check(!shows("more apps than"), "with no note: every runnable row is shown");
    hp_check(shows("Home screen"), "and the sets beside them");
}

static void a_row_split_across_fetch_chunks_reads_the_same(void)
{
    size_t sizes[] = { 1, 7, 61 };
    for (size_t index = 0; index < sizeof sizes / sizeof sizes[0]; index++) {
        open_with(twelve_rows_five_runnable);
        fake_https_stream_chunk_size(sizes[index]);
        reload();
        hp_check(listed_count() == 5, "apps.json in %u-byte pieces lists the same five rows (%d)", (unsigned) sizes[index], listed_count());
        hp_emit("get.app2");
        hp_settle(5000);
        hp_tick();
        hp_eq_str(fake_plugins_last_install(), "app2", "and a tap finds its row in the pieces");
    }
}

static void more_runnable_rows_than_room_are_counted(void)
{
    static char list[5600];
    list[0] = '\0';
    runnable(list, sizeof list, 11);
    open_with(scarf_only);
    apps_of(list);
    reload();
    hp_eq_int(listed_count(), (int) CAP_PLUGINS_MAX, "a row each up to what PluginFS can hold");
    hp_check(shows("3 more apps than this panel shows"), "and the rest are counted, not dropped in silence");
}

static void a_malformed_list_is_refused_by_name(void)
{
    char one[400], list[1200];
    entry(one, sizeof one, "scarf-hare", "[\"esp32s3\"]", "apps/scarf-hare.json", SHA);
    const char *member_first = "{\"kind\":\"python\",\"id\":\"late\"}";
    char twice[500];
    snprintf(twice, sizeof twice, "%.*s,\"url\":\"apps/y.json\"}", (int) strlen(one) - 1, one);
    const char *cases[][2] = {
        { "cut short", "{\"apps\":[%s" }, { "a trailing comma", "{\"apps\":[%s,]}" },
        { "a member before its id", NULL }, { "a member twice in one row", NULL },
    };
    for (size_t index = 0; index < sizeof cases / sizeof cases[0]; index++) {
        if (index == 2) {
            snprintf(list, sizeof list, "{\"apps\":[%s,%s]}", one, member_first);
        } else if (index == 3) {
            snprintf(list, sizeof list, "{\"apps\":[%s]}", twice);
        } else {
            snprintf(list, sizeof list, cases[index][1], one);
        }
        open_with(scarf_only);
        fake_https_reply("apps.json", list);
        reload();
        hp_check(shows("the store's app list did not parse"), "a list %s is refused, naming the list", cases[index][0]);
        hp_check(!shows("pm_get_scarf-hare"), "and the row read before the fault is not offered (%s)", cases[index][0]);
        hp_check(shows("Home screen"), "and the sets are unharmed (%s)", cases[index][0]);
    }
}

static void a_list_cut_off_part_way_keeps_no_row(void)
{
    char list[900] = "";
    runnable(list, sizeof list, 2);
    open_with(scarf_only);
    apps_of(list);
    fake_https_truncate_after(strlen(s_apps) - 3);
    reload();
    hp_check(shows("the store did not answer"), "a body that stops part way is a failed fetch");
    hp_check(!shows("pm_get_app0"), "and the whole rows read before it are not offered");
}

static void a_panel_that_cannot_run_python_asks_nothing_more(void)
{
    open_with(scarf_only);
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
    open_with(scarf_only);
    tap_install();
    hp_emit("del.other");
    hp_eq_int(fake_plugins_remove_count(), 0, "a row that is not in the list removes nothing");
    hp_emit("del.scarf-hare");
    hp_eq_int(fake_plugins_remove_count(), 1, "Remove reaches the board");
    hp_eq_str(fake_plugins_last_remove(), "scarf-hare", "for that app");
    note_has("removed scarf-hare", "and says so");
    hp_check(shows("pm_get_scarf-hare"), "the row offers Install again");
}

static void one_install_at_a_time(void)
{
    open_with(scarf_only);
    hp_emit("get.scarf-hare");
    hp_emit("get.scarf-hare");
    hp_eq_int(hp_tasks_pending(), 1, "a second tap starts no second install");
    hp_settle(5000);
    hp_tick();
    hp_eq_int(fake_plugins_install_count(), 1, "and the installer ran once");
}

static void no_apps(void) { apps_of(""); }

static void a_list_left_while_it_loads_is_asked_for_again(void)
{
    if (!plug_find("launcher")) {
        hp_skip("the set has no launcher to leave for: run with --with launcher");
        return;
    }
    open_with(no_apps);
    scarf_only();
    hp_emit("reload");
    hp_tick();
    hp_home();
    hp_settle(5000);        /* the store answers a screen that is gone */
    hp_open("plugin-manager");
    for (int pass = 0; pass < 3; pass++) {
        hp_tick();
        hp_settle(5000);
    }
    hp_tick();
    hp_check(shows("pm_get_scarf-hare"), "a screen left while the store answered lists its apps when it is opened again");
}

/* Scarf Hare with its former file and, beside it, its bundle (PLG-126). */
static void scarf_with_bundle(void)
{
    snprintf(s_apps, sizeof s_apps,
             "{\"apps\":[{\"id\":\"scarf-hare\",\"kind\":\"python\",\"version\":\"0.1.0\",\"requires\":[\"python ^0.1.0\"],"
             "\"url\":\"apps/scarf-hare.json\",\"bytes\":15836,\"sha256\":\"%s\",\"targets\":[\"esp32s3\"],"
             "\"bundle\":{\"url\":\"apps/scarf-hare.fbnd\",\"bytes\":3568,\"sha256\":\"%s\"}}]}", SHA, OTHER_SHA);
    fake_https_reply("apps.json", s_apps);
}

/* A panel announcing `bundle` installs the bundle; one that does not installs the former file. @req PLG-126 */
static void a_panel_that_opens_bundles_installs_the_bundle(void)
{
    open_with(scarf_with_bundle);
    tap_install();
    hp_eq_str(fake_plugins_last_install_url(), "https://store.example/apps/scarf-hare.json", "without `bundle`, the former file");
    hp_eq_int((int) fake_plugins_last_install_bytes(), 15836, "with its byte count");

    open_with(scarf_with_bundle);
    fake_plugins_announce("python,bundle");
    fake_plugins_serve(3568, OTHER_SHA);
    reload();
    tap_install();
    hp_eq_str(fake_plugins_last_install_url(), "https://store.example/apps/scarf-hare.fbnd", "with `bundle`, the bundle");
    hp_eq_int((int) fake_plugins_last_install_bytes(), 3568, "with the bundle's byte count");
    hp_eq_str(fake_plugins_last_install_sha256(), OTHER_SHA, "and the bundle's sha256");
}

int main(void)
{
    hp_boot();
    a_listed_app_installs_with_what_the_store_declared();
    progress_is_the_installers_written_share();
    a_file_that_differs_from_apps_json_installs_nothing();
    other_panels_apps_are_not_offered();
    an_app_needing_what_the_panel_lacks_is_not_offered();
    a_network_app_is_offered_only_where_python_network_is_announced();
    an_async_app_is_offered_only_where_python_async_is_announced();
    a_store_that_changed_after_the_list_is_checked_again();
    an_address_outside_the_store_is_not_offered();
    only_the_rows_this_panel_runs_are_kept();
    a_row_split_across_fetch_chunks_reads_the_same();
    more_runnable_rows_than_room_are_counted();
    a_malformed_list_is_refused_by_name();
    a_list_cut_off_part_way_keeps_no_row();
    a_panel_that_cannot_run_python_asks_nothing_more();
    a_store_app_is_removed_by_a_tap();
    one_install_at_a_time();
    a_list_left_while_it_loads_is_asked_for_again();
    a_panel_that_opens_bundles_installs_the_bundle();
    return hp_done("plugin-manager apps");
}
