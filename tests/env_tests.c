#include "env_model.h"
#include "env_service.h"
#include "env_page.h"
#include "winkit_common.h"
#include <cui/cui.h>
#include <windows.h>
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

static void test_path_split_and_join(void) {
    env_path_list list;
    env_path_list_init(&list);

    CHECK(env_path_split("", &list));
    CHECK(list.count == 0);
    CHECK(env_path_joined_length(&list) == 0);
    char *j0 = env_path_join(&list);
    CHECK(j0 != NULL && strcmp(j0, "") == 0);
    free(j0);

    CHECK(env_path_split("  ; ; ;;  ", &list));
    CHECK(list.count == 0);

    const char *raw = "C:\\Windows\\System32; %SystemRoot%\\System32\\Wbem ; ; C:\\Tools\\bin ;";
    CHECK(env_path_split(raw, &list));
    CHECK(list.count == 3);
    CHECK(strcmp(list.items[0].raw, "C:\\Windows\\System32") == 0);
    CHECK(!list.items[0].has_unexpanded_vars);
    CHECK(strcmp(list.items[1].raw, "%SystemRoot%\\System32\\Wbem") == 0);
    CHECK(list.items[1].has_unexpanded_vars);
    CHECK(strcmp(list.items[2].raw, "C:\\Tools\\bin") == 0);
    CHECK(!list.items[2].has_unexpanded_vars);

    char *joined = env_path_join(&list);
    CHECK(joined != NULL);
    CHECK(strcmp(joined, "C:\\Windows\\System32;%SystemRoot%\\System32\\Wbem;C:\\Tools\\bin") == 0);
    CHECK(strlen(joined) == env_path_joined_length(&list));
    free(joined);

    /* Registry type recommendation */
    list.reg_type = ENV_TYPE_SZ;
    CHECK(env_path_recommended_reg_type(&list) == ENV_TYPE_EXPAND_SZ);
    CHECK(env_path_list_remove(&list, 1));
    CHECK(env_path_recommended_reg_type(&list) == ENV_TYPE_SZ);
    list.reg_type = ENV_TYPE_EXPAND_SZ;
    CHECK(env_path_recommended_reg_type(&list) == ENV_TYPE_EXPAND_SZ);

    env_path_list_free(&list);
}

static void test_duplicate_detection_and_normalization(void) {
    char key[ENV_PATH_ENTRY_MAX];

    CHECK(env_path_normalize_key("C:\\Tools\\", key, sizeof key));
    CHECK(strcmp(key, "c:\\tools") == 0);

    CHECK(env_path_normalize_key("  \"c:/TOOLS///\" ", key, sizeof key));
    CHECK(strcmp(key, "c:\\tools") == 0);

    CHECK(env_path_normalize_key("C:\\", key, sizeof key));
    CHECK(strcmp(key, "c:\\") == 0);
    CHECK(env_path_normalize_key("c:///", key, sizeof key));
    CHECK(strcmp(key, "c:\\") == 0);

    CHECK(env_path_normalize_key("\\\\Server\\Share\\", key, sizeof key));
    CHECK(strcmp(key, "\\\\server\\share") == 0);

    CHECK(!env_path_normalize_key("   ", key, sizeof key));
    CHECK(!env_path_normalize_key("\"\"", key, sizeof key));

    env_path_list list;
    env_path_list_init(&list);
    CHECK(env_path_split("C:\\Tools;c:\\tools\\;C:/TOOLS/;\"C:\\Tools\\\";D:\\SDK\\bin;d:\\sdk\\bin\\", &list));
    CHECK(list.count == 6);
    CHECK(!list.items[0].is_duplicate);
    CHECK(list.items[1].is_duplicate);
    CHECK(list.items[2].is_duplicate);
    CHECK(list.items[3].is_duplicate);
    CHECK(!list.items[4].is_duplicate);
    CHECK(list.items[5].is_duplicate);

    /* Expanded alias duplicate detection */
    env_path_list alias;
    env_path_list_init(&alias);
    CHECK(env_path_split("%SystemRoot%\\System32;C:\\Windows\\System32\\", &alias));
    snprintf(alias.items[0].expanded, sizeof alias.items[0].expanded, "C:\\Windows\\System32");
    snprintf(alias.items[1].expanded, sizeof alias.items[1].expanded, "C:\\Windows\\System32\\");
    env_path_list_mark_duplicates(&alias);
    CHECK(!alias.items[0].is_duplicate);
    CHECK(alias.items[1].is_duplicate);

    /* Moving duplicate to top flips which one is kept */
    CHECK(env_path_list_move_top(&alias, 1));
    CHECK(strcmp(alias.items[0].raw, "C:\\Windows\\System32\\") == 0);
    CHECK(!alias.items[0].is_duplicate);
    CHECK(alias.items[1].is_duplicate);

    /* Deduplicate keeps first occurrence in order */
    size_t removed = env_path_list_deduplicate(&list);
    CHECK(removed == 4);
    CHECK(list.count == 2);
    CHECK(strcmp(list.items[0].raw, "C:\\Tools") == 0);
    CHECK(strcmp(list.items[1].raw, "D:\\SDK\\bin") == 0);
    CHECK(!list.items[0].is_duplicate);
    CHECK(!list.items[1].is_duplicate);

    env_path_list_free(&alias);
    env_path_list_free(&list);
}

static void test_reorder_remove_missing_and_health(void) {
    env_path_list list;
    env_path_list_init(&list);
    CHECK(env_path_split("C:\\A;C:\\B;C:\\C;C:\\B\\", &list));
    CHECK(list.count == 4);

    /* Mark existence states */
    list.items[0].checked_exists = true;  list.items[0].exists = true;
    list.items[1].checked_exists = true;  list.items[1].exists = false;
    list.items[2].checked_exists = false; list.items[2].exists = false; /* unchecked: kept */
    list.items[3].checked_exists = true;  list.items[3].exists = false;

    env_path_health h;
    env_path_compute_health(&list, &h);
    CHECK(h.total == 4);
    CHECK(h.missing_count == 2);
    CHECK(h.duplicate_count == 1);
    CHECK(h.char_length == strlen("C:\\A;C:\\B;C:\\C;C:\\B\\"));
    CHECK(!h.over_legacy_limit);
    CHECK(!h.over_hard_limit);

    /* Reorder checks */
    CHECK(!env_path_list_move_up(&list, 0));
    CHECK(!env_path_list_move_down(&list, 3));
    CHECK(env_path_list_move_down(&list, 0));
    CHECK(strcmp(list.items[0].raw, "C:\\B") == 0);
    CHECK(strcmp(list.items[1].raw, "C:\\A") == 0);
    CHECK(env_path_list_move_top(&list, 2));
    CHECK(strcmp(list.items[0].raw, "C:\\C") == 0);

    /* Remove missing drops checked && !exists, preserves exists and unchecked */
    size_t removed_missing = env_path_list_remove_missing(&list);
    CHECK(removed_missing == 2);
    CHECK(list.count == 2);
    CHECK(strcmp(list.items[0].raw, "C:\\C") == 0);
    CHECK(strcmp(list.items[1].raw, "C:\\A") == 0);

    /* Test > 2047 legacy limit detection */
    env_path_list long_list;
    env_path_list_init(&long_list);
    for (int i = 0; i < 40; ++i) {
        char p[128];
        snprintf(p, sizeof p, "C:\\VeryLongToolDirectoryNameNumber%02d\\SubFolder\\Binaries", i);
        CHECK(env_path_list_add(&long_list, p));
    }
    env_path_compute_health(&long_list, &h);
    CHECK(h.char_length > ENV_PATH_LEGACY_LIMIT);
    CHECK(h.over_legacy_limit);
    CHECK(!h.over_hard_limit);

    env_path_list copy;
    env_path_list_init(&copy);
    CHECK(env_path_list_copy(&long_list, &copy));
    CHECK(env_path_list_equals(&long_list, &copy));
    CHECK(env_path_list_set(&copy, 0, "C:\\Changed"));
    CHECK(!env_path_list_equals(&long_list, &copy));

    env_path_list_free(&copy);
    env_path_list_free(&long_list);
    env_path_list_free(&list);
}

static void test_var_name_validation_and_critical_guard(void) {
    char err[128];

    CHECK(env_validate_var_name("Path", err, sizeof err));
    CHECK(env_validate_var_name("JAVA_HOME", err, sizeof err));
    CHECK(env_validate_var_name("ProgramFiles(x86)", err, sizeof err));
    CHECK(env_validate_var_name("MY.CUSTOM-VAR_2", err, sizeof err));

    CHECK(!env_validate_var_name(NULL, err, sizeof err));
    CHECK(!env_validate_var_name("", err, sizeof err));
    CHECK(!env_validate_var_name("   ", err, sizeof err));
    CHECK(!env_validate_var_name(" LEADING", err, sizeof err));
    CHECK(!env_validate_var_name("TRAILING ", err, sizeof err));
    CHECK(!env_validate_var_name("BAD=NAME", err, sizeof err));
    CHECK(!env_validate_var_name("%EXPAND%", err, sizeof err));
    CHECK(!env_validate_var_name("A\\B", err, sizeof err));
    CHECK(!env_validate_var_name("A/B", err, sizeof err));
    CHECK(!env_validate_var_name("LINE\nBREAK", err, sizeof err));

    char too_long[ENV_NAME_MAX + 16];
    memset(too_long, 'X', sizeof too_long - 1);
    too_long[sizeof too_long - 1] = '\0';
    CHECK(!env_validate_var_name(too_long, err, sizeof err));

    /* Variable reference detection */
    CHECK(env_value_has_var_ref("%USERPROFILE%\\bin"));
    CHECK(env_value_has_var_ref("C:\\Foo;%SystemRoot%\\System32"));
    CHECK(!env_value_has_var_ref("100% literal"));
    CHECK(!env_value_has_var_ref("C:\\Plain\\Path"));
    CHECK(!env_value_has_var_ref("%%"));

    /* Critical variable guard */
    CHECK(env_is_critical_var("SystemRoot", ENV_SCOPE_SYSTEM));
    CHECK(env_is_critical_var("systemroot", ENV_SCOPE_SYSTEM));
    CHECK(env_is_critical_var("ComSpec", ENV_SCOPE_SYSTEM));
    CHECK(env_is_critical_var("COMSPEC", ENV_SCOPE_SYSTEM));
    CHECK(env_is_critical_var("windir", ENV_SCOPE_SYSTEM));
    CHECK(env_is_critical_var("OS", ENV_SCOPE_SYSTEM));
    CHECK(env_is_critical_var("PATHEXT", ENV_SCOPE_SYSTEM));
    CHECK(env_is_critical_var("pathext", ENV_SCOPE_SYSTEM));
    CHECK(env_is_critical_var("SystemDrive", ENV_SCOPE_SYSTEM));

    /* User scope vars are not OS-critical */
    CHECK(!env_is_critical_var("SystemRoot", ENV_SCOPE_USER));
    CHECK(!env_is_critical_var("ComSpec", ENV_SCOPE_USER));
    CHECK(!env_is_critical_var("JAVA_HOME", ENV_SCOPE_SYSTEM));
    CHECK(!env_is_critical_var("NODE_ENV", ENV_SCOPE_USER));

    const char *reason = env_critical_var_reason("ComSpec");
    CHECK(reason != NULL && strlen(reason) > 10);
}

static void test_json_export_import_roundtrip_and_diff(void) {
    env_var_list cur_user, cur_sys;
    env_var_list_init(&cur_user);
    env_var_list_init(&cur_sys);

    CHECK(env_var_list_push(&cur_user, ENV_SCOPE_USER, "Path", ENV_TYPE_EXPAND_SZ,
                            "%USERPROFILE%\\bin;C:\\Tools", "C:\\Users\\Test\\bin;C:\\Tools"));
    CHECK(env_var_list_push(&cur_user, ENV_SCOPE_USER, "EDITOR", ENV_TYPE_SZ,
                            "code --wait \"quoted\"", "code --wait \"quoted\""));
    CHECK(env_var_list_push(&cur_user, ENV_SCOPE_USER, "UTF8_TEST", ENV_TYPE_SZ,
                            "C:\\Projets\\caf\xc3\xa9", "C:\\Projets\\caf\xc3\xa9"));

    CHECK(env_var_list_push(&cur_sys, ENV_SCOPE_SYSTEM, "ComSpec", ENV_TYPE_EXPAND_SZ,
                            "%SystemRoot%\\system32\\cmd.exe", "C:\\Windows\\system32\\cmd.exe"));
    CHECK(env_var_list_push(&cur_sys, ENV_SCOPE_SYSTEM, "OS", ENV_TYPE_SZ,
                            "Windows_NT", "Windows_NT"));

    char *json = env_export_snapshot_json(&cur_user, &cur_sys);
    CHECK(json != NULL);
    CHECK(strstr(json, "\"schema_version\"") != NULL);
    CHECK(strstr(json, "REG_EXPAND_SZ") != NULL);
    CHECK(strstr(json, "REG_SZ") != NULL);

    env_snapshot parsed;
    env_snapshot_init(&parsed);
    char err[256] = { 0 };
    CHECK(env_parse_snapshot_json(json, &parsed, err, sizeof err));
    CHECK(parsed.exported_at[0] != '\0');
    CHECK(parsed.user_vars.count == 3);
    CHECK(parsed.system_vars.count == 2);

    const env_var_item *p_path = env_var_list_find_const(&parsed.user_vars, "Path");
    CHECK(p_path != NULL);
    CHECK(p_path->type == ENV_TYPE_EXPAND_SZ);
    CHECK(p_path->is_path_var);
    CHECK(strcmp(p_path->raw_value, "%USERPROFILE%\\bin;C:\\Tools") == 0);

    const env_var_item *p_ed = env_var_list_find_const(&parsed.user_vars, "EDITOR");
    CHECK(p_ed != NULL);
    CHECK(p_ed->type == ENV_TYPE_SZ);
    CHECK(strcmp(p_ed->raw_value, "code --wait \"quoted\"") == 0);

    const env_var_item *p_utf8 = env_var_list_find_const(&parsed.user_vars, "UTF8_TEST");
    CHECK(p_utf8 != NULL && strcmp(p_utf8->raw_value, "C:\\Projets\\caf\xc3\xa9") == 0);

    const env_var_item *p_com = env_var_list_find_const(&parsed.system_vars, "ComSpec");
    CHECK(p_com != NULL);
    CHECK(p_com->type == ENV_TYPE_EXPAND_SZ);
    CHECK(p_com->is_critical);

    /* Reject invalid JSON inputs */
    CHECK(!env_parse_snapshot_json("", &parsed, err, sizeof err));
    CHECK(!env_parse_snapshot_json("{broken", &parsed, err, sizeof err));
    CHECK(!env_parse_snapshot_json("[]", &parsed, err, sizeof err));
    CHECK(!env_parse_snapshot_json("{\"foo\":123}", &parsed, err, sizeof err));

    /* Re-parse valid JSON and mutate parsed to test diff preview */
    CHECK(env_parse_snapshot_json(json, &parsed, err, sizeof err));
    CHECK(env_var_list_upsert(&parsed.user_vars, ENV_SCOPE_USER, "EDITOR", ENV_TYPE_SZ,
                              "nvim", "nvim"));
    CHECK(env_var_list_upsert(&parsed.user_vars, ENV_SCOPE_USER, "NEW_SDK", ENV_TYPE_EXPAND_SZ,
                              "%LOCALAPPDATA%\\sdk", "%LOCALAPPDATA%\\sdk"));
    CHECK(env_var_list_upsert(&parsed.system_vars, ENV_SCOPE_SYSTEM, "ComSpec", ENV_TYPE_EXPAND_SZ,
                              "%SystemRoot%\\system32\\cmd.exe /d", "%SystemRoot%\\system32\\cmd.exe /d"));

    env_import_diff diff;
    env_import_diff_init(&diff);
    CHECK(env_compute_import_diff(&cur_user, &cur_sys, &parsed, true, false, &diff));
    CHECK(diff.add_count == 1);
    CHECK(diff.modify_count == 1);
    CHECK(diff.unchanged_count == 2);

    CHECK(env_compute_import_diff(&cur_user, &cur_sys, &parsed, true, true, &diff));
    CHECK(diff.add_count == 1);
    CHECK(diff.modify_count == 2);
    CHECK(diff.unchanged_count == 3);

    bool found_crit_diff = false;
    for (size_t i = 0; i < diff.count; ++i) {
        if (winkit_str_eq_ci(diff.items[i].name, "ComSpec")) {
            CHECK(diff.items[i].kind == ENV_DIFF_MODIFY);
            CHECK(diff.items[i].is_critical);
            found_crit_diff = true;
        }
    }
    CHECK(found_crit_diff);

    free(json);
    env_import_diff_free(&diff);
    env_snapshot_free(&parsed);
    env_var_list_free(&cur_user);
    env_var_list_free(&cur_sys);
}

static void test_live_readonly_service_and_backup(void) {
    char tmp_dir[MAX_PATH] = { 0 };
    DWORD n = GetTempPathA(sizeof tmp_dir, tmp_dir);
    CHECK(n > 0 && n < sizeof tmp_dir);

    char test_dir[MAX_PATH] = { 0 };
    snprintf(test_dir, sizeof test_dir, "%swinkit-env-test-%lu", tmp_dir, (unsigned long)GetCurrentProcessId());
    CreateDirectoryA(test_dir, NULL);

    env_service *svc = env_service_create(test_dir);
    CHECK(svc != NULL);
    /* Lazy worker: must NOT be busy before any request */
    CHECK(!env_service_is_busy(svc));

    env_service_request_scan(svc);
    env_service_status st;
    for (int i = 0; i < 100; ++i) {
        env_service_get_status(svc, &st);
        if (st.loaded && !st.scan_busy) break;
        Sleep(25);
    }
    env_service_get_status(svc, &st);
    CHECK(st.loaded);
    CHECK(!st.scan_busy);

    env_var_list uvars, svars;
    env_path_list upath, spath;
    env_var_list_init(&uvars);
    env_var_list_init(&svars);
    env_path_list_init(&upath);
    env_path_list_init(&spath);

    CHECK(env_service_copy_snapshot(svc, &uvars, &svars, &upath, &spath));
    CHECK(svars.count > 0);
    CHECK(spath.count > 0);

    /* ExpandEnvironmentStringsW helper check */
    char expanded[512] = { 0 };
    env_service_expand_string("%SystemRoot%", expanded, sizeof expanded);
    CHECK(expanded[0] != '\0');
    CHECK(strcmp(expanded, "%SystemRoot%") != 0);

    /* Backup snapshot creation to temp settings_dir */
    CHECK(env_service_request_backup(svc));
    for (int i = 0; i < 100; ++i) {
        if (!env_service_is_busy(svc)) break;
        Sleep(25);
    }
    env_service_get_status(svc, &st);
    CHECK(st.has_backup);
    CHECK(st.session_backup_saved);

    char backup_file[MAX_PATH] = { 0 };
    snprintf(backup_file, sizeof backup_file, "%s\\env-backup.json", test_dir);
    char *bjson = env_service_read_utf8_file(backup_file);
    CHECK(bjson != NULL);
    if (bjson) {
        env_snapshot snap;
        env_snapshot_init(&snap);
        CHECK(env_parse_snapshot_json(bjson, &snap, NULL, 0));
        CHECK(snap.system_vars.count > 0);
        env_snapshot_free(&snap);
        free(bjson);
    }

    env_var_list_free(&uvars);
    env_var_list_free(&svars);
    env_path_list_free(&upath);
    env_path_list_free(&spath);
    env_service_destroy(svc);

    DeleteFileA(backup_file);
    RemoveDirectoryA(test_dir);
}

static void test_env_page_headless_render(void) {
    env_page_state page;
    env_page_init(&page, true /* screenshot_mode */, NULL);
    CHECK(page.service != NULL);
    /* screenshot_mode must not auto-start background scan */
    CHECK(!env_service_is_busy(page.service));

    page.status.loaded = true;
    page.status.is_admin = false;

    /* Populate sample data */
    CHECK(env_path_split("C:\\Windows\\System32;C:\\Missing\\Dir;C:\\Windows\\System32\\;%USERPROFILE%\\bin",
                         &page.staged_path[0]));
    page.staged_path[0].items[0].checked_exists = true;  page.staged_path[0].items[0].exists = true;
    page.staged_path[0].items[1].checked_exists = true;  page.staged_path[0].items[1].exists = false;
    page.staged_path[0].items[2].checked_exists = true;  page.staged_path[0].items[2].exists = true;
    page.staged_path[0].items[3].checked_exists = true;  page.staged_path[0].items[3].exists = true;
    snprintf(page.staged_path[0].items[3].expanded, sizeof page.staged_path[0].items[3].expanded,
             "C:\\Users\\Demo\\bin");
    env_path_list_mark_duplicates(&page.staged_path[0]);
    CHECK(env_path_list_copy(&page.staged_path[0], &page.committed_path[0]));
    page.path_dirty[0] = true;

    CHECK(env_path_split("%SystemRoot%\\System32;%SystemRoot%", &page.staged_path[1]));
    page.staged_path[1].items[0].checked_exists = true;  page.staged_path[1].items[0].exists = true;
    page.staged_path[1].items[1].checked_exists = true;  page.staged_path[1].items[1].exists = true;
    CHECK(env_path_list_copy(&page.staged_path[1], &page.committed_path[1]));

    CHECK(env_var_list_push(&page.user_vars, ENV_SCOPE_USER, "Path", ENV_TYPE_EXPAND_SZ,
                            "%USERPROFILE%\\bin", "C:\\Users\\Demo\\bin"));
    CHECK(env_var_list_push(&page.user_vars, ENV_SCOPE_USER, "CARGO_HOME", ENV_TYPE_SZ,
                            "D:\\Cargo", "D:\\Cargo"));
    CHECK(env_var_list_push(&page.system_vars, ENV_SCOPE_SYSTEM, "SystemRoot", ENV_TYPE_SZ,
                            "C:\\Windows", "C:\\Windows"));
    CHECK(env_var_list_push(&page.system_vars, ENV_SCOPE_SYSTEM, "ComSpec", ENV_TYPE_EXPAND_SZ,
                            "%SystemRoot%\\system32\\cmd.exe", "C:\\Windows\\system32\\cmd.exe"));

    /* Sidebar badge reports missing + duplicate PATH issues (1 missing + 1 duplicate = 2) */
    const char *badge = env_page_sidebar_badge(&page);
    CHECK(badge != NULL && strcmp(badge, "2") == 0);

    cui_ctx *ui = cui_create(NULL);
    CHECK(ui != NULL);
    cui_set_reduced_motion(ui, true);

    static const float widths[] = { 1140.0f, 520.0f };
    static const cui_theme_mode themes[] = { CUI_THEME_LIGHT, CUI_THEME_DARK };
    for (int t = 0; t < 2; ++t) {
        cui_set_theme(ui, themes[t]);
        for (int w = 0; w < 2; ++w) {
            cui_set_viewport(ui, widths[w], 760.0f, 1.0f);
            for (int tab = 0; tab < ENV_TAB_COUNT; ++tab) {
                page.active_tab = tab;
                for (int ps = 0; ps < 2; ++ps) {
                    page.path_scope = ps;
                    cui_begin_frame(ui, 1.0f / 60.0f);
                    env_page_draw(&page, ui, NULL, widths[w] < 640.0f);
                    cui_end_frame(ui);
                    if (tab != ENV_TAB_PATH) break;
                }
            }
        }
    }

    /* Render all 4 modals */
    cui_set_viewport(ui, 1140.0f, 760.0f, 1.0f);

    page.path_dlg_open = true;
    snprintf(page.path_dlg_raw, sizeof page.path_dlg_raw, "%%USERPROFILE%%\\tools");
    snprintf(page.path_dlg_expanded, sizeof page.path_dlg_expanded, "C:\\Users\\Demo\\tools");
    page.path_dlg_checked = true;
    page.path_dlg_exists = false;
    cui_begin_frame(ui, 1.0f / 60.0f);
    env_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);
    page.path_dlg_open = false;

    page.var_dlg_open = true;
    page.var_dlg_editing = true;
    page.var_dlg_scope = ENV_SCOPE_SYSTEM;
    page.var_dlg_is_critical = true;
    snprintf(page.var_dlg_orig_name, sizeof page.var_dlg_orig_name, "ComSpec");
    snprintf(page.var_dlg_name, sizeof page.var_dlg_name, "ComSpec");
    snprintf(page.var_dlg_value, page.var_dlg_value_cap, "%%SystemRoot%%\\system32\\cmd.exe");
    snprintf(page.var_dlg_expanded, page.var_dlg_value_cap, "C:\\Windows\\system32\\cmd.exe");
    cui_begin_frame(ui, 1.0f / 60.0f);
    env_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);
    page.var_dlg_open = false;

    page.del_critical_open = true;
    page.del_critical_scope = ENV_SCOPE_SYSTEM;
    snprintf(page.del_critical_name, sizeof page.del_critical_name, "SystemRoot");
    cui_begin_frame(ui, 1.0f / 60.0f);
    env_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);
    page.del_critical_open = false;

    page.import_dlg_open = true;
    snprintf(page.import_file_path, sizeof page.import_file_path, "C:\\Backup\\winkit-environment.json");
    CHECK(env_var_list_push(&page.import_snap.user_vars, ENV_SCOPE_USER, "FOO", ENV_TYPE_SZ, "bar", "bar"));
    page.import_include_user = true;
    page.import_diff_dirty = true;
    cui_begin_frame(ui, 1.0f / 60.0f);
    env_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);
    page.import_dlg_open = false;

    /* Ensure screenshot_mode still never spawned background scan */
    CHECK(!env_service_is_busy(page.service));

    cui_destroy(ui);
    env_page_shutdown(&page);
}

int main(void) {
    test_path_split_and_join();
    test_duplicate_detection_and_normalization();
    test_reorder_remove_missing_and_health();
    test_var_name_validation_and_critical_guard();
    test_json_export_import_roundtrip_and_diff();
    test_live_readonly_service_and_backup();
    test_env_page_headless_render();

    if (failures > 0) {
        fprintf(stderr, "env_tests: %d failure(s)\n", failures);
        return 1;
    }
    puts("All environment variable tests passed.");
    return 0;
}
