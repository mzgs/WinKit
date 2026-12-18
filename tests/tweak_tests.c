#include "tweak_model.h"
#include "tweak_page.h"
#include "tweak_service.h"
#include <windows.h>
#include <process.h>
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

static void test_catalog_integrity(void) {
    size_t n = tweak_catalog_count();
    CHECK(n >= 70 && n <= TWEAK_MAX_ITEMS);

    size_t cat_counts[TWEAK_CAT_COUNT] = { 0 };
    size_t preset_rec = 0, preset_gaming = 0, preset_minimal = 0, preset_privacy = 0;
    size_t svc_ops = 0, fsutil_ops = 0, task_ops = 0;

    for (size_t i = 0; i < n; ++i) {
        const tweak_def *d = tweak_catalog_get(i);
        CHECK(d != NULL);
        CHECK(d->id && d->id[0]);
        CHECK(d->name && d->name[0]);
        CHECK(d->description && d->description[0]);
        CHECK(d->category >= 0 && d->category < TWEAK_CAT_COUNT);
        CHECK(d->ops != NULL && d->op_count > 0);
        CHECK(tweak_catalog_find(d->id) == (int)i);

        cat_counts[d->category]++;
        if (d->presets & TWEAK_PRESET_RECOMMENDED) preset_rec++;
        if (d->presets & TWEAK_PRESET_GAMING) preset_gaming++;
        if (d->presets & TWEAK_PRESET_MINIMAL) preset_minimal++;
        if (d->presets & TWEAK_PRESET_PRIVACY) preset_privacy++;

        /* Verify all HKLM / Service / fsutil tweaks are marked needs_admin */
        for (size_t k = 0; k < d->op_count; ++k) {
            const tweak_op *op = &d->ops[k];
            CHECK(op->subkey && op->subkey[0]);
            if (op->kind == TWEAK_OP_SERVICE_START) {
                svc_ops++;
                CHECK(d->needs_admin);
            } else if (op->kind == TWEAK_OP_FSUTIL_LAST_ACCESS) {
                fsutil_ops++;
                CHECK(d->needs_admin);
            } else if (op->kind == TWEAK_OP_TELEMETRY_TASKS) {
                task_ops++;
                CHECK(d->needs_admin);
            } else if (op->kind != TWEAK_OP_POWER_HIGH_PERF && op->hive == TWEAK_HIVE_HKLM) {
                CHECK(d->needs_admin);
            }
            char buf[320];
            tweak_format_op_summary(op, true, buf, sizeof buf);
            CHECK(buf[0] != '\0');
            if (op->kind == TWEAK_OP_SERVICE_START) {
                CHECK(strstr(buf, "Service \"") != NULL);
            }
            tweak_format_op_summary(op, false, buf, sizeof buf);
            CHECK(buf[0] != '\0');
        }

        /* Unique IDs */
        for (size_t j = i + 1; j < n; ++j) {
            CHECK(!tweak_str_eq_ci(d->id, tweak_catalog_get(j)->id));
        }
    }

    for (int c = 0; c < TWEAK_CAT_COUNT; ++c) {
        CHECK(cat_counts[c] > 0);
    }
    CHECK(preset_rec >= 12);
    CHECK(preset_gaming >= 12);
    CHECK(preset_minimal >= 10);
    CHECK(preset_privacy >= 12);
    CHECK(svc_ops >= 9);
    CHECK(fsutil_ops >= 1);
    CHECK(task_ops == 1);
    CHECK(cat_counts[TWEAK_CAT_AI] >= 6);

    /* Telemetry scheduled tasks table */
    size_t tn = tweak_telemetry_task_count();
    CHECK(tn == 8);
    for (size_t i = 0; i < tn; ++i) {
        const tweak_sched_task *t = tweak_telemetry_task_get(i);
        CHECK(t != NULL && t->task_path && t->task_path[0] && t->task_name && t->task_name[0]);
    }
    CHECK(tweak_telemetry_task_get(tn) == NULL);

    /* Legacy profile ID alias for hide_copilot_button -> disable_copilot */
    CHECK(tweak_catalog_find("hide_copilot_button") == tweak_catalog_find("disable_copilot"));
    CHECK(tweak_catalog_find("disable_copilot") >= 0);

    /* Key optimizer & Win11Debloat tweaks exist with expected safety ratings */
    const char *must_exist[] = {
        "disable_telemetry_services",
        "disable_telemetry_tasks",
        "disable_consumer_ads",
        "disable_error_reporting",
        "disable_copilot",
        "disable_recall",
        "disable_ai_svc",
        "disable_edge_ai",
        "disable_paint_ai",
        "disable_notepad_ai",
        "disable_edge_telemetry",
        "disable_chrome_telemetry",
        "disable_firefox_telemetry",
        "enable_long_paths",
        "disable_ntfs_timestamp",
        "enable_periodic_reg_backup",
        "mmcss_gaming_priority",
        "disable_gamedvr_capture",
        "exclude_drivers_wu",
        "disable_smbv1",
        "enable_utc_time",
        "disable_modern_standby",
        "show_all_tray_icons",
    };
    for (size_t i = 0; i < sizeof must_exist / sizeof must_exist[0]; ++i) {
        CHECK(tweak_catalog_find(must_exist[i]) >= 0);
    }

    /* Verify Always Show Taskbar Tray Icons covers both Win10 EnableAutoTray & Win11 NotifyIconSettings */
    int tray_idx = tweak_catalog_find("show_all_tray_icons");
    CHECK(tray_idx >= 0);
    if (tray_idx >= 0) {
        const tweak_def *td = tweak_catalog_get((size_t)tray_idx);
        CHECK(td->category == TWEAK_CAT_UI);
        CHECK(td->risk == TWEAK_RISK_SAFE);
        CHECK(!td->needs_admin);
        CHECK(td->needs_explorer_restart);
        CHECK(tweak_str_contains_ci(td->name, "taskbar"));
        CHECK(tweak_str_contains_ci(td->name, "tray"));
        CHECK(tweak_str_contains_ci(td->description, "auto-hid"));
        CHECK(td->op_count == 2);
        CHECK(td->ops[0].kind == TWEAK_OP_REG_DWORD);
        CHECK(tweak_str_eq_ci(td->ops[0].value_name, "EnableAutoTray"));
        CHECK(td->ops[0].apply_dword == 0 && td->ops[0].revert_dword == 1 && td->ops[0].has_revert_value);
        CHECK(td->ops[1].kind == TWEAK_OP_REG_SUBKEYS_DWORD);
        CHECK(tweak_str_eq_ci(td->ops[1].subkey, "Control Panel\\NotifyIconSettings"));
        CHECK(tweak_str_eq_ci(td->ops[1].value_name, "IsPromoted"));
        CHECK(td->ops[1].apply_dword == 1 && td->ops[1].revert_dword == 0 && td->ops[1].has_revert_value);

        char sum[320];
        tweak_format_op_summary(&td->ops[1], true, sum, sizeof sum);
        CHECK(strstr(sum, "NotifyIconSettings\\*\\IsPromoted = 1 (DWORD, all subkeys)") != NULL);
        tweak_format_op_summary(&td->ops[1], false, sum, sizeof sum);
        CHECK(strstr(sum, "NotifyIconSettings\\*\\IsPromoted = 0 (DWORD, all subkeys)") != NULL);
    }

    tweak_op del_sub_op = {
        TWEAK_OP_REG_SUBKEYS_DWORD, TWEAK_HIVE_HKCU,
        "Software\\Example\\Icons", "IsPromoted",
        1, 0, NULL, NULL, false
    };
    char del_sum[320];
    tweak_format_op_summary(&del_sub_op, false, del_sum, sizeof del_sum);
    CHECK(strstr(del_sum, "Delete HKCU\\Software\\Example\\Icons\\*\\IsPromoted") != NULL);

    /* All Privacy & Telemetry and AI Features tweaks are included in the Recommended preset */
    for (size_t i = 0; i < n; ++i) {
        const tweak_def *d = tweak_catalog_get(i);
        if (d && (d->category == TWEAK_CAT_PRIVACY || d->category == TWEAK_CAT_AI)) {
            CHECK((d->presets & TWEAK_PRESET_RECOMMENDED) != 0);
        }
    }

    /* High-impact / security-tradeoff tweaks stay Advanced & out of Recommended preset */
    const char *adv_only[] = {
        "disable_vbs",
        "disable_modern_standby",
        "disable_auto_updates_notify",
        "disable_superfetch",
        "disable_search_indexing",
    };
    for (size_t i = 0; i < sizeof adv_only / sizeof adv_only[0]; ++i) {
        int idx = tweak_catalog_find(adv_only[i]);
        CHECK(idx >= 0);
        if (idx >= 0) {
            const tweak_def *d = tweak_catalog_get((size_t)idx);
            CHECK(d->risk == TWEAK_RISK_ADVANCED);
            CHECK((d->presets & TWEAK_PRESET_RECOMMENDED) == 0);
        }
    }
}

static void test_state_eval_and_profile_roundtrip(void) {
    CHECK(tweak_eval_state(0, 0) == TWEAK_STATE_UNKNOWN);
    CHECK(tweak_eval_state(0, 3) == TWEAK_STATE_DEFAULT);
    CHECK(tweak_eval_state(1, 3) == TWEAK_STATE_PARTIAL);
    CHECK(tweak_eval_state(2, 3) == TWEAK_STATE_PARTIAL);
    CHECK(tweak_eval_state(3, 3) == TWEAK_STATE_APPLIED);

    size_t n = tweak_catalog_count();
    bool desired[TWEAK_MAX_ITEMS] = { 0 };
    int idx_ext = tweak_catalog_find("show_file_extensions");
    int idx_gam = tweak_catalog_find("enable_game_mode");
    int idx_ctx = tweak_catalog_find("classic_context_menu");
    CHECK(idx_ext >= 0 && idx_gam >= 0 && idx_ctx >= 0);

    desired[idx_ext] = true;
    desired[idx_gam] = true;
    desired[idx_ctx] = true;

    char *json = tweak_profile_to_json(desired, n);
    CHECK(json != NULL);
    CHECK(strstr(json, "\"show_file_extensions\": true") != NULL);
    CHECK(strstr(json, "\"enable_game_mode\": true") != NULL);

    bool loaded[TWEAK_MAX_ITEMS] = { 0 };
    size_t matched = 0;
    CHECK(tweak_profile_from_json(json, loaded, n, &matched));
    CHECK(matched == n);
    CHECK(loaded[idx_ext] == true);
    CHECK(loaded[idx_gam] == true);
    CHECK(loaded[idx_ctx] == true);
    free(json);

    /* Partial profile with unknown keys safely ignores unknown keys */
    const char *partial = "\xEF\xBB\xBF{\"tweaks\":{\"show_file_extensions\":false,\"future_tweak\":true}}";
    CHECK(tweak_profile_from_json(partial, loaded, n, &matched));
    CHECK(matched == 1);
    CHECK(loaded[idx_ext] == false);
    CHECK(loaded[idx_gam] == true);

    /* Reject malformed JSON */
    CHECK(!tweak_profile_from_json("{invalid", loaded, n, &matched));
}

static bool reg_create_hkcu_subkey(const wchar_t *subkey) {
    HKEY h = NULL;
    LONG r = RegCreateKeyExW(HKEY_CURRENT_USER, subkey, 0, NULL, 0,
                             KEY_SET_VALUE | KEY_WOW64_64KEY, NULL, &h, NULL);
    if (r != ERROR_SUCCESS) return false;
    RegCloseKey(h);
    return true;
}

static bool reg_set_hkcu_dword(const wchar_t *subkey, const wchar_t *name, DWORD value) {
    HKEY h = NULL;
    LONG r = RegCreateKeyExW(HKEY_CURRENT_USER, subkey, 0, NULL, 0,
                             KEY_SET_VALUE | KEY_WOW64_64KEY, NULL, &h, NULL);
    if (r != ERROR_SUCCESS) return false;
    r = RegSetValueExW(h, name, 0, REG_DWORD, (const BYTE *)&value, sizeof value);
    RegCloseKey(h);
    return r == ERROR_SUCCESS;
}

static bool reg_read_hkcu_dword(const wchar_t *subkey, const wchar_t *name, DWORD *out) {
    HKEY h = NULL;
    LONG r = RegOpenKeyExW(HKEY_CURRENT_USER, subkey, 0, KEY_READ | KEY_WOW64_64KEY, &h);
    if (r != ERROR_SUCCESS) return false;
    DWORD type = 0, sz = sizeof *out;
    r = RegQueryValueExW(h, name, NULL, &type, (LPBYTE)out, &sz);
    RegCloseKey(h);
    return r == ERROR_SUCCESS && type == REG_DWORD;
}

static void test_reg_subkeys_dword_live(void) {
    int pid = _getpid();
    char root_utf8[128], main_utf8[160], notify_utf8[160];
    snprintf(root_utf8, sizeof root_utf8, "Software\\WinKit_TweakTest_%d", pid);
    snprintf(main_utf8, sizeof main_utf8, "%s\\Explorer", root_utf8);
    snprintf(notify_utf8, sizeof notify_utf8, "%s\\NotifyIconSettings", root_utf8);

    wchar_t root_w[128], notify_w[160], icon1_w[200], icon2_w[200], icon3_w[200];
    swprintf(root_w, 128, L"Software\\WinKit_TweakTest_%d", pid);
    swprintf(notify_w, 160, L"Software\\WinKit_TweakTest_%d\\NotifyIconSettings", pid);
    swprintf(icon1_w, 200, L"%ls\\10001", notify_w);
    swprintf(icon2_w, 200, L"%ls\\10002", notify_w);
    swprintf(icon3_w, 200, L"%ls\\10003", notify_w);

    /* Ensure clean start */
    RegDeleteTreeW(HKEY_CURRENT_USER, root_w);

    tweak_op ops[2] = {
        { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU, main_utf8, "EnableAutoTray",
          0, 1, NULL, NULL, true },
        { TWEAK_OP_REG_SUBKEYS_DWORD, TWEAK_HIVE_HKCU, notify_utf8, "IsPromoted",
          1, 0, NULL, NULL, true },
    };
    tweak_def synth = {
        "test_tray_icons", "Test Tray Icons", "Synthetic tray icons tweak",
        TWEAK_CAT_UI, TWEAK_RISK_SAFE, 0, false, true, false, ops, 2
    };

    char err[200] = { 0 };

    /* 1. Windows 10 case: NotifyIconSettings does not exist -> N/A, never PARTIAL, never created */
    CHECK(tweak_service_evaluate_def(&synth) == TWEAK_STATE_DEFAULT);
    CHECK(tweak_service_apply_op(&ops[0], true, err, sizeof err));
    CHECK(tweak_service_apply_op(&ops[1], true, err, sizeof err));
    CHECK(tweak_service_evaluate_def(&synth) == TWEAK_STATE_APPLIED);
    {
        HKEY probe = NULL;
        CHECK(RegOpenKeyExW(HKEY_CURRENT_USER, notify_w, 0, KEY_READ | KEY_WOW64_64KEY, &probe) == ERROR_FILE_NOT_FOUND);
        if (probe) RegCloseKey(probe);
    }
    CHECK(tweak_service_apply_op(&ops[0], false, err, sizeof err));
    CHECK(tweak_service_apply_op(&ops[1], false, err, sizeof err));
    CHECK(tweak_service_evaluate_def(&synth) == TWEAK_STATE_DEFAULT);

    /* 2. Windows 11 empty NotifyIconSettings key -> still N/A */
    CHECK(reg_create_hkcu_subkey(notify_w));
    CHECK(tweak_service_evaluate_def(&synth) == TWEAK_STATE_DEFAULT);
    CHECK(tweak_service_apply_op(&ops[0], true, err, sizeof err));
    CHECK(tweak_service_apply_op(&ops[1], true, err, sizeof err));
    CHECK(tweak_service_evaluate_def(&synth) == TWEAK_STATE_APPLIED);
    CHECK(tweak_service_apply_op(&ops[0], false, err, sizeof err));

    /* 3. Windows 11 populated NotifyIconSettings subkeys (missing + 0) */
    CHECK(reg_create_hkcu_subkey(icon1_w));
    CHECK(reg_set_hkcu_dword(icon2_w, L"IsPromoted", 0));
    CHECK(tweak_service_evaluate_def(&synth) == TWEAK_STATE_DEFAULT);

    CHECK(tweak_service_apply_op(&ops[0], true, err, sizeof err));
    CHECK(tweak_service_apply_op(&ops[1], true, err, sizeof err));
    CHECK(tweak_service_evaluate_def(&synth) == TWEAK_STATE_APPLIED);
    DWORD v = 0;
    CHECK(reg_read_hkcu_dword(icon1_w, L"IsPromoted", &v) && v == 1);
    CHECK(reg_read_hkcu_dword(icon2_w, L"IsPromoted", &v) && v == 1);

    /* 4. Newly registered app icon with IsPromoted=0 -> PARTIAL until re-applied */
    CHECK(reg_set_hkcu_dword(icon3_w, L"IsPromoted", 0));
    CHECK(tweak_service_evaluate_def(&synth) == TWEAK_STATE_PARTIAL);
    CHECK(tweak_service_apply_op(&ops[1], true, err, sizeof err));
    CHECK(tweak_service_evaluate_def(&synth) == TWEAK_STATE_APPLIED);
    CHECK(reg_read_hkcu_dword(icon3_w, L"IsPromoted", &v) && v == 1);

    /* 5. Revert sets all subkeys back to 0 */
    CHECK(tweak_service_apply_op(&ops[0], false, err, sizeof err));
    CHECK(tweak_service_apply_op(&ops[1], false, err, sizeof err));
    CHECK(tweak_service_evaluate_def(&synth) == TWEAK_STATE_DEFAULT);
    CHECK(reg_read_hkcu_dword(icon1_w, L"IsPromoted", &v) && v == 0);
    CHECK(reg_read_hkcu_dword(icon2_w, L"IsPromoted", &v) && v == 0);
    CHECK(reg_read_hkcu_dword(icon3_w, L"IsPromoted", &v) && v == 0);

    /* 6. Delete-on-revert behavior (has_revert_value = false) */
    ops[1].has_revert_value = false;
    CHECK(tweak_service_apply_op(&ops[1], true, err, sizeof err));
    CHECK(reg_read_hkcu_dword(icon1_w, L"IsPromoted", &v) && v == 1);
    CHECK(tweak_service_apply_op(&ops[1], false, err, sizeof err));
    CHECK(!reg_read_hkcu_dword(icon1_w, L"IsPromoted", &v));
    CHECK(!reg_read_hkcu_dword(icon2_w, L"IsPromoted", &v));
    CHECK(!reg_read_hkcu_dword(icon3_w, L"IsPromoted", &v));

    /* Clean up test registry tree */
    CHECK(RegDeleteTreeW(HKEY_CURRENT_USER, root_w) == ERROR_SUCCESS);
}

static void test_page_headless_render(void) {
    cui_ctx *ui = cui_create(&(cui_ctx_desc){ .theme = CUI_THEME_LIGHT, .no_system_fonts = true });
    CHECK(ui != NULL);
    if (!ui) return;

    tweak_page_state page;
    tweak_page_init(&page, true, NULL);
    page.status.scan_loaded = true;
    page.desired_initialized = true;

    /* Populate synthetic preinstalled apps across all safety tiers */
    bloat_app a1;
    memset(&a1, 0, sizeof a1);
    snprintf(a1.name, sizeof a1.name, "Clipchamp.Clipchamp");
    snprintf(a1.full_name, sizeof a1.full_name, "Clipchamp.Clipchamp_2.9_x64__yxz26nhyzhsrt");
    snprintf(a1.publisher, sizeof a1.publisher, "Clipchamp");
    bloat_classify_package(a1.name, false, false, &a1);
    CHECK(bloat_app_list_push(&page.bloat_apps, &a1));

    bloat_app a2;
    memset(&a2, 0, sizeof a2);
    snprintf(a2.name, sizeof a2.name, "Microsoft.OneDrive");
    snprintf(a2.full_name, sizeof a2.full_name, "Microsoft.OneDrive");
    snprintf(a2.publisher, sizeof a2.publisher, "Microsoft Corporation");
    bloat_classify_package(a2.name, false, false, &a2);
    CHECK(bloat_app_list_push(&page.bloat_apps, &a2));

    bloat_app a3;
    memset(&a3, 0, sizeof a3);
    snprintf(a3.name, sizeof a3.name, "Microsoft.WindowsTerminal");
    snprintf(a3.full_name, sizeof a3.full_name, "Microsoft.WindowsTerminal_1.20_x64__8wekyb3d8bbwe");
    bloat_classify_package(a3.name, false, false, &a3);
    CHECK(a3.tier == BLOAT_TIER_PROTECTED);
    CHECK(bloat_app_list_push(&page.bloat_apps, &a3));

    bloat_app a4;
    memset(&a4, 0, sizeof a4);
    snprintf(a4.name, sizeof a4.name, "Mozilla.Firefox");
    snprintf(a4.full_name, sizeof a4.full_name, "Mozilla.Firefox_134.0_x64__n80bbvh6b1yt2");
    bloat_classify_package(a4.name, false, false, &a4);
    CHECK(!a4.in_catalog);
    CHECK(bloat_app_list_push(&page.bloat_apps, &a4));

    page.bloat_status.apps_loaded = true;
    page.bloat_status.app_count = page.bloat_apps.count;
    page.bloat_status.recommended_count = 1;
    page.bloat_status.default_preset_count = 1;

    /* Render across wide/medium/narrow and light/dark themes */
    const float widths[] = { 1240.0f, 880.0f, 520.0f };
    for (int theme = 0; theme < 2; ++theme) {
        cui_set_theme(ui, theme == 0 ? CUI_THEME_LIGHT : CUI_THEME_DARK);
        for (int w = 0; w < 3; ++w) {
            cui_set_viewport(ui, widths[w], 780.0f, 1.0f);
            cui_begin_frame(ui, 0.016f);
            tweak_page_draw(&page, ui, NULL, widths[w] < 640.0f);
            cui_end_frame(ui);
        }
    }

    /* Verify staged app + staged tweak combine in sidebar badge; protected & non-catalog apps ignored */
    CHECK(page.bloat_sel != NULL && page.bloat_sel_cap >= 4);
    page.bloat_sel[0] = true; /* Clipchamp */
    page.bloat_sel[2] = true; /* Protected Windows Terminal — must be cleared/ignored */
    page.bloat_sel[3] = true; /* User-installed Mozilla Firefox (not in catalog) — must be cleared/ignored */
    page.desired[0] = true;   /* Stage 1 tweak */

    cui_set_viewport(ui, 1240.0f, 780.0f, 1.0f);
    cui_begin_frame(ui, 0.016f);
    tweak_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);

    CHECK(!page.bloat_sel[2]);
    CHECK(!page.bloat_sel[3]);
    const char *badge = tweak_page_sidebar_badge(&page);
    CHECK(badge != NULL && strcmp(badge, "2") == 0);

    /* Exercise search matching an app, empty search result, app inspector, and active queue banner */
    snprintf(page.filter, sizeof page.filter, "clipchamp");
    page.inspector_open = true;
    page.inspector_is_app = true;
    snprintf(page.inspector_app_full_name, sizeof page.inspector_app_full_name, "%s", a1.full_name);
    page.bloat_status.queue_running = true;
    page.bloat_job_count = 1;
    memset(&page.bloat_jobs[0], 0, sizeof page.bloat_jobs[0]);
    page.bloat_jobs[0].job_id = 1;
    page.bloat_jobs[0].kind = BLOAT_JOB_REMOVE_APP;
    page.bloat_jobs[0].status = BLOAT_JOB_RUNNING;
    snprintf(page.bloat_jobs[0].target_id, sizeof page.bloat_jobs[0].target_id, "%s", a1.full_name);
    snprintf(page.bloat_jobs[0].name, sizeof page.bloat_jobs[0].name, "%s", a1.display_name);

    cui_begin_frame(ui, 0.016f);
    tweak_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);

    snprintf(page.filter, sizeof page.filter, "taskbar tray");
    page.inspector_is_app = false;
    page.inspector_index = tweak_catalog_find("show_all_tray_icons");
    cui_begin_frame(ui, 0.016f);
    tweak_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);

    snprintf(page.filter, sizeof page.filter, "no-matching-entry-xyz");
    page.inspector_is_app = false;
    page.inspector_index = 0;
    cui_begin_frame(ui, 0.016f);
    tweak_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);

    tweak_page_shutdown(&page);
    cui_destroy(ui);
}

int main(void) {
    test_catalog_integrity();
    test_state_eval_and_profile_roundtrip();
    test_reg_subkeys_dword_live();
    test_page_headless_render();
    if (failures > 0) {
        fprintf(stderr, "%d test(s) failed.\n", failures);
        return 1;
    }
    puts("All tweak tests passed.");
    return 0;
}
