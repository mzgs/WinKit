#include "cleaner_model.h"
#include "cleaner_analyzer.h"
#include "cleaner_dupes.h"
#include "cleaner_leftovers.h"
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

static bool write_buf(const char *path, const void *buf, size_t n) {
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    bool ok = (fwrite(buf, 1, n, f) == n);
    return fclose(f) == 0 && ok;
}

static bool set_file_mtime_u64(const char *path, uint64_t ft_u64) {
    HANDLE h = CreateFileA(path, FILE_WRITE_ATTRIBUTES,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    FILETIME ft;
    ft.dwLowDateTime = (DWORD)(ft_u64 & 0xFFFFFFFFULL);
    ft.dwHighDateTime = (DWORD)(ft_u64 >> 32);
    BOOL ok = SetFileTime(h, NULL, NULL, &ft);
    CloseHandle(h);
    return ok != FALSE;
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

static void test_dupes_filters_and_skipped_dirs(void) {
    CHECK(cleaner_dupes_is_skipped_dir("C:\\Windows"));
    CHECK(cleaner_dupes_is_skipped_dir("C:\\Windows\\System32"));
    CHECK(cleaner_dupes_is_skipped_dir("C:\\$Recycle.Bin"));
    CHECK(cleaner_dupes_is_skipped_dir("C:\\System Volume Information"));
    CHECK(cleaner_dupes_is_skipped_dir("C:\\Program Files\\WindowsApps"));
    CHECK(cleaner_dupes_is_skipped_dir("C:\\ProgramData\\Microsoft"));

    CHECK(!cleaner_dupes_is_skipped_dir("C:\\Users\\Alice\\Downloads"));
    CHECK(!cleaner_dupes_is_skipped_dir("C:\\Users\\Alice\\Pictures"));
    CHECK(!cleaner_dupes_is_skipped_dir("D:\\Media\\Clips"));

    CHECK(cleaner_dupes_matches_extensions("photo.jpg", NULL));
    CHECK(cleaner_dupes_matches_extensions("photo.jpg", ""));
    CHECK(cleaner_dupes_matches_extensions("photo.jpg", "*"));
    CHECK(cleaner_dupes_matches_extensions("photo.JPG", ".jpg,.png,.mp4"));
    CHECK(cleaner_dupes_matches_extensions("clip.mp4", ".jpg, .png, .mp4"));
    CHECK(cleaner_dupes_matches_extensions("archive.ZIP", "zip; tar"));
    CHECK(!cleaner_dupes_matches_extensions("report.pdf", ".jpg,.png,.mp4"));
    CHECK(!cleaner_dupes_matches_extensions("noext", ".jpg,.png"));
}

static void test_dupes_3stage_pipeline_and_presets(void) {
    char temp_base[MAX_PATH] = { 0 };
    DWORD n = GetTempPathA(sizeof temp_base, temp_base);
    CHECK(n > 0 && n < sizeof temp_base);

    char root[512], sub[544], deep[560], nested[580];
    snprintf(root, sizeof root, "%swinkit_dupes_test_%d", temp_base, (int)_getpid());
    snprintf(sub, sizeof sub, "%s\\sub", root);
    snprintf(deep, sizeof deep, "%s\\deep", root);
    snprintf(nested, sizeof nested, "%s\\nested", deep);

    CHECK(_mkdir(root) == 0);
    CHECK(_mkdir(sub) == 0);
    CHECK(_mkdir(deep) == 0);
    CHECK(_mkdir(nested) == 0);

    /* Build 20,000-byte payload (> 8 KiB so head+tail partial hash doesn't cover the middle) */
    const size_t big_len = 20000;
    unsigned char *buf_a = malloc(big_len);
    unsigned char *buf_mid_diff = malloc(big_len);
    unsigned char *buf_head_diff = malloc(big_len);
    CHECK(buf_a && buf_mid_diff && buf_head_diff);
    for (size_t i = 0; i < big_len; ++i) {
        buf_a[i] = (unsigned char)((i * 37u + 11u) & 0xFFu);
    }
    memcpy(buf_mid_diff, buf_a, big_len);
    buf_mid_diff[10000] ^= 0xFFu; /* Same size AND same 4 KiB head+tail, differs in middle */

    memcpy(buf_head_diff, buf_a, big_len);
    buf_head_diff[16] ^= 0x5Au; /* Same size, differs in head 4 KiB */

    char f_a1[600], f_a2[600], f_a3[600], f_mid[600], f_head[600];
    char f_s1[600], f_s2[600], f_uniq[600];
    snprintf(f_a1, sizeof f_a1, "%s\\a_copy.bin", root);
    snprintf(f_a2, sizeof f_a2, "%s\\b_copy.bin", nested);
    snprintf(f_a3, sizeof f_a3, "%s\\c_copy.bin", sub);
    snprintf(f_mid, sizeof f_mid, "%s\\same_headtail_diff_mid.bin", root);
    snprintf(f_head, sizeof f_head, "%s\\same_size_diff_head.bin", root);
    snprintf(f_s1, sizeof f_s1, "%s\\pic1.jpg", root);
    snprintf(f_s2, sizeof f_s2, "%s\\pic2.jpg", sub);
    snprintf(f_uniq, sizeof f_uniq, "%s\\unique.txt", root);

    CHECK(write_buf(f_a1, buf_a, big_len));
    CHECK(write_buf(f_a2, buf_a, big_len));
    CHECK(write_buf(f_a3, buf_a, big_len));
    CHECK(write_buf(f_mid, buf_mid_diff, big_len));
    CHECK(write_buf(f_head, buf_head_diff, big_len));
    CHECK(write_bytes(f_s1, 1200));
    CHECK(write_bytes(f_s2, 1200));
    CHECK(write_bytes(f_uniq, 3333));

    free(buf_a);
    free(buf_mid_diff);
    free(buf_head_diff);

    /* Explicit deterministic timestamps: f_a1 oldest, f_a2 middle, f_a3 newest */
    CHECK(set_file_mtime_u64(f_a1, 132000000000000000ULL));
    CHECK(set_file_mtime_u64(f_a2, 132500000000000000ULL));
    CHECK(set_file_mtime_u64(f_a3, 133000000000000000ULL));

    cleaner_dupes_options opts;
    memset(&opts, 0, sizeof opts);
    snprintf(opts.root_path, sizeof opts.root_path, "%s", root);
    opts.min_size_bytes = 0;

    cleaner_dupes_result res;
    cleaner_dupes_result_init(&res);
    CHECK(cleaner_dupes_scan_sync(&opts, NULL, &res));
    CHECK(!res.cancelled);
    CHECK(res.total_scanned_files == 8);
    CHECK(res.size_candidates == 7);    /* unique.txt discarded at Stage 1 */
    CHECK(res.partial_candidates == 6); /* same_size_diff_head.bin discarded at Stage 2 */
    CHECK(res.group_count == 2);        /* same_headtail_diff_mid.bin discarded at Stage 3 */
    CHECK(res.file_count == 5);
    CHECK(res.total_wasted_bytes == (uint64_t)(big_len * 2 + 1200));

    /* Sorted by wasted_bytes descending */
    CHECK(res.groups[0].file_size == big_len);
    CHECK(res.groups[0].file_count == 3);
    CHECK(res.groups[0].wasted_bytes == (uint64_t)(big_len * 2));
    CHECK(strlen(res.groups[0].sha256) == 64);
    CHECK(res.groups[1].file_size == 1200);
    CHECK(res.groups[1].file_count == 2);
    CHECK(res.groups[1].wasted_bytes == 1200);

    /* Smart Auto-Select: Keep Oldest */
    cleaner_dupes_apply_preset(&res, CLEANER_DUPES_KEEP_OLDEST);
    size_t sel_files = 0, full_groups = 0;
    uint64_t sel_bytes = 0;
    cleaner_dupes_count_selection(&res, &sel_files, &sel_bytes, &full_groups);
    CHECK(sel_files == 3);
    CHECK(sel_bytes == (uint64_t)(big_len * 2 + 1200));
    CHECK(full_groups == 0);
    for (size_t k = 0; k < res.groups[0].file_count; ++k) {
        const cleaner_dupe_file *f = &res.files[res.groups[0].first_file + k];
        if (cleaner_str_eq_ci(f->path, f_a1)) CHECK(!f->selected);
        else CHECK(f->selected);
    }

    /* Smart Auto-Select: Keep Newest */
    cleaner_dupes_apply_preset(&res, CLEANER_DUPES_KEEP_NEWEST);
    cleaner_dupes_count_selection(&res, &sel_files, &sel_bytes, &full_groups);
    CHECK(sel_files == 3);
    CHECK(full_groups == 0);
    for (size_t k = 0; k < res.groups[0].file_count; ++k) {
        const cleaner_dupe_file *f = &res.files[res.groups[0].first_file + k];
        if (cleaner_str_eq_ci(f->path, f_a3)) CHECK(!f->selected);
        else CHECK(f->selected);
    }

    /* Smart Auto-Select: Keep Shortest Path */
    cleaner_dupes_apply_preset(&res, CLEANER_DUPES_KEEP_SHORTEST_PATH);
    cleaner_dupes_count_selection(&res, &sel_files, &sel_bytes, &full_groups);
    CHECK(sel_files == 3);
    CHECK(full_groups == 0);
    for (size_t k = 0; k < res.groups[0].file_count; ++k) {
        const cleaner_dupe_file *f = &res.files[res.groups[0].first_file + k];
        if (cleaner_str_eq_ci(f->path, f_a1)) CHECK(!f->selected);
        else CHECK(f->selected);
    }

    /* Clear Selection */
    cleaner_dupes_apply_preset(&res, CLEANER_DUPES_CLEAR_SELECTION);
    cleaner_dupes_count_selection(&res, &sel_files, &sel_bytes, &full_groups);
    CHECK(sel_files == 0);
    CHECK(sel_bytes == 0);

    /* Min size filter: 5000 B should exclude the 1200 B jpg group */
    opts.min_size_bytes = 5000;
    CHECK(cleaner_dupes_scan_sync(&opts, NULL, &res));
    CHECK(res.group_count == 1);
    CHECK(res.groups[0].file_size == big_len);

    /* Extension filter: .jpg should find only the jpg group */
    opts.min_size_bytes = 0;
    snprintf(opts.extensions, sizeof opts.extensions, ".jpg");
    CHECK(cleaner_dupes_scan_sync(&opts, NULL, &res));
    CHECK(res.group_count == 1);
    CHECK(res.groups[0].file_size == 1200);

    /* Immediate cancellation returns cleanly with cancelled == true */
    bool cancel_now = true;
    opts.extensions[0] = '\0';
    CHECK(cleaner_dupes_scan_sync(&opts, &cancel_now, &res));
    CHECK(res.cancelled);

    /* Async service round-trip on live temp tree */
    cleaner_dupes_service *dsvc = cleaner_dupes_service_create();
    CHECK(dsvc != NULL);
    CHECK(cleaner_dupes_service_request_scan(dsvc, &opts));
    for (int iter = 0; iter < 200 && cleaner_dupes_service_is_busy(dsvc); ++iter) {
        Sleep(15);
    }
    CHECK(!cleaner_dupes_service_is_busy(dsvc));
    cleaner_dupes_status dst;
    cleaner_dupes_service_get_status(dsvc, &dst);
    CHECK(dst.scan_loaded);
    CHECK(dst.group_count == 2);
    CHECK(cleaner_dupes_service_copy_result(dsvc, &res));
    CHECK(res.group_count == 2);
    cleaner_dupes_service_destroy(dsvc);

    cleaner_dupes_result_free(&res);

    remove(f_a1);
    remove(f_a2);
    remove(f_a3);
    remove(f_mid);
    remove(f_head);
    remove(f_s1);
    remove(f_s2);
    remove(f_uniq);
    _rmdir(nested);
    _rmdir(deep);
    _rmdir(sub);
    _rmdir(root);
}

static void test_leftovers_appdata_allowlist_and_matching(void) {
    /* Strict built-in protected allowlist */
    CHECK(cleaner_leftovers_is_protected_appdata_dir("Microsoft"));
    CHECK(cleaner_leftovers_is_protected_appdata_dir("windows"));
    CHECK(cleaner_leftovers_is_protected_appdata_dir("Packages"));
    CHECK(cleaner_leftovers_is_protected_appdata_dir("Programs"));
    CHECK(cleaner_leftovers_is_protected_appdata_dir("Temp"));
    CHECK(cleaner_leftovers_is_protected_appdata_dir("ElevatedDiagnostics"));
    CHECK(cleaner_leftovers_is_protected_appdata_dir("D3DSCache"));
    CHECK(cleaner_leftovers_is_protected_appdata_dir("ConnectedDevicesPlatform"));
    CHECK(cleaner_leftovers_is_protected_appdata_dir("CrashDumps"));
    CHECK(cleaner_leftovers_is_protected_appdata_dir("Publishers"));
    CHECK(cleaner_leftovers_is_protected_appdata_dir("WinKit"));
    CHECK(cleaner_leftovers_is_protected_appdata_dir("NVIDIA"));
    CHECK(cleaner_leftovers_is_protected_appdata_dir("{12345678-ABCD}"));

    CHECK(!cleaner_leftovers_is_protected_appdata_dir("OldGhostApp"));
    CHECK(!cleaner_leftovers_is_protected_appdata_dir("UninstalledWidget"));
    CHECK(!cleaner_leftovers_is_protected_appdata_dir("Discord"));

    /* Installed app fuzzy / token matching */
    cleaner_installed_app_list apps;
    cleaner_installed_app_list_init(&apps);
    CHECK(cleaner_installed_app_list_add(&apps, "Google Chrome", "Google LLC",
                                         "C:\\Program Files\\Google\\Chrome\\Application", "Chrome"));
    CHECK(cleaner_installed_app_list_add(&apps, "Mozilla Firefox", "Mozilla Corporation",
                                         "C:\\Program Files\\Mozilla Firefox", "Mozilla Firefox"));
    CHECK(cleaner_installed_app_list_add(&apps, "OBS Studio", "OBS Project",
                                         "C:\\Program Files\\obs-studio", "obs-studio"));
    CHECK(cleaner_installed_app_list_add(&apps, "Microsoft Visual Studio Code", "Microsoft Corporation",
                                         "C:\\Users\\Alice\\AppData\\Local\\Programs\\Microsoft VS Code", "Microsoft VS Code"));
    CHECK(cleaner_installed_app_list_add(&apps, "Brave", "Brave Software Inc.",
                                         "C:\\Program Files\\BraveSoftware\\Brave-Browser", "Brave-Browser"));
    CHECK(cleaner_installed_app_list_add(&apps, "Acme Corp Tools", "Acme Corp",
                                         "C:\\Program Files\\AcmeTools", "AcmeTools"));

    CHECK(cleaner_leftovers_matches_installed_app("Google", &apps));
    CHECK(cleaner_leftovers_matches_installed_app("Chrome", &apps));
    CHECK(cleaner_leftovers_matches_installed_app("Mozilla", &apps));
    CHECK(cleaner_leftovers_matches_installed_app("obs-studio", &apps));
    CHECK(cleaner_leftovers_matches_installed_app("Code", &apps));
    CHECK(cleaner_leftovers_matches_installed_app("BraveSoftware", &apps));

    CHECK(!cleaner_leftovers_matches_installed_app("OldGhostApp", &apps));
    CHECK(!cleaner_leftovers_matches_installed_app("GhostCorp_Removed", &apps));
    CHECK(!cleaner_leftovers_matches_installed_app("UninstalledWidget", &apps));

    /* Live temp sandbox scan across Roaming + Local roots */
    char temp_base[MAX_PATH] = { 0 };
    DWORD n = GetTempPathA(sizeof temp_base, temp_base);
    CHECK(n > 0 && n < sizeof temp_base);

    char root[512], roaming[544], local[544];
    snprintf(root, sizeof root, "%swinkit_appdata_test_%d", temp_base, (int)_getpid());
    snprintf(roaming, sizeof roaming, "%s\\Roaming", root);
    snprintf(local, sizeof local, "%s\\Local", root);
    CHECK(_mkdir(root) == 0);
    CHECK(_mkdir(roaming) == 0);
    CHECK(_mkdir(local) == 0);

    char d_ms[580], d_wk[580], d_moz[580], d_ghost[580];
    char d_tmp[580], d_brave[580], d_wid[580], d_wid_sub[600];
    snprintf(d_ms, sizeof d_ms, "%s\\Microsoft", roaming);
    snprintf(d_wk, sizeof d_wk, "%s\\WinKit", roaming);
    snprintf(d_moz, sizeof d_moz, "%s\\Mozilla", roaming);
    snprintf(d_ghost, sizeof d_ghost, "%s\\OldGhostApp", roaming);
    snprintf(d_tmp, sizeof d_tmp, "%s\\Temp", local);
    snprintf(d_brave, sizeof d_brave, "%s\\BraveSoftware", local);
    snprintf(d_wid, sizeof d_wid, "%s\\UninstalledWidget", local);
    snprintf(d_wid_sub, sizeof d_wid_sub, "%s\\sub", d_wid);

    CHECK(_mkdir(d_ms) == 0);
    CHECK(_mkdir(d_wk) == 0);
    CHECK(_mkdir(d_moz) == 0);
    CHECK(_mkdir(d_ghost) == 0);
    CHECK(_mkdir(d_tmp) == 0);
    CHECK(_mkdir(d_brave) == 0);
    CHECK(_mkdir(d_wid) == 0);
    CHECK(_mkdir(d_wid_sub) == 0);

    char f_ms[620], f_ghost[620], f_wid1[620], f_wid2[640];
    snprintf(f_ms, sizeof f_ms, "%s\\sys.dat", d_ms);
    snprintf(f_ghost, sizeof f_ghost, "%s\\cache.bin", d_ghost);
    snprintf(f_wid1, sizeof f_wid1, "%s\\log.txt", d_wid);
    snprintf(f_wid2, sizeof f_wid2, "%s\\blob.bin", d_wid_sub);
    CHECK(write_bytes(f_ms, 900));
    CHECK(write_bytes(f_ghost, 500));
    CHECK(write_bytes(f_wid1, 300));
    CHECK(write_bytes(f_wid2, 1200));

    cleaner_leftovers_result res;
    cleaner_leftovers_result_init(&res);
    CHECK(cleaner_leftovers_scan_appdata_roots_sync(roaming, local, &apps, NULL, &res));
    CHECK(!res.cancelled);
    CHECK(res.count == 2);
    CHECK(res.total_bytes == 2000);
    CHECK(res.total_files == 3);

    /* Sorted by size descending: UninstalledWidget (1500, Local) then OldGhostApp (500, Roaming) */
    CHECK(cleaner_str_eq_ci(res.items[0].name, "UninstalledWidget"));
    CHECK(cleaner_str_eq_ci(res.items[0].location, "Local"));
    CHECK(res.items[0].size_bytes == 1500);
    CHECK(res.items[0].file_count == 2);
    CHECK(res.items[0].dir_count == 1);

    CHECK(cleaner_str_eq_ci(res.items[1].name, "OldGhostApp"));
    CHECK(cleaner_str_eq_ci(res.items[1].location, "Roaming"));
    CHECK(res.items[1].size_bytes == 500);
    CHECK(res.items[1].file_count == 1);

    cleaner_leftovers_result_free(&res);
    cleaner_installed_app_list_free(&apps);

    remove(f_ms);
    remove(f_ghost);
    remove(f_wid1);
    remove(f_wid2);
    _rmdir(d_wid_sub);
    _rmdir(d_wid);
    _rmdir(d_brave);
    _rmdir(d_tmp);
    _rmdir(d_ghost);
    _rmdir(d_moz);
    _rmdir(d_wk);
    _rmdir(d_ms);
    _rmdir(local);
    _rmdir(roaming);
    _rmdir(root);
}

static void test_leftovers_empty_folders_detection(void) {
    char temp_base[MAX_PATH] = { 0 };
    DWORD n = GetTempPathA(sizeof temp_base, temp_base);
    CHECK(n > 0 && n < sizeof temp_base);

    char root[512];
    snprintf(root, sizeof root, "%swinkit_empty_test_%d", temp_base, (int)_getpid());
    char d_leaf[544], d_tree[544], d_ta[580], d_tb[580], d_tb_deep[610];
    char d_hasfile[544], d_hasfile_empty[580], d_nonempty[544];
    snprintf(d_leaf, sizeof d_leaf, "%s\\EmptyLeaf", root);
    snprintf(d_tree, sizeof d_tree, "%s\\EmptyTree", root);
    snprintf(d_ta, sizeof d_ta, "%s\\NestedA", d_tree);
    snprintf(d_tb, sizeof d_tb, "%s\\NestedB", d_tree);
    snprintf(d_tb_deep, sizeof d_tb_deep, "%s\\DeepEmpty", d_tb);
    snprintf(d_hasfile, sizeof d_hasfile, "%s\\HasFile", root);
    snprintf(d_hasfile_empty, sizeof d_hasfile_empty, "%s\\EmptyInside", d_hasfile);
    snprintf(d_nonempty, sizeof d_nonempty, "%s\\NonEmpty", root);

    CHECK(_mkdir(root) == 0);
    CHECK(_mkdir(d_leaf) == 0);
    CHECK(_mkdir(d_tree) == 0);
    CHECK(_mkdir(d_ta) == 0);
    CHECK(_mkdir(d_tb) == 0);
    CHECK(_mkdir(d_tb_deep) == 0);
    CHECK(_mkdir(d_hasfile) == 0);
    CHECK(_mkdir(d_hasfile_empty) == 0);
    CHECK(_mkdir(d_nonempty) == 0);

    char f1[600], f2[600];
    snprintf(f1, sizeof f1, "%s\\keep.txt", d_hasfile);
    snprintf(f2, sizeof f2, "%s\\data.bin", d_nonempty);
    CHECK(write_bytes(f1, 16));
    CHECK(write_bytes(f2, 32));

    cleaner_leftovers_result res;
    cleaner_leftovers_result_init(&res);
    CHECK(cleaner_leftovers_scan_empty_dirs_sync(root, NULL, &res));
    CHECK(!res.cancelled);
    CHECK(res.count == 3);

    bool found_leaf = false, found_tree = false, found_inside = false;
    for (size_t i = 0; i < res.count; ++i) {
        CHECK(res.items[i].can_recycle);
        if (cleaner_str_eq_ci(res.items[i].full_path, d_leaf)) {
            found_leaf = true;
            CHECK(res.items[i].dir_count == 0);
        } else if (cleaner_str_eq_ci(res.items[i].full_path, d_tree)) {
            found_tree = true;
            CHECK(res.items[i].dir_count == 3);
        } else if (cleaner_str_eq_ci(res.items[i].full_path, d_hasfile_empty)) {
            found_inside = true;
            CHECK(res.items[i].dir_count == 0);
        }
    }
    CHECK(found_leaf);
    CHECK(found_tree);
    CHECK(found_inside);

    /* Async leftovers service round-trip for Empty Folders + live installed apps smoke test */
    cleaner_leftovers_service *lsvc = cleaner_leftovers_service_create();
    CHECK(lsvc != NULL);
    CHECK(cleaner_leftovers_service_request_empty_scan(lsvc, root));
    for (int iter = 0; iter < 200 && cleaner_leftovers_service_is_busy(lsvc); ++iter) {
        Sleep(15);
    }
    CHECK(!cleaner_leftovers_service_is_busy(lsvc));
    cleaner_leftovers_status lst;
    cleaner_leftovers_service_get_status(lsvc, &lst);
    CHECK(lst.scan_loaded);
    CHECK(lst.found_count == 3);
    CHECK(cleaner_leftovers_service_copy_result(lsvc, &res));
    CHECK(res.count == 3);
    cleaner_leftovers_service_destroy(lsvc);

    /* Live Windows installed-app collector smoke check */
    cleaner_installed_app_list live_apps;
    cleaner_installed_app_list_init(&live_apps);
    size_t live_cnt = cleaner_leftovers_collect_installed_apps(&live_apps);
    CHECK(live_cnt > 0);
    cleaner_installed_app_list_free(&live_apps);

    cleaner_leftovers_result_free(&res);

    remove(f1);
    remove(f2);
    _rmdir(d_nonempty);
    _rmdir(d_hasfile_empty);
    _rmdir(d_hasfile);
    _rmdir(d_tb_deep);
    _rmdir(d_tb);
    _rmdir(d_ta);
    _rmdir(d_tree);
    _rmdir(d_leaf);
    _rmdir(root);
}

static void test_cleaner_page_headless_render(void) {
    cleaner_page_state page;
    cleaner_page_init(&page, true);

    cui_ctx *ui = cui_create(NULL);
    CHECK(ui != NULL);
    cui_set_reduced_motion(ui, true);

    cleaner_service *saved_svc = page.service;
    cleaner_dupes_service *saved_dupes = page.dupes;
    cleaner_leftovers_service *saved_leftovers = page.leftovers;
    page.service = NULL;
    page.dupes = NULL;
    page.leftovers = NULL;

    /* Populate sample duplicate & leftover results to exercise loaded UI paths too */
    page.dupes_status.scan_loaded = true;
    page.dupes_result.group_count = 1;
    page.dupes_result.file_count = 2;
    page.dupes_result.total_wasted_bytes = 2048;
    page.dupes_result.total_scanned_files = 10;
    page.dupes_result.groups = calloc(1, sizeof(cleaner_dupe_group));
    page.dupes_result.files = calloc(2, sizeof(cleaner_dupe_file));
    CHECK(page.dupes_result.groups && page.dupes_result.files);
    page.dupes_result.groups[0].file_size = 2048;
    page.dupes_result.groups[0].wasted_bytes = 2048;
    snprintf(page.dupes_result.groups[0].sha256, sizeof page.dupes_result.groups[0].sha256,
             "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef");
    page.dupes_result.groups[0].first_file = 0;
    page.dupes_result.groups[0].file_count = 2;
    page.dupes_result.groups[0].expanded = true;
    snprintf(page.dupes_result.files[0].path, sizeof page.dupes_result.files[0].path, "C:\\Users\\Demo\\Downloads\\a.png");
    snprintf(page.dupes_result.files[0].name, sizeof page.dupes_result.files[0].name, "a.png");
    page.dupes_result.files[0].size_bytes = 2048;
    snprintf(page.dupes_result.files[0].modified_display, sizeof page.dupes_result.files[0].modified_display, "2026-01-01 12:00");
    page.dupes_result.files[0].can_recycle = true;
    snprintf(page.dupes_result.files[1].path, sizeof page.dupes_result.files[1].path, "C:\\Users\\Demo\\Downloads\\copy_a.png");
    snprintf(page.dupes_result.files[1].name, sizeof page.dupes_result.files[1].name, "copy_a.png");
    page.dupes_result.files[1].size_bytes = 2048;
    snprintf(page.dupes_result.files[1].modified_display, sizeof page.dupes_result.files[1].modified_display, "2026-01-02 12:00");
    page.dupes_result.files[1].selected = true;
    page.dupes_result.files[1].can_recycle = true;

    page.leftovers_appdata_loaded = true;
    page.leftovers_appdata_res.mode = CLEANER_LEFTOVER_MODE_APPDATA;
    page.leftovers_appdata_res.count = 1;
    page.leftovers_appdata_res.cap = 1;
    page.leftovers_appdata_res.total_bytes = 4096;
    page.leftovers_appdata_res.installed_apps_count = 42;
    page.leftovers_appdata_res.items = calloc(1, sizeof(cleaner_leftover_item));
    CHECK(page.leftovers_appdata_res.items != NULL);
    snprintf(page.leftovers_appdata_res.items[0].name, sizeof page.leftovers_appdata_res.items[0].name, "OldApp");
    snprintf(page.leftovers_appdata_res.items[0].full_path, sizeof page.leftovers_appdata_res.items[0].full_path, "C:\\Users\\Demo\\AppData\\Roaming\\OldApp");
    snprintf(page.leftovers_appdata_res.items[0].location, sizeof page.leftovers_appdata_res.items[0].location, "Roaming");
    page.leftovers_appdata_res.items[0].size_bytes = 4096;
    page.leftovers_appdata_res.items[0].file_count = 3;
    snprintf(page.leftovers_appdata_res.items[0].modified_display, sizeof page.leftovers_appdata_res.items[0].modified_display, "2025-11-10 09:30");
    page.leftovers_appdata_res.items[0].can_recycle = true;

    page.leftovers_empty_loaded = true;
    page.leftovers_empty_res.mode = CLEANER_LEFTOVER_MODE_EMPTY_DIRS;
    page.leftovers_empty_res.count = 1;
    page.leftovers_empty_res.cap = 1;
    page.leftovers_empty_res.items = calloc(1, sizeof(cleaner_leftover_item));
    CHECK(page.leftovers_empty_res.items != NULL);
    snprintf(page.leftovers_empty_res.items[0].name, sizeof page.leftovers_empty_res.items[0].name, "EmptyTree");
    snprintf(page.leftovers_empty_res.items[0].full_path, sizeof page.leftovers_empty_res.items[0].full_path, "C:\\Users\\Demo\\Downloads\\EmptyTree");
    page.leftovers_empty_res.items[0].dir_count = 2;
    snprintf(page.leftovers_empty_res.items[0].modified_display, sizeof page.leftovers_empty_res.items[0].modified_display, "2025-12-01 10:00");
    page.leftovers_empty_res.items[0].can_recycle = true;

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

            /* Exercise Empty Folders sub-mode of Leftovers tab too */
            page.active_tab = CLEANER_TAB_LEFTOVERS;
            page.leftover_mode = CLEANER_LEFTOVER_MODE_EMPTY_DIRS;
            cui_begin_frame(ui, 1.0f / 60.0f);
            cleaner_page_draw(&page, ui, NULL, widths[w] < 640.0f);
            cui_end_frame(ui);
            page.leftover_mode = CLEANER_LEFTOVER_MODE_APPDATA;

            /* Exercise Duplicates live progress & confirmation dialog */
            page.active_tab = CLEANER_TAB_DUPES;
            page.dupes_status.scan_busy = true;
            page.dupes_status.stage = CLEANER_DUPES_STAGE_FULL_HASH;
            page.dupes_status.progress = 0.5f;
            page.dupes_status.stage_done = 5;
            page.dupes_status.stage_total = 10;
            page.dupes_recycle_confirm_open = true;
            cui_begin_frame(ui, 1.0f / 60.0f);
            cleaner_page_draw(&page, ui, NULL, widths[w] < 640.0f);
            cui_end_frame(ui);
            page.dupes_status.scan_busy = false;
            page.dupes_recycle_confirm_open = false;

            /* Exercise Leftovers live progress & confirmation dialog */
            page.active_tab = CLEANER_TAB_LEFTOVERS;
            page.leftovers_status.scan_busy = true;
            page.leftovers_recycle_confirm_open = true;
            cui_begin_frame(ui, 1.0f / 60.0f);
            cleaner_page_draw(&page, ui, NULL, widths[w] < 640.0f);
            cui_end_frame(ui);
            page.leftovers_status.scan_busy = false;
            page.leftovers_recycle_confirm_open = false;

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
    page.dupes = saved_dupes;
    page.leftovers = saved_leftovers;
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
    test_dupes_filters_and_skipped_dirs();
    test_dupes_3stage_pipeline_and_presets();
    test_leftovers_appdata_allowlist_and_matching();
    test_leftovers_empty_folders_detection();
    test_cleaner_page_headless_render();
    if (failures > 0) {
        fprintf(stderr, "%d test(s) failed.\n", failures);
        return 1;
    }
    puts("All cleaner tests passed.");
    return 0;
}
