#include "winkit_common.h"
#include <stdio.h>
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

int main(void) {
    test_string_helpers();
    test_byte_formatters();
    test_restore_point_cmd();
    if (failures > 0) {
        fprintf(stderr, "common_tests: %d failure(s)\n", failures);
        return 1;
    }
    printf("common_tests: all passed\n");
    return 0;
}
