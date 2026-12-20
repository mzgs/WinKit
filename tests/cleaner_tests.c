#include "cleaner_model.h"
#include "cleaner_analyzer.h"
#include "cleaner_service.h"
#include "cleaner_page.h"
#include <cui/cui.h>
#include <windows.h>
#include <direct.h>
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

static void test_path_safety_guards(void) {
    /* Unsafe roots & system directories MUST be rejected */
    CHECK(!cleaner_is_safe_cleanup_path(NULL));
    CHECK(!cleaner_is_safe_cleanup_path(""));
    CHECK(!cleaner_is_safe_cleanup_path("relative\\path"));
    CHECK(!cleaner_is_safe_cleanup_path("\\\\server\\share\\temp"));
    CHECK(!cleaner_is_safe_cleanup_path("C:\\"));
    CHECK(!cleaner_is_safe_cleanup_path("C:\\Windows"));
    CHECK(!cleaner_is_safe_cleanup_path("C:\\Windows\\"));
    CHECK(!cleaner_is_safe_cleanup_path("C:\\Windows\\System32"));
    CHECK(!cleaner_is_safe_cleanup_path("C:\\Windows\\System32\\drivers"));
    CHECK(!cleaner_is_safe_cleanup_path("C:\\Windows\\SysWOW64\\Temp"));
    CHECK(!cleaner_is_safe_cleanup_path("C:\\Windows\\WinSxS"));
    CHECK(!cleaner_is_safe_cleanup_path("C:\\Program Files\\App"));
    CHECK(!cleaner_is_safe_cleanup_path("C:\\Program Files (x86)\\App"));
    CHECK(!cleaner_is_safe_cleanup_path("C:\\Users"));
    CHECK(!cleaner_is_safe_cleanup_path("C:\\Users\\Alice"));
    CHECK(!cleaner_is_safe_cleanup_path("C:\\Users\\Alice\\Desktop"));
    CHECK(!cleaner_is_safe_cleanup_path("C:\\Users\\Alice\\Documents\\Work"));
    CHECK(!cleaner_is_safe_cleanup_path("C:\\Users\\Alice\\Downloads"));
    CHECK(!cleaner_is_safe_cleanup_path("C:\\Users\\Alice\\AppData"));
    CHECK(!cleaner_is_safe_cleanup_path("C:\\Users\\Alice\\AppData\\Local"));
    CHECK(!cleaner_is_safe_cleanup_path("C:\\Users\\Alice\\AppData\\Roaming"));
    CHECK(!cleaner_is_safe_cleanup_path("C:\\Windows\\Temp\\..\\System32"));

    /* Specific, safe cache / temp paths MUST be accepted */
    CHECK(cleaner_is_safe_cleanup_path("C:\\Windows\\Temp"));
    CHECK(cleaner_is_safe_cleanup_path("C:\\Windows\\SoftwareDistribution\\Download"));
    CHECK(cleaner_is_safe_cleanup_path("C:\\Users\\Alice\\AppData\\Local\\Temp"));
    CHECK(cleaner_is_safe_cleanup_path("C:\\Users\\Alice\\AppData\\Local\\D3DSCache"));
    CHECK(cleaner_is_safe_cleanup_path("C:\\Users\\Alice\\AppData\\Local\\Google\\Chrome\\User Data\\Default\\Cache\\Cache_Data"));
    CHECK(cleaner_is_safe_cleanup_path("C:\\ProgramData\\Microsoft\\Windows\\WER\\ReportQueue"));
}

static void test_wildcard_and_formatting(void) {
    CHECK(cleaner_wildcard_match_ci("thumbcache_*.db", "thumbcache_256.db"));
    CHECK(cleaner_wildcard_match_ci("thumbcache_*.db", "THUMBCACHE_IDX.DB"));
    CHECK(!cleaner_wildcard_match_ci("thumbcache_*.db", "iconcache_32.db"));
    CHECK(cleaner_wildcard_match_ci("*.tmp", "a.tmp"));
    CHECK(cleaner_wildcard_match_ci("file_?.log", "file_1.log"));
    CHECK(!cleaner_wildcard_match_ci("file_?.log", "file_12.log"));

    char buf[32];
    cleaner_format_bytes(0, buf, sizeof buf);
    CHECK(strcmp(buf, "0 B") == 0);
    cleaner_format_bytes(1536, buf, sizeof buf);
    CHECK(strcmp(buf, "1.5 KB") == 0);
    cleaner_format_bytes(5ULL * 1024ULL * 1024ULL, buf, sizeof buf);
    CHECK(strcmp(buf, "5.0 MB") == 0);

    CHECK(!cleaner_format_badge_bytes(512 * 1024, buf, sizeof buf));
    CHECK(cleaner_format_badge_bytes(256ULL * 1024ULL * 1024ULL, buf, sizeof buf));
    CHECK(strcmp(buf, "256 MB") == 0);
    CHECK(cleaner_format_badge_bytes(2ULL * 1024ULL * 1024ULL * 1024ULL, buf, sizeof buf));
    CHECK(strcmp(buf, "2.0 GB") == 0);
}

static void test_default_targets(void) {
    cleaner_target targets[CLEANER_MAX_TARGETS];
    size_t count = cleaner_build_default_targets(targets, CLEANER_MAX_TARGETS);
    CHECK(count >= 12);
    for (size_t i = 0; i < count; ++i) {
        CHECK(targets[i].id[0] != '\0');
        CHECK(targets[i].name[0] != '\0');
        CHECK(targets[i].description[0] != '\0');
        for (size_t p = 0; p < targets[i].path_count; ++p) {
            CHECK(cleaner_is_safe_cleanup_path(targets[i].paths[p]));
        }
        /* IDs must be unique */
        for (size_t j = i + 1; j < count; ++j) {
            CHECK(!cleaner_str_eq_ci(targets[i].id, targets[j].id));
        }
    }
}

static bool write_bytes(const char *path, size_t n) {
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    for (size_t i = 0; i < n; ++i) fputc('A', f);
    return fclose(f) == 0;
}

static void test_sandbox_scan_dryrun_and_clean(void) {
    char temp_base[MAX_PATH] = { 0 };
    DWORD n = GetTempPathA(sizeof temp_base, temp_base);
    CHECK(n > 0 && n < sizeof temp_base);

    char sandbox[512];
    snprintf(sandbox, sizeof sandbox, "%swinkit_cleaner_test_%d", temp_base, (int)_getpid());
    char subdir[544];
    snprintf(subdir, sizeof subdir, "%s\\nested", sandbox);
    CHECK(_mkdir(sandbox) == 0);
    CHECK(_mkdir(subdir) == 0);

    char f1[580], f2[580], f3[580];
    snprintf(f1, sizeof f1, "%s\\cache_a.tmp", sandbox);
    snprintf(f2, sizeof f2, "%s\\thumbcache_96.db", sandbox);
    snprintf(f3, sizeof f3, "%s\\deep.bin", subdir);
    CHECK(write_bytes(f1, 100));
    CHECK(write_bytes(f2, 250));
    CHECK(write_bytes(f3, 400));

    /* Pattern scan only matches thumbcache_*.db */
    cleaner_dir_stats st;
    CHECK(cleaner_scan_directory(sandbox, "thumbcache_*.db", 0, NULL, &st));
    CHECK(st.dir_exists);
    CHECK(st.files == 1);
    CHECK(st.bytes == 250);

    /* Full scan finds all 3 files = 750 bytes */
    CHECK(cleaner_scan_directory(sandbox, NULL, 0, NULL, &st));
    CHECK(st.files == 3);
    CHECK(st.bytes == 750);

    /* Recent filter (min_age = 3600s) skips newly written files */
    CHECK(cleaner_scan_directory(sandbox, NULL, 3600, NULL, &st));
    CHECK(st.files == 0);
    CHECK(st.skipped == 3);

    /* Dry run reports 750 bytes without deleting anything */
    CHECK(cleaner_clean_directory(sandbox, NULL, 0, true, NULL, &st));
    CHECK(st.files == 3);
    CHECK(st.bytes == 750);
    CHECK(GetFileAttributesA(f1) != INVALID_FILE_ATTRIBUTES);
    CHECK(GetFileAttributesA(f3) != INVALID_FILE_ATTRIBUTES);

    /* Real clean deletes files and nested subdir, keeping sandbox root itself */
    CHECK(cleaner_clean_directory(sandbox, NULL, 0, false, NULL, &st));
    CHECK(st.files == 3);
    CHECK(st.bytes == 750);
    CHECK(GetFileAttributesA(f1) == INVALID_FILE_ATTRIBUTES);
    CHECK(GetFileAttributesA(f2) == INVALID_FILE_ATTRIBUTES);
    CHECK(GetFileAttributesA(f3) == INVALID_FILE_ATTRIBUTES);
    CHECK(GetFileAttributesA(subdir) == INVALID_FILE_ATTRIBUTES);
    CHECK(GetFileAttributesA(sandbox) != INVALID_FILE_ATTRIBUTES);

    /* Rescan should now show 0 bytes */
    CHECK(cleaner_scan_directory(sandbox, NULL, 0, NULL, &st));
    CHECK(st.files == 0);
    CHECK(st.bytes == 0);

    _rmdir(sandbox);
}

static void test_analyzer_recycle_safety_guards(void) {
    /* Must reject drive roots, OS roots, system folders, and user shell roots */
    CHECK(!cleaner_is_safe_recycle_path(NULL));
    CHECK(!cleaner_is_safe_recycle_path(""));
    CHECK(!cleaner_is_safe_recycle_path("relative\\file.bin"));
    CHECK(!cleaner_is_safe_recycle_path("\\\\server\\share\\file.bin"));
    CHECK(!cleaner_is_safe_recycle_path("C:\\"));
    CHECK(!cleaner_is_safe_recycle_path("C:\\Windows"));
    CHECK(!cleaner_is_safe_recycle_path("C:\\Windows\\System32"));
    CHECK(!cleaner_is_safe_recycle_path("C:\\Windows\\System32\\cmd.exe"));
    CHECK(!cleaner_is_safe_recycle_path("C:\\Windows\\WinSxS\\manifest"));
    CHECK(!cleaner_is_safe_recycle_path("C:\\Program Files"));
    CHECK(!cleaner_is_safe_recycle_path("C:\\Program Files (x86)"));
    CHECK(!cleaner_is_safe_recycle_path("C:\\ProgramData"));
    CHECK(!cleaner_is_safe_recycle_path("C:\\Users"));
    CHECK(!cleaner_is_safe_recycle_path("C:\\Users\\Alice"));
    CHECK(!cleaner_is_safe_recycle_path("C:\\Users\\Alice\\Desktop"));
    CHECK(!cleaner_is_safe_recycle_path("C:\\Users\\Alice\\Downloads"));
    CHECK(!cleaner_is_safe_recycle_path("C:\\Users\\Alice\\AppData"));
    CHECK(!cleaner_is_safe_recycle_path("C:\\Users\\Alice\\AppData\\Local"));
    CHECK(!cleaner_is_safe_recycle_path("C:\\pagefile.sys"));
    CHECK(!cleaner_is_safe_recycle_path("C:\\hiberfil.sys"));
    CHECK(!cleaner_is_safe_recycle_path("C:\\$Recycle.Bin\\S-1-5-21"));
    CHECK(!cleaner_is_safe_recycle_path("C:\\Users\\Alice\\Downloads\\..\\Desktop"));

    /* Specific user files/subfolders inside Downloads/Videos/Projects ARE allowed */
    CHECK(cleaner_is_safe_recycle_path("C:\\Users\\Alice\\Downloads\\big-installer.iso"));
    CHECK(cleaner_is_safe_recycle_path("C:\\Users\\Alice\\Videos\\old_capture"));
    CHECK(cleaner_is_safe_recycle_path("D:\\Games\\OldGame"));
    CHECK(cleaner_is_safe_recycle_path("C:\\Users\\Alice\\AppData\\Local\\SomeCache"));
}

static void test_analyzer_sandbox_tree_and_drilldown(void) {
    char temp_base[MAX_PATH] = { 0 };
    DWORD n = GetTempPathA(sizeof temp_base, temp_base);
    CHECK(n > 0 && n < sizeof temp_base);

    char root[512], dir_a[544], dir_b[544], dir_a_sub[580];
    snprintf(root, sizeof root, "%swinkit_analyzer_test_%d", temp_base, (int)_getpid());
    snprintf(dir_a, sizeof dir_a, "%s\\Alpha", root);
    snprintf(dir_b, sizeof dir_b, "%s\\Beta", root);
    snprintf(dir_a_sub, sizeof dir_a_sub, "%s\\Nested", dir_a);

    CHECK(_mkdir(root) == 0);
    CHECK(_mkdir(dir_a) == 0);
    CHECK(_mkdir(dir_b) == 0);
    CHECK(_mkdir(dir_a_sub) == 0);

    char f_root[580], f_a[580], f_a_sub[620], f_b[580];
    snprintf(f_root, sizeof f_root, "%s\\root.dat", root);
    snprintf(f_a, sizeof f_a, "%s\\a.bin", dir_a);
    snprintf(f_a_sub, sizeof f_a_sub, "%s\\huge.bin", dir_a_sub);
    snprintf(f_b, sizeof f_b, "%s\\b.bin", dir_b);

    CHECK(write_bytes(f_root, 100));
    CHECK(write_bytes(f_a, 300));
    CHECK(write_bytes(f_a_sub, 1200));
    CHECK(write_bytes(f_b, 400));

    cleaner_disk_tree tree;
    cleaner_disk_tree_init(&tree);
    CHECK(cleaner_analyzer_scan_sync(root, NULL, &tree));
    CHECK(!tree.cancelled);
    CHECK(tree.total_bytes == 2000);
    CHECK(tree.total_files == 4);
    CHECK(tree.total_dirs == 3);
    CHECK(tree.node_count == 4); /* root + Alpha + Nested + Beta */
    CHECK(tree.top_file_count == 4);
    CHECK(tree.top_files[0].size_bytes == 1200);
    CHECK(strcmp(tree.top_files[0].name, "huge.bin") == 0);

    /* List root children: Alpha (1500), Beta (400), root.dat (100) */
    cleaner_analyzer_entry_list entries;
    cleaner_analyzer_entry_list_init(&entries);
    cleaner_analyzer_node_info info;
    CHECK(cleaner_disk_tree_list_children(&tree, 0, &entries, &info));
    CHECK(info.valid);
    CHECK(info.size_bytes == 2000);
    CHECK(entries.count == 3);

    int alpha_idx = -1;
    bool saw_root_file = false;
    for (size_t i = 0; i < entries.count; ++i) {
        if (entries.items[i].is_dir && strcmp(entries.items[i].name, "Alpha") == 0) {
            CHECK(entries.items[i].size_bytes == 1500);
            CHECK(entries.items[i].file_count == 2);
            alpha_idx = entries.items[i].tree_node_index;
        }
        if (!entries.items[i].is_dir && strcmp(entries.items[i].name, "root.dat") == 0) {
            CHECK(entries.items[i].size_bytes == 100);
            saw_root_file = true;
        }
    }
    CHECK(alpha_idx > 0);
    CHECK(saw_root_file);

    /* Drill into Alpha: Nested (1200) + a.bin (300) */
    char built[512];
    CHECK(cleaner_disk_tree_build_path(&tree, alpha_idx, built, sizeof built));
    CHECK(cleaner_str_eq_ci(built, dir_a));

    CHECK(cleaner_disk_tree_list_children(&tree, alpha_idx, &entries, &info));
    CHECK(info.parent_index == 0);
    CHECK(info.size_bytes == 1500);
    CHECK(entries.count == 2);

    cleaner_analyzer_entry_list_free(&entries);
    cleaner_disk_tree_free(&tree);

    /* Cleanup temp sandbox */
    remove(f_a_sub);
    remove(f_a);
    remove(f_b);
    remove(f_root);
    _rmdir(dir_a_sub);
    _rmdir(dir_a);
    _rmdir(dir_b);
    _rmdir(root);
}

static void test_cleaner_page_headless_render(void) {
    cleaner_page_state page;
    cleaner_page_init(&page, true);

    cui_ctx *ui = cui_create(NULL);
    CHECK(ui != NULL);
    cui_set_reduced_motion(ui, true);

    cleaner_service *saved_svc = page.service;
    page.service = NULL;

    static const float widths[] = { 1000.0f, 520.0f };
    static const cui_theme_mode themes[] = { CUI_THEME_LIGHT, CUI_THEME_DARK };
    for (int t = 0; t < 2; ++t) {
        cui_set_theme(ui, themes[t]);
        for (int w = 0; w < 2; ++w) {
            cui_set_viewport(ui, widths[w], 700.0f, 1.0f);
            for (int tab = 0; tab < CLEANER_TAB_COUNT; ++tab) {
                page.active_tab = tab;
                cui_begin_frame(ui, 1.0f / 60.0f);
                cleaner_page_draw(&page, ui, NULL, widths[w] < 640.0f);
                cui_end_frame(ui);
            }

            /* Exercise compact active progress/cancel bar (scan, single clean, multi clean, dry run) */
            page.active_tab = CLEANER_TAB_TARGETS;
            page.status.scan_busy = true;
            page.status.clean_busy = false;
            snprintf(page.status.active_target_name, sizeof page.status.active_target_name,
                     "User Temporary Files");
            cui_begin_frame(ui, 1.0f / 60.0f);
            cleaner_page_draw(&page, ui, NULL, widths[w] < 640.0f);
            cui_end_frame(ui);

            page.status.scan_busy = false;
            page.status.clean_busy = true;
            page.status.clean_dry_run = false;
            page.status.clean_done_count = 0;
            page.status.clean_total_count = 1;
            cui_begin_frame(ui, 1.0f / 60.0f);
            cleaner_page_draw(&page, ui, NULL, widths[w] < 640.0f);
            cui_end_frame(ui);

            page.status.clean_dry_run = true;
            page.status.clean_done_count = 1;
            page.status.clean_total_count = 4;
            cui_begin_frame(ui, 1.0f / 60.0f);
            cleaner_page_draw(&page, ui, NULL, widths[w] < 640.0f);
            cui_end_frame(ui);

            page.status.scan_busy = false;
            page.status.clean_busy = false;
            page.status.clean_dry_run = false;
            page.status.clean_done_count = 0;
            page.status.clean_total_count = 0;
            page.status.active_target_name[0] = '\0';
        }
    }

    page.service = saved_svc;
    cui_destroy(ui);
    cleaner_page_shutdown(&page);
}

int main(void) {
    test_path_safety_guards();
    test_wildcard_and_formatting();
    test_default_targets();
    test_sandbox_scan_dryrun_and_clean();
    test_analyzer_recycle_safety_guards();
    test_analyzer_sandbox_tree_and_drilldown();
    test_cleaner_page_headless_render();
    if (failures > 0) {
        fprintf(stderr, "%d test(s) failed.\n", failures);
        return 1;
    }
    puts("All cleaner tests passed.");
    return 0;
}
