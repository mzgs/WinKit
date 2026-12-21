#include "winkit_common.h"
#include "winkit_history.h"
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

static void test_string_helpers(void) {
    CHECK(winkit_str_eq_ci("WinKit", "winkit"));
    CHECK(winkit_str_eq_ci("", ""));
    CHECK(winkit_str_eq_ci(NULL, ""));
    CHECK(winkit_str_eq_ci("", NULL));
    CHECK(winkit_str_eq_ci(NULL, NULL));
    CHECK(!winkit_str_eq_ci("WinKit", "WinKit2"));

    CHECK(winkit_str_contains_ci("Windows PowerShell", "power"));
    CHECK(winkit_str_contains_ci("Windows", ""));
    CHECK(winkit_str_contains_ci("Windows", NULL));
    CHECK(winkit_str_contains_ci("", ""));
    CHECK(!winkit_str_contains_ci("", "a"));
    CHECK(!winkit_str_contains_ci(NULL, "a"));
    CHECK(!winkit_str_contains_ci("abc", "abcd"));

    CHECK(winkit_str_cmp_ci("alpha", "ALPHA") == 0);
    CHECK(winkit_str_cmp_ci("alpha", "Beta") < 0);
    CHECK(winkit_str_cmp_ci("zeta", "Beta") > 0);
    CHECK(winkit_str_cmp_ci(NULL, "") == 0);

    CHECK(winkit_str_starts_with_ci("PCI\\VEN_8086", "pci\\"));
    CHECK(winkit_str_starts_with_ci("abc", ""));
    CHECK(!winkit_str_starts_with_ci("ab", "abc"));
    CHECK(!winkit_str_starts_with_ci(NULL, "a"));

    CHECK(winkit_str_ends_with_ci("nv_dispi.INF", ".inf"));
    CHECK(!winkit_str_ends_with_ci("inf", ".inf"));
    CHECK(!winkit_str_ends_with_ci(NULL, ".inf"));
}

static void test_byte_formatters(void) {
    char buf[64];

    /* WINKIT_BYTES_DEFAULT */
    winkit_format_bytes(0, WINKIT_BYTES_DEFAULT, buf, sizeof buf);
    CHECK(strcmp(buf, "0 B") == 0);
    winkit_format_bytes(1536, WINKIT_BYTES_DEFAULT, buf, sizeof buf);
    CHECK(strcmp(buf, "1.5 KB") == 0);
    winkit_format_bytes(5ULL * 1024ULL * 1024ULL, WINKIT_BYTES_DEFAULT, buf, sizeof buf);
    CHECK(strcmp(buf, "5.0 MB") == 0);
    winkit_format_bytes(256ULL * 1024ULL * 1024ULL, WINKIT_BYTES_DEFAULT, buf, sizeof buf);
    CHECK(strcmp(buf, "256 MB") == 0);

    /* WINKIT_BYTES_DASH_ZERO */
    winkit_format_bytes(0, WINKIT_BYTES_DASH_ZERO, buf, sizeof buf);
    CHECK(strcmp(buf, "\xE2\x80\x94") == 0);
    winkit_format_bytes(1536, WINKIT_BYTES_DASH_ZERO, buf, sizeof buf);
    CHECK(strcmp(buf, "1.5 KB") == 0);
    winkit_format_bytes(15ULL * 1024ULL * 1024ULL, WINKIT_BYTES_DASH_ZERO, buf, sizeof buf);
    CHECK(strcmp(buf, "15.0 MB") == 0);
    winkit_format_bytes(2ULL * 1024ULL * 1024ULL * 1024ULL, WINKIT_BYTES_DASH_ZERO, buf, sizeof buf);
    CHECK(strcmp(buf, "2.00 GB") == 0);

    /* WINKIT_BYTES_EXACT_WHOLE */
    winkit_format_bytes(0, WINKIT_BYTES_EXACT_WHOLE, buf, sizeof buf);
    CHECK(strcmp(buf, "0 B") == 0);
    winkit_format_bytes(512ULL * 1024ULL, WINKIT_BYTES_EXACT_WHOLE, buf, sizeof buf);
    CHECK(strcmp(buf, "512 KB") == 0);
    winkit_format_bytes(32ULL * 1024ULL * 1024ULL, WINKIT_BYTES_EXACT_WHOLE, buf, sizeof buf);
    CHECK(strcmp(buf, "32 MB") == 0);
    winkit_format_bytes(16ULL * 1024ULL * 1024ULL * 1024ULL, WINKIT_BYTES_EXACT_WHOLE, buf, sizeof buf);
    CHECK(strcmp(buf, "16.0 GB") == 0);
    winkit_format_bytes(2ULL * 1024ULL * 1024ULL * 1024ULL * 1024ULL, WINKIT_BYTES_EXACT_WHOLE, buf, sizeof buf);
    CHECK(strcmp(buf, "2.00 TB") == 0);

    /* WINKIT_BYTES_DECIMAL_DISK */
    winkit_format_bytes(0, WINKIT_BYTES_DECIMAL_DISK, buf, sizeof buf);
    CHECK(strcmp(buf, "\xE2\x80\x94") == 0);
    winkit_format_bytes(512000000000ULL, WINKIT_BYTES_DECIMAL_DISK, buf, sizeof buf);
    CHECK(strcmp(buf, "512 GB") == 0);
    winkit_format_bytes(1000000000000ULL, WINKIT_BYTES_DECIMAL_DISK, buf, sizeof buf);
    CHECK(strcmp(buf, "1.00 TB") == 0);

    /* Badge bytes */
    CHECK(!winkit_format_badge_bytes(512 * 1024, buf, sizeof buf));
    CHECK(winkit_format_badge_bytes(256ULL * 1024ULL * 1024ULL, buf, sizeof buf));
    CHECK(strcmp(buf, "256 MB") == 0);
    CHECK(winkit_format_badge_bytes(2ULL * 1024ULL * 1024ULL * 1024ULL, buf, sizeof buf));
    CHECK(strcmp(buf, "2.0 GB") == 0);
}

static void test_restore_point_cmd(void) {
    char cmd[512];
    CHECK(winkit_build_restore_point_cmd("WinKit System Tweaks", cmd, sizeof cmd));
    CHECK(strstr(cmd, "Checkpoint-Computer -Description 'WinKit System Tweaks' -RestorePointType MODIFY_SETTINGS") != NULL);

    CHECK(winkit_build_restore_point_cmd("WinKit Driver Update", cmd, sizeof cmd));
    CHECK(winkit_build_restore_point_cmd("WinKit Remove Bloat", cmd, sizeof cmd));

    /* Reject empty, too-long, or shell-injection payloads. */
    CHECK(!winkit_build_restore_point_cmd(NULL, cmd, sizeof cmd));
    CHECK(!winkit_build_restore_point_cmd("", cmd, sizeof cmd));
    CHECK(!winkit_build_restore_point_cmd("bad'; calc.exe; '", cmd, sizeof cmd));
    CHECK(!winkit_build_restore_point_cmd("bad\"quote", cmd, sizeof cmd));
    CHECK(!winkit_build_restore_point_cmd("bad$(whoami)", cmd, sizeof cmd));
    CHECK(!winkit_build_restore_point_cmd("line1\nline2", cmd, sizeof cmd));

    char tiny[32];
    CHECK(!winkit_build_restore_point_cmd("WinKit System Tweaks", tiny, sizeof tiny));
}

static void test_hashing(void) {
    char hex[130];
    const char *abc = "abc";
    CHECK(winkit_hash_buffer(abc, 3, WINKIT_HASH_MD5, hex, sizeof hex));
    CHECK(strcmp(hex, "900150983cd24fb0d6963f7d28e17f72") == 0);

    CHECK(winkit_hash_buffer(abc, 3, WINKIT_HASH_SHA1, hex, sizeof hex));
    CHECK(strcmp(hex, "a9993e364706816aba3e25717850c26c9cd0d89d") == 0);

    CHECK(winkit_hash_buffer(abc, 3, WINKIT_HASH_SHA256, hex, sizeof hex));
    CHECK(strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0);

    CHECK(winkit_hash_buffer(abc, 3, WINKIT_HASH_SHA512, hex, sizeof hex));
    CHECK(strncmp(hex, "ddaf35a193617abacc417349ae204131", 32) == 0);

    /* File hash test */
    const char *tmp = getenv("TEMP");
    if (!tmp || !tmp[0]) tmp = ".";
    char path[512];
    snprintf(path, sizeof path, "%s\\winkit_hash_test_%d.bin", tmp, (int)_getpid());
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    if (f) {
        fwrite("abc", 1, 3, f);
        fclose(f);
        float prog = 0.0f;
        char err[128] = "";
        CHECK(winkit_hash_file(path, WINKIT_HASH_SHA256, hex, sizeof hex, NULL, NULL, &prog, err, sizeof err));
        CHECK(strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0);
        CHECK(prog >= 0.99f);
        remove(path);
    }
}

static void test_msdm_and_sig(void) {
    uint8_t tbl[85];
    memset(tbl, 0, sizeof tbl);
    memcpy(tbl, "MSDM", 4);
    tbl[52] = 29;
    memcpy(tbl + 56, "ABCDE-12345-FGHIJ-67890-KLMNO", 29);

    char key[64] = "";
    CHECK(winkit_parse_msdm_table(tbl, sizeof tbl, key, sizeof key));
    CHECK(strcmp(key, "ABCDE-12345-FGHIJ-67890-KLMNO") == 0);

    tbl[0] = 'X';
    CHECK(!winkit_parse_msdm_table(tbl, sizeof tbl, key, sizeof key));

    /* Signature check on missing file */
    char signer[128] = "";
    CHECK(winkit_verify_file_signature("C:\\Windows\\NonExistent_WinKit_999.exe", signer, sizeof signer) == WINKIT_SIG_NOT_FOUND);

    /* Reboot check should return cleanly without crashing */
    char reason[128] = "";
    (void)winkit_is_reboot_pending(reason, sizeof reason);
}

static void test_history(void) {
    const char *tmp = getenv("TEMP");
    if (!tmp || !tmp[0]) tmp = ".";
    char dir[512];
    snprintf(dir, sizeof dir, "%s\\winkit_hist_test_%d", tmp, (int)_getpid());
    (void)_mkdir(dir);

    winkit_history_init(dir);
    winkit_history_clear();
    winkit_history_record("Tweak", "tweak", "Applied 3 tweaks", "Privacy preset", "tweak-backup.json", true);
    winkit_history_record("Cleaner", "cleaner", "Cleaned 2 targets", "Freed 128 MB", "", true);

    winkit_history_entry items[8];
    size_t total = 0;
    size_t got = winkit_history_snapshot(items, 8, &total);
    CHECK(total == 2);
    CHECK(got == 2);
    CHECK(strcmp(items[0].module, "Cleaner") == 0);
    CHECK(strcmp(items[1].module, "Tweak") == 0);

    /* Reload from disk and verify persistence */
    winkit_history_shutdown();
    winkit_history_init(dir);
    total = 0;
    got = winkit_history_snapshot(items, 8, &total);
    CHECK(total == 2);
    CHECK(got == 2);
    CHECK(strcmp(items[0].action, "Cleaned 2 targets") == 0);

    char *exported = winkit_history_export_json();
    CHECK(exported != NULL);
    CHECK(strstr(exported, "Applied 3 tweaks") != NULL);
    free(exported);

    winkit_history_clear();
    winkit_history_shutdown();

    char fpath[544];
    snprintf(fpath, sizeof fpath, "%s\\history.json", dir);
    remove(fpath);
    _rmdir(dir);
}

int main(void) {
    test_string_helpers();
    test_byte_formatters();
    test_restore_point_cmd();
    test_hashing();
    test_msdm_and_sig();
    test_history();
    if (failures > 0) {
        fprintf(stderr, "common_tests: %d failure(s)\n", failures);
        return 1;
    }
    printf("common_tests: all passed\n");
    return 0;
}
