#include "platform.h"
#include "updater.h"
#include <direct.h>
#include <process.h>
#include <stdint.h>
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

static void test_valid_repo(void) {
    CHECK(app_updater_valid_repo("mzgs/WinKit"));
    CHECK(app_updater_valid_repo("owner_1/repo.name-2"));
    CHECK(!app_updater_valid_repo(NULL));
    CHECK(!app_updater_valid_repo(""));
    CHECK(!app_updater_valid_repo("noslash"));
    CHECK(!app_updater_valid_repo("/repo"));
    CHECK(!app_updater_valid_repo("owner/"));
    CHECK(!app_updater_valid_repo("a/b/c"));
    CHECK(!app_updater_valid_repo("owner/../repo"));
    CHECK(!app_updater_valid_repo("owner/repo..name"));
    CHECK(!app_updater_valid_repo("owner/repo with space"));
}

static void test_extract_release_tag(void) {
    char tag[64];

    CHECK(app_updater_extract_release_tag(
        "https://github.com/mzgs/WinKit/releases/tag/v0.1.5", tag, sizeof tag));
    CHECK(strcmp(tag, "v0.1.5") == 0);

    CHECK(app_updater_extract_release_tag(
        "https://github.com/mzgs/WinKit/releases/tag/v1.2.3-beta.1?foo=bar", tag, sizeof tag));
    CHECK(strcmp(tag, "v1.2.3-beta.1") == 0);

    CHECK(app_updater_extract_release_tag(
        "https://github.com/mzgs/WinKit/releases/tag/0.2.0#notes", tag, sizeof tag));
    CHECK(strcmp(tag, "0.2.0") == 0);

    CHECK(!app_updater_extract_release_tag(
        "https://github.com/mzgs/WinKit/releases", tag, sizeof tag));
    CHECK(!app_updater_extract_release_tag(
        "https://github.com/mzgs/WinKit/releases/tag/", tag, sizeof tag));
    CHECK(!app_updater_extract_release_tag(
        "https://github.com/mzgs/WinKit/releases/tag/..", tag, sizeof tag));
    CHECK(!app_updater_extract_release_tag(
        "https://github.com/mzgs/WinKit/releases/tag/v1.0%20bad", tag, sizeof tag));

    char tiny[4];
    CHECK(!app_updater_extract_release_tag(
        "https://github.com/mzgs/WinKit/releases/tag/v0.1.5", tiny, sizeof tiny));
}

static void test_compare_versions(void) {
    CHECK(app_updater_compare_versions("v0.1.5", "0.1.4") == 1);
    CHECK(app_updater_compare_versions("0.1.5", "0.1.4") == 1);
    CHECK(app_updater_compare_versions("0.2.0", "0.1.9") == 1);
    CHECK(app_updater_compare_versions("1.0.0", "0.99.99") == 1);
    CHECK(app_updater_compare_versions("0.10.0", "0.2.0") == 1);
    CHECK(app_updater_compare_versions("V1.2.3.4", "1.2.3.3") == 1);

    CHECK(app_updater_compare_versions("v0.1.4", "0.1.4") == 0);
    CHECK(app_updater_compare_versions("1.2", "1.2.0") == 0);
    CHECK(app_updater_compare_versions("1.2.0+build5", "1.2.0") == 0);

    CHECK(app_updater_compare_versions("v0.1.3", "0.1.4") == -1);
    CHECK(app_updater_compare_versions("0.1.5-rc.1", "0.1.5") == -1);
    CHECK(app_updater_compare_versions("0.1.5", "0.1.5-rc.1") == 1);
    CHECK(app_updater_compare_versions("0.2.0-rc.2", "0.2.0-rc.1") == 1);
    CHECK(app_updater_compare_versions("0.2.0-rc.1", "0.2.0-rc.2") == -1);
    CHECK(app_updater_compare_versions("0.2.0-rc.10", "0.2.0-rc.2") == 1);
    CHECK(app_updater_compare_versions("0.2.0-beta", "0.2.0-alpha.1") == 1);
    CHECK(app_updater_compare_versions("0.2.0-alpha.1", "0.2.0-alpha") == 1);
    CHECK(app_updater_compare_versions("0.2.0-alpha", "0.2.0-1") == 1);
    CHECK(app_updater_compare_versions("0.2.0-rc.1+build.2", "0.2.0-rc.1+build.1") == 0);

    CHECK(app_updater_compare_versions("", "0.1.4") == -2);
    CHECK(app_updater_compare_versions("invalid", "0.1.4") == -2);
    CHECK(app_updater_compare_versions("1", "0.1.4") == -2);
    CHECK(app_updater_compare_versions("1.2.3.4.5", "0.1.4") == -2);
    CHECK(app_updater_compare_versions("1.2.", "0.1.4") == -2);
    CHECK(app_updater_compare_versions("1.2.3-", "0.1.4") == -2);
    CHECK(app_updater_compare_versions("1.2.3-rc..1", "0.1.4") == -2);
    CHECK(app_updater_compare_versions("1.2.3-bad space", "0.1.4") == -2);
    CHECK(app_updater_compare_versions("1.2.3+", "0.1.4") == -2);
    CHECK(app_updater_compare_versions("1.2.3+a..b", "0.1.4") == -2);
}

static void test_check_due(void) {
    const int64_t day = APP_UPDATE_CHECK_INTERVAL_SEC;
    const int64_t base = 1700000000;

    CHECK(app_updater_check_due(0, base));
    CHECK(app_updater_check_due(-1, base));
    CHECK(!app_updater_check_due(base, base));
    CHECK(!app_updater_check_due(base, base + day - 1));
    CHECK(app_updater_check_due(base, base + day));
    CHECK(app_updater_check_due(base, base + day + 3600));
    /* Clock moved backwards should still allow checking. */
    CHECK(app_updater_check_due(base + 100, base));
}

static void test_lifecycle(void) {
    app_updater *u = app_updater_create("mzgs/WinKit", "0.1.0");
    CHECK(u != NULL);
    CHECK(!app_updater_is_busy(u));
    app_update_snapshot snap;
    app_updater_snapshot(u, &snap);
    CHECK(snap.state == APP_UPDATE_IDLE);
    app_updater_destroy(u);

    CHECK(app_updater_create("invalid-repo", "0.1.0") == NULL);
    CHECK(app_updater_create("mzgs/WinKit", "") == NULL);
}

static void test_asset_url(void) {
    char url[512];
    CHECK(app_updater_build_asset_url("mzgs/WinKit", "v0.1.5", "x64", url, sizeof url));
    CHECK(strcmp(url, "https://github.com/mzgs/WinKit/releases/download/v0.1.5/WinKit-v0.1.5-windows-x64.zip") == 0);

    CHECK(app_updater_build_asset_url("mzgs/WinKit", "v1.0.0-rc.1", "arm64", url, sizeof url));
    CHECK(strcmp(url, "https://github.com/mzgs/WinKit/releases/download/v1.0.0-rc.1/WinKit-v1.0.0-rc.1-windows-arm64.zip") == 0);

    CHECK(app_updater_build_asset_url("mzgs/WinKit", "v0.2.0", "x86", url, sizeof url));
    CHECK(strcmp(url, "https://github.com/mzgs/WinKit/releases/download/v0.2.0/WinKit-v0.2.0-windows-x86.zip") == 0);

    CHECK(!app_updater_build_asset_url("invalid", "v0.1.5", "x64", url, sizeof url));
    CHECK(!app_updater_build_asset_url("mzgs/WinKit", "../evil", "x64", url, sizeof url));
    CHECK(!app_updater_build_asset_url("mzgs/WinKit", "v0.1.5", "mips", url, sizeof url));

    char tiny[16];
    CHECK(!app_updater_build_asset_url("mzgs/WinKit", "v0.1.5", "x64", tiny, sizeof tiny));
}

static uint32_t test_crc32(const uint8_t *data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
        }
    }
    return ~crc;
}

static void put_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void put_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

/* Write a single-file stored (uncompressed) ZIP archive for deterministic offline testing. */
static bool write_single_file_zip(const char *zip_path, const char *entry_name,
                                  const uint8_t *payload, size_t payload_len) {
    FILE *f = fopen(zip_path, "wb");
    if (!f) return false;

    uint16_t nlen = (uint16_t)strlen(entry_name);
    uint32_t crc = test_crc32(payload, payload_len);
    uint32_t plen = (uint32_t)payload_len;

    uint8_t lfh[30] = { 0 };
    put_le32(lfh + 0, 0x04034B50u);
    put_le16(lfh + 4, 20);
    put_le32(lfh + 14, crc);
    put_le32(lfh + 18, plen);
    put_le32(lfh + 22, plen);
    put_le16(lfh + 26, nlen);

    uint32_t cd_offset = (uint32_t)(sizeof lfh + nlen + payload_len);
    uint8_t cdh[46] = { 0 };
    put_le32(cdh + 0, 0x02014B50u);
    put_le16(cdh + 4, 20);
    put_le16(cdh + 6, 20);
    put_le32(cdh + 16, crc);
    put_le32(cdh + 20, plen);
    put_le32(cdh + 24, plen);
    put_le16(cdh + 28, nlen);
    put_le32(cdh + 42, 0);

    uint32_t cd_size = (uint32_t)(sizeof cdh + nlen);
    uint8_t eocd[22] = { 0 };
    put_le32(eocd + 0, 0x06054B50u);
    put_le16(eocd + 8, 1);
    put_le16(eocd + 10, 1);
    put_le32(eocd + 12, cd_size);
    put_le32(eocd + 16, cd_offset);

    bool ok = fwrite(lfh, 1, sizeof lfh, f) == sizeof lfh &&
              fwrite(entry_name, 1, nlen, f) == nlen &&
              fwrite(payload, 1, payload_len, f) == payload_len &&
              fwrite(cdh, 1, sizeof cdh, f) == sizeof cdh &&
              fwrite(entry_name, 1, nlen, f) == nlen &&
              fwrite(eocd, 1, sizeof eocd, f) == sizeof eocd;
    if (fclose(f) != 0) ok = false;
    return ok;
}

static void make_mock_pe(uint8_t buf[128], const char *marker) {
    memset(buf, 0, 128);
    buf[0] = 'M';
    buf[1] = 'Z';
    put_le32(buf + 0x3C, 64);
    buf[64] = 'P';
    buf[65] = 'E';
    buf[66] = 0;
    buf[67] = 0;
    snprintf((char *)(buf + 80), 48, "%s", marker);
}

static bool always_abort_cb(void *user) {
    (void)user;
    return true;
}

static void test_self_update_archive_and_relaunch(void) {
    CHECK(app_updater_can_self_update());
    CHECK(!app_updater_relaunch(NULL, NULL, false));
    CHECK(!app_updater_relaunch("", NULL, false));
    CHECK(!app_updater_relaunch("C:\\nonexistent_winkit_path\\winkit.exe", NULL, false));

    const char *tmp = getenv("TEMP");
    if (!tmp || !tmp[0]) tmp = getenv("TMP");
    if (!tmp || !tmp[0]) tmp = ".";

    char dir[512], target_exe[600], old_exe[620], good_zip[600], bad_pe_zip[600], corrupt_zip[600];
    snprintf(dir, sizeof dir, "%s\\winkit_upd_test_%d", tmp, (int)_getpid());
    (void)_mkdir(dir);
    snprintf(target_exe, sizeof target_exe, "%s\\winkit.exe", dir);
    snprintf(old_exe, sizeof old_exe, "%s\\winkit.exe.old", dir);
    snprintf(good_zip, sizeof good_zip, "%s\\good.zip", dir);
    snprintf(bad_pe_zip, sizeof bad_pe_zip, "%s\\bad_pe.zip", dir);
    snprintf(corrupt_zip, sizeof corrupt_zip, "%s\\corrupt.zip", dir);

    uint8_t old_pe[128], new_pe[128];
    make_mock_pe(old_pe, "OLD_BUILD_010");
    make_mock_pe(new_pe, "NEW_BUILD_020");

    FILE *f = fopen(target_exe, "wb");
    CHECK(f != NULL);
    if (f) {
        CHECK(fwrite(old_pe, 1, sizeof old_pe, f) == sizeof old_pe);
        fclose(f);
    }

    CHECK(write_single_file_zip(good_zip, "winkit.exe", new_pe, sizeof new_pe));

    /* Abort cancels cleanly without modifying target_exe. */
    char err[256] = "";
    CHECK(!app_updater_install_archive(good_zip, target_exe, always_abort_cb, NULL, err, sizeof err));
    CHECK(err[0] != '\0');

    /* Invalid (non-PE) payload inside zip is rejected safely. */
    const uint8_t not_pe[] = "not a real windows executable at all, just text payload!";
    CHECK(write_single_file_zip(bad_pe_zip, "winkit.exe", not_pe, sizeof not_pe));
    err[0] = '\0';
    CHECK(!app_updater_install_archive(bad_pe_zip, target_exe, NULL, NULL, err, sizeof err));
    CHECK(strstr(err, "executable") != NULL);

    /* Corrupt zip is rejected safely. */
    f = fopen(corrupt_zip, "wb");
    CHECK(f != NULL);
    if (f) {
        fputs("not a zip", f);
        fclose(f);
    }
    err[0] = '\0';
    CHECK(!app_updater_install_archive(corrupt_zip, target_exe, NULL, NULL, err, sizeof err));

    /* Original binary must still be intact after failed attempts. */
    uint8_t check_buf[128] = { 0 };
    f = fopen(target_exe, "rb");
    CHECK(f != NULL);
    if (f) {
        CHECK(fread(check_buf, 1, sizeof check_buf, f) == sizeof check_buf);
        fclose(f);
    }
    CHECK(memcmp(check_buf, old_pe, sizeof old_pe) == 0);

    /* Valid archive atomically replaces target_exe and cleans up .old. */
    err[0] = '\0';
    CHECK(app_updater_install_archive(good_zip, target_exe, NULL, NULL, err, sizeof err));
    f = fopen(target_exe, "rb");
    CHECK(f != NULL);
    if (f) {
        memset(check_buf, 0, sizeof check_buf);
        CHECK(fread(check_buf, 1, sizeof check_buf, f) == sizeof check_buf);
        fclose(f);
    }
    CHECK(memcmp(check_buf, new_pe, sizeof new_pe) == 0);
    f = fopen(old_exe, "rb");
    CHECK(f == NULL);
    if (f) fclose(f);

    /* Nested directory archive (e.g. WinKit/winkit.exe) is also located and swapped. */
    uint8_t nested_pe[128];
    make_mock_pe(nested_pe, "NESTED_BUILD_030");
    CHECK(write_single_file_zip(good_zip, "WinKit/winkit.exe", nested_pe, sizeof nested_pe));
    err[0] = '\0';
    CHECK(app_updater_install_archive(good_zip, target_exe, NULL, NULL, err, sizeof err));
    f = fopen(target_exe, "rb");
    CHECK(f != NULL);
    if (f) {
        memset(check_buf, 0, sizeof check_buf);
        CHECK(fread(check_buf, 1, sizeof check_buf, f) == sizeof check_buf);
        fclose(f);
    }
    CHECK(memcmp(check_buf, nested_pe, sizeof nested_pe) == 0);

    remove(target_exe);
    remove(old_exe);
    remove(good_zip);
    remove(bad_pe_zip);
    remove(corrupt_zip);
    _rmdir(dir);
}

int main(void) {
    test_valid_repo();
    test_extract_release_tag();
    test_compare_versions();
    test_check_due();
    test_lifecycle();
    test_asset_url();
    test_self_update_archive_and_relaunch();
    if (failures > 0) {
        fprintf(stderr, "%d test(s) failed\n", failures);
        return 1;
    }
    printf("updater_tests: all passed\n");
    return 0;
}
