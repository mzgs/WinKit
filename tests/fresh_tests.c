#include "fresh_model.h"
#include "fresh_service.h"
#include "fresh_page.h"
#include "winkit_common.h"
#include <cui/cui.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        ++failures; \
    } \
} while (0)

static void test_profiles_and_runtimes(void) {
    for (int p = 0; p < FRESH_PROFILE_COUNT; ++p) {
        const fresh_profile_info *info = fresh_profile_meta((fresh_profile_id)p);
        CHECK(info != NULL);
        CHECK(info->id && info->id[0]);
        CHECK(info->title && info->title[0]);
        CHECK(info->description && info->description[0]);
        CHECK(info->icon && info->icon[0]);
    }
    CHECK(fresh_profile_meta(FRESH_PROFILE_COUNT) == NULL);

    size_t rt_count = fresh_runtime_count();
    CHECK(rt_count >= 5 && rt_count <= FRESH_MAX_RUNTIMES);
    CHECK(fresh_runtime_get(rt_count) == NULL);

    for (size_t i = 0; i < rt_count; ++i) {
        const fresh_runtime_entry *rt = fresh_runtime_get(i);
        CHECK(rt != NULL);
        CHECK(winget_is_valid_package_id(rt->id));
        CHECK(rt->name && rt->name[0]);
        CHECK(rt->description && rt->description[0]);
        CHECK(rt->source && strcmp(rt->source, "winget") == 0);
        CHECK(rt->icon && rt->icon[0]);
        CHECK(rt->homepage_url && rt->homepage_url[0]);
        for (size_t j = 0; j < i; ++j) {
            const fresh_runtime_entry *prev = fresh_runtime_get(j);
            CHECK(!winkit_str_eq_ci(rt->id, prev->id));
        }
    }

    CHECK(fresh_runtime_find_by_id("microsoft.vcredist.2015+.x64") == 0);
    CHECK(fresh_runtime_find_by_id("Microsoft.DirectX") >= 0);
    CHECK(fresh_runtime_find_by_id("Nonexistent.Runtime") == -1);
    CHECK(fresh_runtime_find_by_id("") == -1);
    CHECK(fresh_runtime_find_by_id(NULL) == -1);

    /* Verify profile defaults and profile round-trip detection */
    for (int p = 0; p < FRESH_PROFILE_COUNT; ++p) {
        fresh_plan plan;
        fresh_plan_init_default(&plan);
        fresh_plan_apply_profile(&plan, (fresh_profile_id)p);
        CHECK(plan.profile == (fresh_profile_id)p);
        CHECK(fresh_plan_detect_profile(&plan) == (fresh_profile_id)p);
        CHECK(plan.create_restore_point);
        CHECK(plan.remove_bloat);
        CHECK(plan.apply_tweaks);
        CHECK(plan.install_runtimes);
        CHECK(plan.install_apps);
        CHECK(fresh_plan_count_selected_runtimes(&plan) >= 1);
        CHECK(fresh_plan_count_selected_apps(&plan) >= 3);
        CHECK(fresh_plan_total_enabled_steps(&plan) == 5);
    }

    /* Gaming profile keeps Xbox apps enabled while removing Default + OEM bloat */
    fresh_plan gaming;
    fresh_plan_init_default(&gaming);
    fresh_plan_apply_profile(&gaming, FRESH_PROFILE_GAMING);
    CHECK((gaming.bloat_presets & BLOAT_PRESET_DEFAULT) != 0);
    CHECK((gaming.bloat_presets & BLOAT_PRESET_OEM) != 0);
    CHECK((gaming.bloat_presets & BLOAT_PRESET_XBOX) == 0);
    CHECK((gaming.tweak_presets & TWEAK_PRESET_GAMING) != 0);
    CHECK(fresh_app_in_profile("Valve.Steam", FRESH_PROFILE_GAMING));
    CHECK(fresh_app_in_profile("Discord.Discord", FRESH_PROFILE_GAMING));

    /* Minimal profile removes Default + OEM + Xbox bloat and enables Privacy + Minimal tweaks */
    fresh_plan minimal;
    fresh_plan_init_default(&minimal);
    fresh_plan_apply_profile(&minimal, FRESH_PROFILE_MINIMAL);
    CHECK((minimal.bloat_presets & BLOAT_PRESET_XBOX) != 0);
    CHECK((minimal.tweak_presets & TWEAK_PRESET_PRIVACY) != 0);
    CHECK((minimal.tweak_presets & TWEAK_PRESET_MINIMAL) != 0);

    /* Mutating a field transitions detection to CUSTOM */
    minimal.upgrade_existing_apps = true;
    CHECK(fresh_plan_detect_profile(&minimal) == FRESH_PROFILE_CUSTOM);
    CHECK(fresh_plan_total_enabled_steps(&minimal) == 6);

    /* Clearing all steps leaves 0 enabled steps and preserves silent_winget */
    minimal.silent_winget = false;
    fresh_plan_clear(&minimal);
    CHECK(fresh_plan_total_enabled_steps(&minimal) == 0);
    CHECK(fresh_plan_count_selected_runtimes(&minimal) == 0);
    CHECK(fresh_plan_count_selected_apps(&minimal) == 0);
    CHECK(!minimal.silent_winget);
    CHECK(fresh_plan_detect_profile(&minimal) == FRESH_PROFILE_CUSTOM);
}

static void test_matching_counts(void) {
    /* Tweak matching counts with mixed applied/default and admin vs standard user */
    size_t total_tweaks = tweak_catalog_count();
    CHECK(total_tweaks > 0 && total_tweaks <= TWEAK_MAX_ITEMS);

    tweak_state states[TWEAK_MAX_ITEMS];
    for (size_t i = 0; i < total_tweaks; ++i) {
        states[i] = TWEAK_STATE_DEFAULT;
    }

    size_t already_admin = 0, skipped_admin = 0;
    size_t to_apply_admin = fresh_plan_count_matching_tweaks(TWEAK_PRESET_RECOMMENDED,
                                                             states, total_tweaks, true,
                                                             &already_admin, &skipped_admin);
    CHECK(to_apply_admin > 0);
    CHECK(already_admin == 0);
    CHECK(skipped_admin == 0);

    size_t already_std = 0, skipped_std = 0;
    size_t to_apply_std = fresh_plan_count_matching_tweaks(TWEAK_PRESET_RECOMMENDED,
                                                           states, total_tweaks, false,
                                                           &already_std, &skipped_std);
    CHECK(to_apply_std + skipped_std == to_apply_admin);

    /* Mark all tweaks applied: nothing left to apply */
    for (size_t i = 0; i < total_tweaks; ++i) {
        states[i] = TWEAK_STATE_APPLIED;
    }
    size_t to_apply_done = fresh_plan_count_matching_tweaks(TWEAK_PRESET_RECOMMENDED,
                                                            states, total_tweaks, true,
                                                            &already_admin, &skipped_admin);
    CHECK(to_apply_done == 0);
    CHECK(already_admin == to_apply_admin);

    /* Bloat matching counts must exclude BLOAT_TIER_PROTECTED */
    bloat_app_list apps;
    bloat_app_list_init(&apps);
    bloat_app a1; memset(&a1, 0, sizeof a1);
    snprintf(a1.name, sizeof a1.name, "Microsoft.BingNews");
    a1.tier = BLOAT_TIER_RECOMMENDED;
    a1.presets = BLOAT_PRESET_DEFAULT;
    CHECK(bloat_app_list_push(&apps, &a1));

    bloat_app a2; memset(&a2, 0, sizeof a2);
    snprintf(a2.name, sizeof a2.name, "Lenovo.Vantage");
    a2.tier = BLOAT_TIER_OPTIONAL;
    a2.presets = BLOAT_PRESET_OEM;
    CHECK(bloat_app_list_push(&apps, &a2));

    bloat_app a3; memset(&a3, 0, sizeof a3);
    snprintf(a3.name, sizeof a3.name, "Microsoft.ProtectedCore");
    a3.tier = BLOAT_TIER_PROTECTED;
    a3.presets = BLOAT_PRESET_DEFAULT | BLOAT_PRESET_OEM;
    CHECK(bloat_app_list_push(&apps, &a3));

    CHECK(fresh_plan_count_matching_bloat(BLOAT_PRESET_DEFAULT, &apps) == 1);
    CHECK(fresh_plan_count_matching_bloat(BLOAT_PRESET_DEFAULT | BLOAT_PRESET_OEM, &apps) == 2);
    CHECK(fresh_plan_count_matching_bloat(BLOAT_PRESET_XBOX, &apps) == 0);
    bloat_app_list_free(&apps);

    /* Installed WinGet package detection & pending counts */
    fresh_plan plan;
    fresh_plan_init_default(&plan);
    winget_package_list installed;
    winget_package_list_init(&installed);

    winget_package p1; memset(&p1, 0, sizeof p1);
    snprintf(p1.id, sizeof p1.id, "microsoft.vcredist.2015+.x64");
    snprintf(p1.name, sizeof p1.name, "VC++ x64");
    CHECK(winget_package_list_push(&installed, &p1));

    winget_package p2; memset(&p2, 0, sizeof p2);
    snprintf(p2.id, sizeof p2.id, "7ZIP.7ZIP");
    snprintf(p2.name, sizeof p2.name, "7-Zip");
    CHECK(winget_package_list_push(&installed, &p2));

    CHECK(fresh_package_is_installed("Microsoft.VCRedist.2015+.x64", &installed));
    CHECK(fresh_package_is_installed("7zip.7zip", &installed));
    CHECK(!fresh_package_is_installed("VideoLAN.VLC", &installed));

    size_t rt_need = 0, rt_inst = 0, app_need = 0, app_inst = 0;
    fresh_plan_count_pending_packages(&plan, &installed, &rt_need, &rt_inst, &app_need, &app_inst);
    CHECK(rt_inst == 1);
    CHECK(rt_need + rt_inst == fresh_plan_count_selected_runtimes(&plan));
    CHECK(app_inst == 1);
    CHECK(app_need + app_inst == fresh_plan_count_selected_apps(&plan));
    winget_package_list_free(&installed);
}

static void test_json_roundtrip(void) {
    for (int p = 0; p < FRESH_PROFILE_COUNT; ++p) {
        fresh_plan orig;
        fresh_plan_init_default(&orig);
        fresh_plan_apply_profile(&orig, (fresh_profile_id)p);

        char *json = fresh_plan_to_json(&orig);
        CHECK(json != NULL);
        CHECK(strstr(json, "\"version\": 1") != NULL);

        fresh_plan loaded;
        fresh_plan_clear(&loaded);
        size_t matched = 0;
        CHECK(fresh_plan_from_json(json, &loaded, &matched));
        CHECK(matched == fresh_plan_count_selected_runtimes(&orig) + fresh_plan_count_selected_apps(&orig));
        CHECK(loaded.profile == (fresh_profile_id)p);
        CHECK(loaded.create_restore_point == orig.create_restore_point);
        CHECK(loaded.remove_bloat == orig.remove_bloat);
        CHECK(loaded.bloat_presets == orig.bloat_presets);
        CHECK(loaded.apply_tweaks == orig.apply_tweaks);
        CHECK(loaded.tweak_presets == orig.tweak_presets);
        CHECK(loaded.install_runtimes == orig.install_runtimes);
        CHECK(loaded.install_apps == orig.install_apps);
        CHECK(loaded.upgrade_existing_apps == orig.upgrade_existing_apps);
        free(json);
    }

    /* Custom plan with mixed checkboxes round-trips cleanly */
    fresh_plan custom;
    fresh_plan_clear(&custom);
    custom.create_restore_point = false;
    custom.remove_bloat = true;
    custom.bloat_presets = BLOAT_PRESET_OEM;
    custom.apply_tweaks = true;
    custom.tweak_presets = TWEAK_PRESET_PRIVACY | TWEAK_PRESET_GAMING;
    custom.install_runtimes = true;
    custom.selected_runtimes[0] = true;
    custom.install_apps = true;
    custom.selected_apps[0] = true;
    custom.selected_apps[2] = true;
    custom.upgrade_existing_apps = true;
    custom.silent_winget = false;

    char *cjson = fresh_plan_to_json(&custom);
    CHECK(cjson != NULL);
    fresh_plan cloaded;
    fresh_plan_init_default(&cloaded);
    size_t cmatched = 0;
    CHECK(fresh_plan_from_json(cjson, &cloaded, &cmatched));
    CHECK(cmatched == 3);
    CHECK(cloaded.profile == FRESH_PROFILE_CUSTOM);
    CHECK(!cloaded.create_restore_point);
    CHECK(cloaded.bloat_presets == BLOAT_PRESET_OEM);
    CHECK(cloaded.tweak_presets == (TWEAK_PRESET_PRIVACY | TWEAK_PRESET_GAMING));
    CHECK(cloaded.upgrade_existing_apps);
    CHECK(!cloaded.silent_winget);
    free(cjson);

    /* Invalid JSON rejected without clobbering existing plan */
    fresh_plan intact;
    fresh_plan_init_default(&intact);
    CHECK(!fresh_plan_from_json("", &intact, NULL));
    CHECK(!fresh_plan_from_json("not json", &intact, NULL));
    CHECK(!fresh_plan_from_json("[]", &intact, NULL));
    CHECK(!fresh_plan_from_json("{\"unrelated\":true}", &intact, NULL));
    CHECK(intact.profile == FRESH_PROFILE_EVERYDAY);
}

static void test_extra_apps_and_capture(void) {
    /* Custom extra WinGet package IDs + JSON round-trip */
    fresh_plan plan;
    fresh_plan_clear(&plan);
    plan.install_apps = true;
    CHECK(fresh_plan_add_extra_app(&plan, "junegunn.fzf"));
    CHECK(fresh_plan_add_extra_app(&plan, "JUNEGUNN.FZF")); /* deduplicated */
    CHECK(fresh_plan_add_extra_app(&plan, "Starship.Starship"));
    CHECK(plan.extra_app_count == 2);
    CHECK(fresh_plan_add_extra_app(&plan, "7zip.7zip")); /* maps into curated popular apps */
    CHECK(plan.extra_app_count == 2);
    CHECK(fresh_plan_count_selected_apps(&plan) == 3);
    CHECK(fresh_plan_total_enabled_steps(&plan) == 1);
    CHECK(fresh_plan_detect_profile(&plan) == FRESH_PROFILE_CUSTOM);

    /* Invalid / system local IDs rejected */
    CHECK(!fresh_plan_add_extra_app(&plan, NULL));
    CHECK(!fresh_plan_add_extra_app(&plan, ""));
    CHECK(!fresh_plan_add_extra_app(&plan, "--evil"));
    CHECK(!fresh_plan_add_extra_app(&plan, "ARP\\Machine\\X64\\Local"));
    CHECK(!fresh_plan_add_extra_app(&plan, "MSIX\\SomePkg"));

    /* Pending counts include extra_app_ids */
    winget_package_list installed;
    winget_package_list_init(&installed);
    winget_package ip1 = { .id = "junegunn.fzf", .name = "fzf", .source = "winget" };
    winget_package_list_push(&installed, &ip1);
    size_t app_need = 0, app_inst = 0;
    fresh_plan_count_pending_packages(&plan, &installed, NULL, NULL, &app_need, &app_inst);
    CHECK(app_inst == 1);
    CHECK(app_need == 2);
    winget_package_list_free(&installed);

    /* JSON round-trip preserves extra_apps */
    char *json = fresh_plan_to_json(&plan);
    CHECK(json != NULL);
    CHECK(strstr(json, "\"extra_apps\"") != NULL);
    CHECK(strstr(json, "junegunn.fzf") != NULL);
    CHECK(strstr(json, "Starship.Starship") != NULL);

    fresh_plan loaded;
    fresh_plan_clear(&loaded);
    size_t matched = 0;
    CHECK(fresh_plan_from_json(json, &loaded, &matched));
    CHECK(matched == 3);
    CHECK(loaded.extra_app_count == 2);
    CHECK(strcmp(loaded.extra_app_ids[0], "junegunn.fzf") == 0);
    CHECK(strcmp(loaded.extra_app_ids[1], "Starship.Starship") == 0);
    CHECK(loaded.profile == FRESH_PROFILE_CUSTOM);
    free(json);

    /* Remove & clear extra apps */
    CHECK(fresh_plan_remove_extra_app(&loaded, 0));
    CHECK(loaded.extra_app_count == 1);
    CHECK(strcmp(loaded.extra_app_ids[0], "Starship.Starship") == 0);
    CHECK(!fresh_plan_remove_extra_app(&loaded, 5));
    fresh_plan_clear_extra_apps(&loaded);
    CHECK(loaded.extra_app_count == 0);

    /* Legacy JSON plan without extra_apps stays 100% backward compatible */
    const char *legacy_json =
        "{\"version\":1,\"install_apps\":true,\"apps\":[\"7zip.7zip\"],\"create_restore_point\":true}";
    CHECK(fresh_plan_from_json(legacy_json, &loaded, &matched));
    CHECK(matched == 1);
    CHECK(loaded.extra_app_count == 0);
    CHECK(fresh_plan_count_selected_apps(&loaded) == 1);

    /* Capture This PC from live installed apps + live tweaks snapshot */
    winget_package_list sys_inst;
    winget_package_list_init(&sys_inst);
    const winget_package mock_pkgs[] = {
        { .id = "Microsoft.VCRedist.2015+.x64", .name = "VC++ x64", .source = "winget" },
        { .id = "Microsoft.DotNet.DesktopRuntime.8", .name = ".NET 8", .source = "winget" },
        { .id = "7zip.7zip", .name = "7-Zip", .source = "winget" },
        { .id = "Mozilla.Firefox", .name = "Firefox", .source = "winget" },
        { .id = "Microsoft.VisualStudioCode", .name = "VS Code", .source = "winget" },
        { .id = "junegunn.fzf", .name = "fzf", .source = "winget" },
        { .id = "Starship.Starship", .name = "Starship", .source = "winget" },
        { .id = "Bitwarden.CLI", .name = "Bitwarden CLI", .source = "winget" },
        /* Must be excluded from extra_app_ids: */
        { .id = "Microsoft.Edge", .name = "Edge", .source = "winget" },
        { .id = "Windows.Terminal.Preview", .name = "Terminal", .source = "winget" },
        { .id = "mzgs.WinKit", .name = "WinKit", .source = "winget" },
        { .id = "ARP\\Machine\\X64\\LocalTool", .name = "Local Tool", .source = "" },
        { .id = "MSIX\\SomeApp_1.0", .name = "Store App", .source = "" },
    };
    for (size_t i = 0; i < sizeof mock_pkgs / sizeof mock_pkgs[0]; ++i) {
        winget_package_list_push(&sys_inst, &mock_pkgs[i]);
    }

    size_t total_tweaks = tweak_catalog_count();
    tweak_state live_tweaks[TWEAK_MAX_ITEMS];
    for (size_t i = 0; i < total_tweaks; ++i) {
        const tweak_def *def = tweak_catalog_get(i);
        live_tweaks[i] = (def && (def->presets & TWEAK_PRESET_GAMING) != 0)
            ? TWEAK_STATE_APPLIED : TWEAK_STATE_DEFAULT;
    }

    fresh_plan captured;
    fresh_plan_init_default(&captured);
    size_t cap_count = fresh_plan_capture_from_system(&captured, &sys_inst, live_tweaks, total_tweaks);
    CHECK(cap_count == 8); /* 2 runtimes + 3 popular + 3 extra */
    CHECK(captured.profile == FRESH_PROFILE_CUSTOM);
    CHECK(captured.install_runtimes);
    CHECK(fresh_plan_count_selected_runtimes(&captured) == 2);
    CHECK(captured.install_apps);
    CHECK(captured.extra_app_count == 3);
    CHECK(fresh_plan_count_selected_apps(&captured) == 6);
    CHECK(captured.apply_tweaks);
    CHECK((captured.tweak_presets & TWEAK_PRESET_GAMING) != 0);

    /* Ensure excluded packages did not leak into extra_app_ids */
    for (size_t i = 0; i < captured.extra_app_count; ++i) {
        CHECK(!winkit_str_starts_with_ci(captured.extra_app_ids[i], "Microsoft."));
        CHECK(!winkit_str_starts_with_ci(captured.extra_app_ids[i], "Windows."));
        CHECK(!winkit_str_starts_with_ci(captured.extra_app_ids[i], "ARP\\"));
        CHECK(!winkit_str_starts_with_ci(captured.extra_app_ids[i], "MSIX\\"));
        CHECK(!winkit_str_eq_ci(captured.extra_app_ids[i], "mzgs.WinKit"));
    }

    /* Captured plan round-trips cleanly through JSON */
    char *cap_json = fresh_plan_to_json(&captured);
    CHECK(cap_json != NULL);
    fresh_plan cap_reloaded;
    fresh_plan_clear(&cap_reloaded);
    CHECK(fresh_plan_from_json(cap_json, &cap_reloaded, &matched));
    CHECK(matched == 8);
    CHECK(cap_reloaded.extra_app_count == 3);
    CHECK((cap_reloaded.tweak_presets & TWEAK_PRESET_GAMING) != 0);
    free(cap_json);
    winget_package_list_free(&sys_inst);
}

static void test_service_lifecycle(void) {
    fresh_service *svc = fresh_service_create(NULL);
    CHECK(svc != NULL);

    fresh_service_status st;
    fresh_service_get_status(svc, &st);
    CHECK(!st.run_active);
    CHECK(!st.run_completed);
    CHECK(st.progress == 0.0f);
    CHECK(!fresh_service_is_busy(svc));

    /* Starting an empty plan is rejected */
    fresh_plan empty;
    fresh_plan_clear(&empty);
    CHECK(!fresh_service_start_run(svc, &empty));

    /* Sync/headless runner rejects NULL and empty plans cleanly */
    char sync_err[128] = "";
    CHECK(!fresh_service_run_plan_sync(NULL, NULL, NULL, NULL, sync_err, sizeof sync_err));
    CHECK(sync_err[0] != '\0');
    sync_err[0] = '\0';
    CHECK(!fresh_service_run_plan_sync(&empty, NULL, NULL, NULL, sync_err, sizeof sync_err));
    CHECK(sync_err[0] != '\0');

    fresh_step_progress steps[FRESH_STEP_COUNT];
    CHECK(fresh_service_copy_steps(svc, steps, FRESH_STEP_COUNT) == FRESH_STEP_COUNT);
    for (int i = 0; i < FRESH_STEP_COUNT; ++i) {
        CHECK(fresh_step_label((fresh_step_id)i)[0] != '\0');
    }
    CHECK(strcmp(fresh_step_status_label(FRESH_STEP_SUCCEEDED), "Done") == 0);
    CHECK(strcmp(fresh_step_status_label(FRESH_STEP_CANCELLED), "Cancelled") == 0);

    fresh_service_reset_run_state(svc);
    winget_service *shared_wg = winget_service_create();
    CHECK(shared_wg != NULL);
    fresh_service_set_shared_winget(svc, shared_wg);
    fresh_service_destroy(svc);
    winget_service_destroy(shared_wg);
}

static void on_test_nav(cui_ctx *ui, const char *slug, void *user) {
    (void)ui;
    char *out = (char *)user;
    if (out && slug) snprintf(out, 64, "%s", slug);
}

static void test_page_headless_render(void) {
    cui_ctx *ui = cui_create(&(cui_ctx_desc){ .theme = CUI_THEME_LIGHT, .no_system_fonts = true });
    CHECK(ui != NULL);
    if (!ui) return;

    fresh_page_state page;
    fresh_page_init(&page, true, NULL);
    app_icon_cache *icons = app_icons_create(true);
    CHECK(icons != NULL);
    fresh_page_set_icon_cache(&page, icons);
    winget_service *shared_wg = winget_service_create();
    CHECK(shared_wg != NULL);
    fresh_page_set_winget_service(&page, shared_wg);
    char last_nav[64] = { 0 };
    fresh_page_set_navigator(&page, on_test_nav, last_nav);

    /* Populate synthetic readiness snapshots */
    page.status.tweak_scan_loaded = true;
    page.status.bloat_scan_loaded = true;
    page.status.bloat_default_count = 6;
    page.status.bloat_oem_count = 2;
    page.status.bloat_xbox_count = 1;
    page.status.winget_scan_loaded = true;
    page.status.winget_avail = WINGET_AVAIL_READY;
    page.status.winget_updates_count = 3;

    winget_package inst;
    memset(&inst, 0, sizeof inst);
    snprintf(inst.id, sizeof inst.id, "7zip.7zip");
    snprintf(inst.name, sizeof inst.name, "7-Zip");
    winget_package_list_push(&page.installed_apps, &inst);

    winget_package inst2;
    memset(&inst2, 0, sizeof inst2);
    snprintf(inst2.id, sizeof inst2.id, "junegunn.fzf");
    snprintf(inst2.name, sizeof inst2.name, "fzf");
    snprintf(inst2.source, sizeof inst2.source, "winget");
    winget_package_list_push(&page.installed_apps, &inst2);

    /* Exercise Capture This PC with already-loaded snapshots & custom extra_app_ids rendering */
    fresh_page_trigger_capture(&page, ui, NULL);
    CHECK(page.last_captured_pc);
    CHECK(page.plan.profile == FRESH_PROFILE_CUSTOM);
    CHECK(page.plan.extra_app_count == 1);
    CHECK(strcmp(page.plan.extra_app_ids[0], "junegunn.fzf") == 0);
    fresh_plan_apply_profile(&page.plan, FRESH_PROFILE_EVERYDAY);
    CHECK(fresh_plan_add_extra_app(&page.plan, "junegunn.fzf"));

    CHECK(fresh_page_sidebar_badge(&page) == NULL);

    /* Render across wide/narrow and light/dark themes */
    const float widths[] = { 1120.0f, 500.0f };
    for (int theme = 0; theme < 2; ++theme) {
        cui_set_theme(ui, theme == 0 ? CUI_THEME_LIGHT : CUI_THEME_DARK);
        for (int w = 0; w < 2; ++w) {
            cui_set_viewport(ui, widths[w], 760.0f, 1.0f);

            /* Normal idle state */
            page.drawer_open = false;
            page.preview_tweaks_open = false;
            cui_begin_frame(ui, 0.016f);
            fresh_page_draw(&page, ui, NULL, widths[w] < 640.0f);
            cui_end_frame(ui);

            /* With Output Log drawer & Tweaks Preview sheet open */
            page.drawer_open = true;
            page.preview_tweaks_open = true;
            cui_begin_frame(ui, 0.016f);
            fresh_page_draw(&page, ui, NULL, widths[w] < 640.0f);
            cui_end_frame(ui);

            /* With app filter + search + focus */
            fresh_page_focus_search(&page);
            snprintf(page.app_search, sizeof page.app_search, "code");
            page.app_filter_mode = -1;
            page.preview_tweaks_open = false;
            cui_begin_frame(ui, 0.016f);
            fresh_page_draw(&page, ui, NULL, widths[w] < 640.0f);
            cui_end_frame(ui);
            page.app_search[0] = '\0';
            page.app_filter_mode = -2;
        }
    }

    /* Exercise running progress card & sidebar badge */
    page.status.run_active = true;
    page.status.steps_planned = 5;
    page.status.steps_done = 1;
    page.status.progress = 0.35f;
    page.steps[FRESH_STEP_RESTORE_POINT].planned = true;
    page.steps[FRESH_STEP_RESTORE_POINT].status = FRESH_STEP_SUCCEEDED;
    snprintf(page.steps[FRESH_STEP_RESTORE_POINT].detail,
             sizeof page.steps[FRESH_STEP_RESTORE_POINT].detail, "Restore point created");
    page.steps[FRESH_STEP_BLOAT].planned = true;
    page.steps[FRESH_STEP_BLOAT].status = FRESH_STEP_RUNNING;
    snprintf(page.steps[FRESH_STEP_BLOAT].detail,
             sizeof page.steps[FRESH_STEP_BLOAT].detail, "Removing Clipchamp (2/6)...");

    const char *badge = fresh_page_sidebar_badge(&page);
    CHECK(badge != NULL && strcmp(badge, "2/5") == 0);

    cui_set_viewport(ui, 1120.0f, 760.0f, 1.0f);
    cui_begin_frame(ui, 0.016f);
    fresh_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);

    /* Reboot badge after run finishes */
    page.status.run_active = false;
    page.status.run_completed = true;
    page.status.reboot_recommended = true;
    page.reboot_banner_dismissed = false;
    badge = fresh_page_sidebar_badge(&page);
    CHECK(badge != NULL && strcmp(badge, "Reboot") == 0);

    /* Change consumption flags */
    page.pending_refresh_bloat = true;
    page.pending_refresh_tweaks = false;
    page.pending_refresh_apps = true;
    bool cb = false, ct = false, ca = false;
    CHECK(fresh_page_consume_changes(&page, &cb, &ct, &ca));
    CHECK(cb && !ct && ca);
    CHECK(!fresh_page_consume_changes(&page, &cb, &ct, &ca));

    fresh_page_shutdown(&page);
    winget_service_destroy(shared_wg);
    app_icons_destroy(icons);
    cui_destroy(ui);
}

int main(void) {
    test_profiles_and_runtimes();
    test_matching_counts();
    test_json_roundtrip();
    test_extra_apps_and_capture();
    test_service_lifecycle();
    test_page_headless_render();

    if (failures == 0) {
        printf("fresh_tests: all passed\n");
        return 0;
    }
    fprintf(stderr, "fresh_tests: %d failure(s)\n", failures);
    return 1;
}
