#include "cleaner_model.h"
#include "cleaner_service.h"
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

int main(void) {
    test_path_safety_guards();
    test_wildcard_and_formatting();
    test_default_targets();
    test_sandbox_scan_dryrun_and_clean();
    if (failures > 0) {
        fprintf(stderr, "%d test(s) failed.\n", failures);
        return 1;
    }
    puts("All cleaner tests passed.");
    return 0;
}
