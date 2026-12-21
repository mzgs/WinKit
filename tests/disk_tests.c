#include "disk_model.h"
#include "disk_virus.h"
#include "disk_smart.h"
#include "disk_bench.h"
#include "disk_service.h"
#include "disk_page.h"
#include "winkit_common.h"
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

static void test_disk_classification_and_labels(void) {
    CHECK(disk_classify_device("NVMe", false) == DISK_CAT_INTERNAL);
    CHECK(disk_classify_device("SATA", false) == DISK_CAT_INTERNAL);
    CHECK(disk_classify_device("SAS", false) == DISK_CAT_INTERNAL);
    CHECK(disk_classify_device("RAID", false) == DISK_CAT_INTERNAL);

    /* External USB HDD / SSD enclosures report BusTypeUsb + fixed media */
    CHECK(disk_classify_device("USB", false) == DISK_CAT_EXTERNAL_DRIVE);
    CHECK(disk_classify_device("FireWire", false) == DISK_CAT_EXTERNAL_DRIVE);

    /* USB flash sticks & SD/MMC cards */
    CHECK(disk_classify_device("USB", true) == DISK_CAT_USB_REMOVABLE);
    CHECK(disk_classify_device("SD", false) == DISK_CAT_USB_REMOVABLE);
    CHECK(disk_classify_device("MMC", false) == DISK_CAT_USB_REMOVABLE);
    CHECK(disk_classify_device("Unknown", true) == DISK_CAT_USB_REMOVABLE);

    /* Virtual disks */
    CHECK(disk_classify_device("Virtual", false) == DISK_CAT_VIRTUAL);
    CHECK(disk_classify_device("Storage Spaces", false) == DISK_CAT_VIRTUAL);
    CHECK(disk_classify_device("iSCSI", false) == DISK_CAT_VIRTUAL);

    /* String sanitizer */
    char noisy[64] = "  SanDisk\t Ultra   USB\x07 3.0   ";
    disk_trim_and_sanitize(noisy);
    CHECK(strcmp(noisy, "SanDisk Ultra USB 3.0") == 0);
}

static void test_wipe_method_catalog(void) {
    CHECK(disk_wipe_method_count() == DISK_WIPE_METHOD_COUNT);
    CHECK(disk_wipe_method_get(DISK_WIPE_METHOD_COUNT) == NULL);

    const disk_wipe_method_def *z = disk_wipe_method_get(DISK_WIPE_ZERO_1PASS);
    CHECK(z != NULL && z->pass_count == 1 && z->passes[0].kind == DISK_PASS_ZERO && !z->recommends_hdd_only);

    const disk_wipe_method_def *r = disk_wipe_method_get(DISK_WIPE_RANDOM_1PASS);
    CHECK(r != NULL && r->pass_count == 1 && r->passes[0].kind == DISK_PASS_RANDOM && !r->recommends_hdd_only);

    const disk_wipe_method_def *d3 = disk_wipe_method_get(DISK_WIPE_DOD_3PASS);
    CHECK(d3 != NULL && d3->pass_count == 3 && d3->recommends_hdd_only);
    CHECK(d3->passes[0].kind == DISK_PASS_ZERO);
    CHECK(d3->passes[1].kind == DISK_PASS_ONES);
    CHECK(d3->passes[2].kind == DISK_PASS_RANDOM);

    const disk_wipe_method_def *d7 = disk_wipe_method_get(DISK_WIPE_DOD_7PASS);
    CHECK(d7 != NULL && d7->pass_count == 7 && d7->recommends_hdd_only);
    CHECK(d7->passes[3].kind == DISK_PASS_BYTE && d7->passes[3].byte_value == 0x96);
    CHECK(d7->passes[6].kind == DISK_PASS_RANDOM);
}

static void test_safety_guards_and_validation(void) {
    char reason[192];

    disk_drive_info usb;
    memset(&usb, 0, sizeof usb);
    usb.disk_index = 2;
    usb.category = DISK_CAT_USB_REMOVABLE;
    usb.size_bytes = 32ULL * 1024ULL * 1024ULL * 1024ULL;
    CHECK(disk_can_wipe_entire_disk(&usb, 0, reason, sizeof reason));

    /* System disk MUST be hard-blocked */
    disk_drive_info sys = usb;
    sys.disk_index = 0;
    sys.is_system_disk = true;
    CHECK(!disk_can_wipe_entire_disk(&sys, 0, reason, sizeof reason));
    CHECK(reason[0] != '\0');

    /* Matching system_disk_index blocks even if flag wasn't set */
    disk_drive_info sys2 = usb;
    sys2.disk_index = 1;
    CHECK(!disk_can_wipe_entire_disk(&sys2, 1, reason, sizeof reason));

    /* Conservative lock: if system_disk_index unknown (-1), Disk 0 is still blocked */
    disk_drive_info d0 = usb;
    d0.disk_index = 0;
    CHECK(!disk_can_wipe_entire_disk(&d0, -1, reason, sizeof reason));

    /* WinKit host disk, pagefile disk, read-only disk, 0-byte disk blocked */
    disk_drive_info wk = usb;
    wk.hosts_winkit = true;
    CHECK(!disk_can_wipe_entire_disk(&wk, 0, reason, sizeof reason));

    disk_drive_info pf = usb;
    pf.has_pagefile = true;
    CHECK(!disk_can_wipe_entire_disk(&pf, 0, reason, sizeof reason));

    disk_drive_info ro = usb;
    ro.is_read_only = true;
    CHECK(!disk_can_wipe_entire_disk(&ro, 0, reason, sizeof reason));

    disk_drive_info empty = usb;
    empty.size_bytes = 0;
    CHECK(!disk_can_wipe_entire_disk(&empty, 0, reason, sizeof reason));

    /* Free space guards */
    disk_volume_info vol;
    memset(&vol, 0, sizeof vol);
    snprintf(vol.root_path, sizeof vol.root_path, "C:\\");
    vol.is_system_volume = true;
    vol.total_bytes = 500ULL * 1024ULL * 1024ULL * 1024ULL;
    vol.free_bytes = 10ULL * 1024ULL * 1024ULL * 1024ULL;
    CHECK(disk_can_wipe_free_space(&vol, reason, sizeof reason));

    vol.free_bytes = 32ULL * 1024ULL * 1024ULL; /* Below 64 MiB safety floor on C: */
    CHECK(!disk_can_wipe_free_space(&vol, reason, sizeof reason));

    vol.free_bytes = 10ULL * 1024ULL * 1024ULL * 1024ULL;
    vol.is_read_only = true;
    CHECK(!disk_can_wipe_free_space(&vol, reason, sizeof reason));

    /* Confirmation phrase matching */
    char phrase[32];
    disk_wipe_expected_confirm_phrase(2, phrase, sizeof phrase);
    CHECK(strcmp(phrase, "WIPE DISK 2") == 0);
    CHECK(disk_wipe_confirm_matches(2, "WIPE DISK 2"));
    CHECK(disk_wipe_confirm_matches(2, "  wipe disk 2  "));
    CHECK(!disk_wipe_confirm_matches(2, "WIPE DISK 1"));
    CHECK(!disk_wipe_confirm_matches(2, "WIPE DISK"));
    CHECK(!disk_wipe_confirm_matches(2, ""));

    /* Volume label sanitization (blocks injection chars & length overflow) */
    CHECK(disk_is_valid_volume_label("", DISK_FS_EXFAT));
    CHECK(disk_is_valid_volume_label("WIPED", DISK_FS_EXFAT));
    CHECK(disk_is_valid_volume_label("USB_BACKUP1", DISK_FS_EXFAT));
    CHECK(!disk_is_valid_volume_label("TOO_LONG_EXFAT_LABEL", DISK_FS_EXFAT));
    CHECK(disk_is_valid_volume_label("Longer NTFS Label OK", DISK_FS_NTFS));
    CHECK(!disk_is_valid_volume_label("BAD\"QUOTE", DISK_FS_NTFS));
    CHECK(!disk_is_valid_volume_label("BAD;CMD", DISK_FS_NTFS));
    CHECK(!disk_is_valid_volume_label("BAD\nLINE", DISK_FS_NTFS));

    /* Filesystem & partition style capacity checks */
    CHECK(disk_fs_supports_capacity(DISK_FS_FAT32, 32ULL * 1024ULL * 1024ULL * 1024ULL));
    CHECK(!disk_fs_supports_capacity(DISK_FS_FAT32, 64ULL * 1024ULL * 1024ULL * 1024ULL));
    CHECK(disk_fs_supports_capacity(DISK_FS_EXFAT, 4096ULL * 1024ULL * 1024ULL * 1024ULL));
    CHECK(disk_fs_supports_capacity(DISK_FS_NTFS, 4096ULL * 1024ULL * 1024ULL * 1024ULL));
    CHECK(disk_part_style_supports_capacity(false, 32ULL * 1024ULL * 1024ULL * 1024ULL));
    CHECK(disk_part_style_supports_capacity(false, 2ULL * 1024ULL * 1024ULL * 1024ULL * 1024ULL));
    CHECK(!disk_part_style_supports_capacity(false, 5ULL * 1000ULL * 1000ULL * 1000ULL * 1000ULL));
    CHECK(disk_part_style_supports_capacity(true, 5ULL * 1000ULL * 1000ULL * 1000ULL * 1000ULL));

    /* Reduced capacity / multi-partition USB detection */
    {
        uint64_t missing = 0;

        /* 1. Healthy 32 GB USB with 31.8 GB mounted -> NO issue */
        disk_drive_info healthy;
        memset(&healthy, 0, sizeof healthy);
        healthy.disk_index = 2;
        healthy.category = DISK_CAT_USB_REMOVABLE;
        healthy.size_bytes = 32ULL * 1000ULL * 1000ULL * 1000ULL;
        healthy.partition_count = 1;
        healthy.volume_count = 1;
        healthy.volumes[0].total_bytes = 31800ULL * 1000ULL * 1000ULL;
        CHECK(!disk_has_capacity_issue(&healthy, &missing));

        /* 2. Bootable ISO USB: 32 GB physical, only 4 MB mounted -> FLAGGED */
        disk_drive_info shrunk = healthy;
        shrunk.volumes[0].total_bytes = 4ULL * 1024ULL * 1024ULL;
        CHECK(disk_has_capacity_issue(&shrunk, &missing));
        CHECK(missing > 31ULL * 1000ULL * 1000ULL * 1000ULL);

        /* 3. RAW / Linux-only USB with 0 mounted Windows volumes -> FLAGGED */
        disk_drive_info raw = healthy;
        raw.volume_count = 0;
        CHECK(disk_has_capacity_issue(&raw, &missing));
        CHECK(missing == raw.size_bytes);

        /* 4. Multi-partition USB stick -> FLAGGED */
        disk_drive_info multi = healthy;
        multi.partition_count = 2;
        CHECK(disk_has_capacity_issue(&multi, &missing));

        /* 5. System OS disk with dual-boot/BootCamp partitions -> NEVER flagged */
        disk_drive_info sys_dual = shrunk;
        sys_dual.category = DISK_CAT_INTERNAL;
        sys_dual.is_system_disk = true;
        CHECK(!disk_has_capacity_issue(&sys_dual, &missing));
    }

    /* Speed & ETA formatting */
    char fmt[32];
    disk_format_speed(150.0 * 1024.0 * 1024.0, fmt, sizeof fmt);
    CHECK(strcmp(fmt, "150.0 MB/s") == 0);
    disk_format_eta(3665.0, fmt, sizeof fmt);
    CHECK(strcmp(fmt, "1h 01m 05s") == 0);
    disk_format_eta(42.0, fmt, sizeof fmt);
    CHECK(strcmp(fmt, "42s") == 0);
}

static bool write_secret_file(const char *path, size_t total_bytes, const char *secret) {
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    size_t slen = strlen(secret);
    size_t written = 0;
    while (written < total_bytes) {
        size_t take = total_bytes - written;
        if (take > slen) take = slen;
        if (fwrite(secret, 1, take, f) != take) {
            fclose(f);
            return false;
        }
        written += take;
    }
    return fclose(f) == 0;
}

static bool file_contains_bytes(const char *path, const char *needle) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) {
        fclose(f);
        return false;
    }
    uint8_t *buf = malloc((size_t)sz);
    if (!buf) {
        fclose(f);
        return false;
    }
    size_t got = fread(buf, 1, (size_t)sz, f);
    fclose(f);

    size_t nlen = strlen(needle);
    bool found = false;
    if (got >= nlen) {
        for (size_t i = 0; i <= got - nlen; ++i) {
            if (memcmp(buf + i, needle, nlen) == 0) {
                found = true;
                break;
            }
        }
    }
    free(buf);
    return found;
}

static void test_sandbox_raw_overwrite_and_verify(void) {
    char temp_base[MAX_PATH] = { 0 };
    DWORD n = GetTempPathA(sizeof temp_base, temp_base);
    CHECK(n > 0 && n < sizeof temp_base);

    char img_path[512];
    snprintf(img_path, sizeof img_path, "%swinkit_wipe_img_%d.bin", temp_base, (int)_getpid());
    const size_t img_size = 512 * 1024; /* 512 KiB */
    const char *secret = "TOP_SECRET_USER_DATA_MUST_NOT_BE_RECOVERABLE_987654321";

    /* 1. Zero Fill (1 Pass) + Verify */
    CHECK(write_secret_file(img_path, img_size, secret));
    CHECK(file_contains_bytes(img_path, secret));

    uint64_t written = 0;
    bool verified = false;
    char err[256] = { 0 };
    CHECK(disk_wipe_test_file(img_path, img_size, 512, DISK_WIPE_ZERO_1PASS, true,
                              NULL, &written, &verified, err, sizeof err));
    CHECK(written == img_size);
    CHECK(verified);
    CHECK(!file_contains_bytes(img_path, secret));

    /* Confirm every byte is 0x00 */
    {
        FILE *f = fopen(img_path, "rb");
        CHECK(f != NULL);
        if (f) {
            uint8_t chunk[4096];
            size_t got;
            bool all_zero = true;
            while ((got = fread(chunk, 1, sizeof chunk, f)) > 0) {
                for (size_t i = 0; i < got; ++i) {
                    if (chunk[i] != 0) { all_zero = false; break; }
                }
                if (!all_zero) break;
            }
            fclose(f);
            CHECK(all_zero);
        }
    }

    /* 2. Cryptographic Random (1 Pass) + Verify */
    CHECK(write_secret_file(img_path, img_size, secret));
    CHECK(disk_wipe_test_file(img_path, img_size, 512, DISK_WIPE_RANDOM_1PASS, true,
                              NULL, &written, &verified, err, sizeof err));
    CHECK(written == img_size);
    CHECK(verified);
    CHECK(!file_contains_bytes(img_path, secret));

    /* Verify randomness (should see nearly all 256 byte values in 512 KiB) */
    {
        FILE *f = fopen(img_path, "rb");
        CHECK(f != NULL);
        if (f) {
            bool seen[256] = { 0 };
            uint8_t chunk[4096];
            size_t got;
            while ((got = fread(chunk, 1, sizeof chunk, f)) > 0) {
                for (size_t i = 0; i < got; ++i) seen[chunk[i]] = true;
            }
            fclose(f);
            int distinct = 0;
            for (int b = 0; b < 256; ++b) if (seen[b]) distinct++;
            CHECK(distinct == 256);
        }
    }

    /* 3. DoD 5220.22-M (3 Passes) + Verify */
    CHECK(write_secret_file(img_path, img_size, secret));
    CHECK(disk_wipe_test_file(img_path, img_size, 512, DISK_WIPE_DOD_3PASS, true,
                              NULL, &written, &verified, err, sizeof err));
    CHECK(written == (uint64_t)img_size * 3ULL);
    CHECK(verified);
    CHECK(!file_contains_bytes(img_path, secret));

    /* 4. Cancellation aborts immediately */
    volatile bool cancel = true;
    CHECK(!disk_wipe_test_file(img_path, img_size, 512, DISK_WIPE_ZERO_1PASS, false,
                               &cancel, &written, &verified, err, sizeof err));
    CHECK(written == 0);

    DeleteFileA(img_path);

    /* 5. Fix Capacity layout clear zeroes first 4 MiB & last 1 MiB cleanly */
    {
        char fix_img[512];
        snprintf(fix_img, sizeof fix_img, "%swinkit_fix_layout_%d.bin", temp_base, (int)_getpid());
        const size_t total_sz = 6 * 1024 * 1024; /* 6 MiB: 4 MiB head + 1 MiB middle + 1 MiB tail */
        FILE *f = fopen(fix_img, "wb");
        CHECK(f != NULL);
        if (f) {
            uint8_t fill[65536];
            memset(fill, 0xA5, sizeof fill);
            for (size_t off = 0; off < total_sz; off += sizeof fill) {
                CHECK(fwrite(fill, 1, sizeof fill, f) == sizeof fill);
            }
            fclose(f);
        }

        CHECK(disk_clear_layout_test_file(fix_img, total_sz, 512, err, sizeof err));

        f = fopen(fix_img, "rb");
        CHECK(f != NULL);
        if (f) {
            uint8_t *verify_buf = malloc(total_sz);
            CHECK(verify_buf != NULL);
            if (verify_buf) {
                CHECK(fread(verify_buf, 1, total_sz, f) == total_sz);
                bool head_zero = true, mid_untouched = true, tail_zero = true;
                for (size_t i = 0; i < 4 * 1024 * 1024; ++i) {
                    if (verify_buf[i] != 0x00) { head_zero = false; break; }
                }
                for (size_t i = 4 * 1024 * 1024; i < 5 * 1024 * 1024; ++i) {
                    if (verify_buf[i] != 0xA5) { mid_untouched = false; break; }
                }
                for (size_t i = 5 * 1024 * 1024; i < total_sz; ++i) {
                    if (verify_buf[i] != 0x00) { tail_zero = false; break; }
                }
                CHECK(head_zero);
                CHECK(mid_untouched);
                CHECK(tail_zero);
                free(verify_buf);
            }
            fclose(f);
        }
        DeleteFileA(fix_img);
    }
}

static void test_sandbox_free_space_shred(void) {
    char temp_base[MAX_PATH] = { 0 };
    DWORD n = GetTempPathA(sizeof temp_base, temp_base);
    CHECK(n > 0 && n < sizeof temp_base);

    char sandbox[512];
    snprintf(sandbox, sizeof sandbox, "%swinkit_freespace_test_%d", temp_base, (int)_getpid());
    CHECK(_mkdir(sandbox) == 0);

    uint64_t written = 0;
    char err[256] = { 0 };
    const uint64_t bound = 256ULL * 1024ULL;
    CHECK(disk_wipe_free_space_bounded(sandbox, bound, DISK_WIPE_DOD_3PASS, true,
                                       NULL, &written, err, sizeof err));
    CHECK(written == bound * 3ULL);

    /* Ensure all temporary wipe files & directories were completely cleaned up */
    char pattern[544];
    snprintf(pattern, sizeof pattern, "%s\\*", sandbox);
    WIN32_FIND_DATAA fd;
    HANDLE hf = FindFirstFileA(pattern, &fd);
    int leftover = 0;
    if (hf != INVALID_HANDLE_VALUE) {
        do {
            if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
            leftover++;
        } while (FindNextFileA(hf, &fd));
        FindClose(hf);
    }
    CHECK(leftover == 0);
    _rmdir(sandbox);
}

static void test_usb_virus_rules_and_sandbox_clean(void) {
    char reason[192];

    /* Volume root guard: never allow scanning C:\ (system drive) */
    CHECK(!disk_virus_is_safe_volume_root("C:\\", 'C'));
    CHECK(!disk_virus_is_safe_volume_root("c:", 'C'));
    CHECK(!disk_virus_is_safe_volume_root("\\\\server\\share", 'C'));
    CHECK(!disk_virus_is_safe_volume_root("", 'C'));
    CHECK(disk_virus_is_safe_volume_root("E:\\", 'C'));
    CHECK(disk_virus_is_safe_volume_root("F:", 'C'));

    /* autorun.inf inspection: malicious vs benign icon-only */
    CHECK(disk_virus_inspect_autorun_content("[autorun]\r\nopen=worm.vbs\r\n", reason, sizeof reason));
    CHECK(disk_virus_inspect_autorun_content("[AutoRun]\nShellExecute=launch.exe\n", reason, sizeof reason));
    CHECK(disk_virus_inspect_autorun_content("[autorun]\nshell\\open\\command=cmd.exe /c a.bat\n", reason, sizeof reason));
    CHECK(!disk_virus_inspect_autorun_content("[autorun]\nicon=drive.ico\nlabel=My USB\n", reason, sizeof reason));

    /* Malicious .lnk shortcut inspection */
    CHECK(disk_virus_is_malicious_lnk_target("C:\\Windows\\System32\\cmd.exe", "/c start hidden.vbs", reason, sizeof reason));
    CHECK(disk_virus_is_malicious_lnk_target("C:\\Windows\\System32\\wscript.exe", "worm.vbe", reason, sizeof reason));
    CHECK(disk_virus_is_malicious_lnk_target("E:\\payload.vbs", "", reason, sizeof reason));
    CHECK(disk_virus_is_malicious_lnk_target("C:\\Windows\\System32\\explorer.exe", "powershell -enc AAA", reason, sizeof reason));
    CHECK(!disk_virus_is_malicious_lnk_target("E:\\Docs\\Report.pdf", "", reason, sizeof reason));
    CHECK(!disk_virus_is_malicious_lnk_target("C:\\Program Files\\App\\app.exe", "--open", reason, sizeof reason));

    /* Double extension & known worm names */
    CHECK(disk_virus_has_double_extension("Invoice.pdf.exe"));
    CHECK(disk_virus_has_double_extension("IMG_2026.jpg.vbs"));
    CHECK(disk_virus_has_double_extension("Report.docx   .scr"));
    CHECK(disk_virus_has_double_extension("Thumbs.db.exe"));
    CHECK(!disk_virus_has_double_extension("backup.2026.zip"));
    CHECK(!disk_virus_has_double_extension("setup.exe"));
    CHECK(!disk_virus_has_double_extension("notes.txt"));

    CHECK(disk_virus_is_known_worm_name("New Folder.exe"));
    CHECK(disk_virus_is_known_worm_name("svchost.exe"));
    CHECK(disk_virus_is_known_worm_name("RECYCLER.exe"));
    CHECK(!disk_virus_is_known_worm_name("MyAppInstaller.exe"));

    CHECK(disk_virus_is_system_metadata_name("System Volume Information"));
    CHECK(disk_virus_is_system_metadata_name("$RECYCLE.BIN"));
    CHECK(disk_virus_is_system_metadata_name(".Trashes"));
    CHECK(!disk_virus_is_system_metadata_name("Photos"));

    /* End-to-end sandbox infected USB scan, clean, and user-file unhide */
    char temp_base[MAX_PATH] = { 0 };
    DWORD n = GetTempPathA(sizeof temp_base, temp_base);
    CHECK(n > 0 && n < sizeof temp_base);

    char sandbox[512];
    snprintf(sandbox, sizeof sandbox, "%swinkit_usb_virus_test_%d", temp_base, (int)_getpid());
    CHECK(_mkdir(sandbox) == 0);

    char photos_dir[560], sysvol_dir[560];
    snprintf(photos_dir, sizeof photos_dir, "%s\\Photos", sandbox);
    snprintf(sysvol_dir, sizeof sysvol_dir, "%s\\System Volume Information", sandbox);
    CHECK(_mkdir(photos_dir) == 0);
    CHECK(_mkdir(sysvol_dir) == 0);
    SetFileAttributesA(photos_dir, FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM);
    SetFileAttributesA(sysvol_dir, FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM);

    char f_autorun[560], f_clone[560], f_dbl[560], f_vbs[560], f_user_hid[560], f_user_vis[560], f_photo[590];
    snprintf(f_autorun, sizeof f_autorun, "%s\\autorun.inf", sandbox);
    snprintf(f_clone, sizeof f_clone, "%s\\Photos.exe", sandbox);
    snprintf(f_dbl, sizeof f_dbl, "%s\\Resume.pdf.vbs", sandbox);
    snprintf(f_vbs, sizeof f_vbs, "%s\\dropper.vbs", sandbox);
    snprintf(f_user_hid, sizeof f_user_hid, "%s\\taxes.pdf", sandbox);
    snprintf(f_user_vis, sizeof f_user_vis, "%s\\notes.txt", sandbox);
    snprintf(f_photo, sizeof f_photo, "%s\\vacation.jpg", photos_dir);

    CHECK(write_secret_file(f_autorun, 32, "[autorun]\r\nopen=dropper.vbs\r\n"));
    CHECK(write_secret_file(f_clone, 64, "MZ_FAKE_CLONE"));
    CHECK(write_secret_file(f_dbl, 32, "WScript.Echo 1"));
    CHECK(write_secret_file(f_vbs, 32, "WScript.Echo 2"));
    CHECK(write_secret_file(f_user_hid, 64, "%PDF-1.7 REAL USER FILE"));
    CHECK(write_secret_file(f_user_vis, 32, "hello world"));
    CHECK(write_secret_file(f_photo, 32, "JPEGDATA"));
    SetFileAttributesA(f_user_hid, FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM);
    SetFileAttributesA(f_photo, FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM);

    disk_virus_report rep;
    disk_virus_report_init(&rep);
    CHECK(disk_virus_scan_directory(sandbox, false, &rep));
    CHECK(rep.threat_count == 4); /* autorun.inf, Photos.exe, Resume.pdf.vbs, dropper.vbs */
    CHECK(rep.unhide_count == 2); /* Photos folder, taxes.pdf */
    CHECK(rep.count == 6);

    disk_virus_clean_result cres;
    CHECK(disk_virus_clean_selected(&rep, NULL, 0, false, &cres));
    CHECK(cres.threats_removed == 4);
    CHECK(cres.items_unhidden == 2);
    CHECK(cres.failed_count == 0);

    /* Threats MUST be deleted */
    CHECK(GetFileAttributesA(f_autorun) == INVALID_FILE_ATTRIBUTES);
    CHECK(GetFileAttributesA(f_clone) == INVALID_FILE_ATTRIBUTES);
    CHECK(GetFileAttributesA(f_dbl) == INVALID_FILE_ATTRIBUTES);
    CHECK(GetFileAttributesA(f_vbs) == INVALID_FILE_ATTRIBUTES);

    /* User files MUST be preserved and visible (no HIDDEN/SYSTEM bits) */
    DWORD pa = GetFileAttributesA(photos_dir);
    DWORD ta = GetFileAttributesA(f_user_hid);
    DWORD va = GetFileAttributesA(f_photo);
    CHECK(pa != INVALID_FILE_ATTRIBUTES && (pa & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) == 0);
    CHECK(ta != INVALID_FILE_ATTRIBUTES && (ta & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) == 0);
    CHECK(va != INVALID_FILE_ATTRIBUTES && (va & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) == 0);
    CHECK(GetFileAttributesA(f_user_vis) != INVALID_FILE_ATTRIBUTES);

    /* Re-scan must now report 0 findings */
    CHECK(disk_virus_scan_directory(sandbox, false, &rep));
    CHECK(rep.count == 0);
    disk_virus_report_free(&rep);

    /* Cleanup sandbox */
    DeleteFileA(f_photo);
    DeleteFileA(f_user_hid);
    DeleteFileA(f_user_vis);
    SetFileAttributesA(sysvol_dir, FILE_ATTRIBUTE_NORMAL);
    _rmdir(sysvol_dir);
    _rmdir(photos_dir);
    _rmdir(sandbox);
}

static void test_live_disk_enumeration_readonly(void) {
    disk_inventory inv;
    disk_inventory_init(&inv);
    CHECK(disk_enumerate_all(&inv));

    if (inv.drive_count > 0) {
        bool saw_system = false;
        for (size_t i = 0; i < inv.drive_count; ++i) {
            const disk_drive_info *d = &inv.drives[i];
            CHECK(d->disk_index >= 0);
            CHECK(d->device_path[0] != '\0');
            CHECK(d->model[0] != '\0');
            if (d->is_system_disk) {
                saw_system = true;
                CHECK(!disk_can_wipe_entire_disk(d, inv.system_disk_index, NULL, 0));
            }
        }
        CHECK(saw_system);
    }
    disk_inventory_free(&inv);
}

static void put_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void put_le48(uint8_t *p, uint64_t v) {
    for (int i = 0; i < 6; ++i) p[i] = (uint8_t)((v >> (i * 8)) & 0xFFu);
}

static void put_le64(uint8_t *p, uint64_t v) {
    for (int i = 0; i < 8; ++i) p[i] = (uint8_t)((v >> (i * 8)) & 0xFFu);
}

static void put_ata_attr(uint8_t *tbl, size_t slot, uint8_t id, uint16_t flags,
                         uint8_t cur, uint8_t worst, uint64_t raw) {
    uint8_t *e = tbl + 2 + slot * 12;
    e[0] = id;
    put_le16(e + 1, flags);
    e[3] = cur;
    e[4] = worst;
    put_le48(e + 5, raw);
    e[11] = 0;
}

static void put_ata_thresh(uint8_t *tbl, size_t slot, uint8_t id, uint8_t thresh) {
    uint8_t *e = tbl + 2 + slot * 12;
    e[0] = id;
    e[1] = thresh;
}

static void test_smart_nvme_parser_and_health(void) {
    uint8_t log[512];
    memset(log, 0, sizeof log);

    disk_smart_info info;
    memset(&info, 0, sizeof info);

    /* Reject all-zero or truncated buffers */
    CHECK(!disk_smart_parse_nvme_log(log, sizeof log, &info));
    CHECK(!disk_smart_parse_nvme_log(log, 100, &info));

    /* Build realistic healthy NVMe Log Page 0x02 */
    log[0] = 0x00;                     /* Critical Warning: none */
    put_le16(log + 1, 311u);           /* Composite Temp: 311 K = 38 C */
    log[3] = 100u;                     /* Available Spare: 100% */
    log[4] = 10u;                      /* Spare Threshold: 10% */
    log[5] = 4u;                       /* Percentage Used: 4% -> 96% remaining */
    put_le64(log + 32, 40000000ULL);   /* Data Units Read: 40M * 512000 = 20.48 TB */
    put_le64(log + 48, 25000000ULL);   /* Data Units Written: 25M * 512000 = 12.80 TB */
    put_le64(log + 112, 312ULL);       /* Power Cycles */
    put_le64(log + 128, 1420ULL);      /* Power-On Hours */
    put_le64(log + 144, 5ULL);         /* Unsafe Shutdowns */
    put_le64(log + 160, 0ULL);         /* Media Errors */
    put_le64(log + 176, 2ULL);         /* Error Log Entries */

    info.disk_index = 0;
    CHECK(disk_smart_parse_nvme_log(log, sizeof log, &info));
    CHECK(info.supported);
    CHECK(info.protocol == DISK_SMART_PROTO_NVME);
    CHECK(info.status == DISK_SMART_HEALTHY);
    CHECK(info.has_temp && info.temp_c == 38);
    CHECK(info.has_spare && info.available_spare == 100);
    CHECK(info.has_spare_threshold && info.spare_threshold == 10);
    CHECK(info.has_wear && info.wear_percent == 4 && info.health_remaining == 96);
    CHECK(info.bytes_read == 40000000ULL * 512000ULL);
    CHECK(info.bytes_written == 25000000ULL * 512000ULL);
    CHECK(info.power_cycles == 312ULL);
    CHECK(info.power_on_hours == 1420ULL);
    CHECK(info.unsafe_shutdowns == 5ULL);
    CHECK(info.media_errors == 0ULL);

    /* Caution: wear >= 80% */
    log[5] = 84u;
    CHECK(disk_smart_parse_nvme_log(log, sizeof log, &info));
    CHECK(info.status == DISK_SMART_CAUTION);
    CHECK(info.health_remaining == 16);

    /* Caution: high temp >= 65C */
    log[5] = 10u;
    put_le16(log + 1, 340u); /* 67 C */
    CHECK(disk_smart_parse_nvme_log(log, sizeof log, &info));
    CHECK(info.status == DISK_SMART_CAUTION);
    CHECK(info.temp_c == 67);

    /* Caution: media errors > 0 */
    put_le16(log + 1, 310u);
    put_le64(log + 160, 3ULL);
    CHECK(disk_smart_parse_nvme_log(log, sizeof log, &info));
    CHECK(info.status == DISK_SMART_CAUTION);
    put_le64(log + 160, 0ULL);

    /* Critical: wear >= 95% */
    log[5] = 96u;
    CHECK(disk_smart_parse_nvme_log(log, sizeof log, &info));
    CHECK(info.status == DISK_SMART_CRITICAL);
    CHECK(info.health_remaining == 4);

    /* Critical: critical warning flags */
    log[5] = 10u;
    log[0] = 0x05u; /* Spare below threshold + Reliability degraded */
    CHECK(disk_smart_parse_nvme_log(log, sizeof log, &info));
    CHECK(info.status == DISK_SMART_CRITICAL);
    char warn_str[128];
    disk_smart_format_nvme_warnings(0x05u, warn_str, sizeof warn_str);
    CHECK(strstr(warn_str, "Spare") != NULL && strstr(warn_str, "Reliability") != NULL);
}

static void test_smart_ata_parser_and_health(void) {
    uint8_t attrs[512];
    uint8_t thresh[512];
    memset(attrs, 0, sizeof attrs);
    memset(thresh, 0, sizeof thresh);

    disk_smart_info info;
    memset(&info, 0, sizeof info);

    /* Empty table with no failure prediction fails parsing */
    CHECK(!disk_smart_parse_ata_attributes(attrs, sizeof attrs, thresh, sizeof thresh, false, &info));

    /* Populate realistic healthy SATA SSD attribute table */
    put_ata_attr(attrs, 0, 0x05, 0x0033, 100, 100, 0ULL);
    put_ata_attr(attrs, 1, 0x09, 0x0032, 98,  98,  (0x1234ULL << 32) | 2150ULL); /* test upper 16-bit noise masking */
    put_ata_attr(attrs, 2, 0x0C, 0x0032, 99,  99,  410ULL);
    put_ata_attr(attrs, 3, 0xC2, 0x0022, 66,  55,  0x003200140022ULL); /* low byte = 0x22 = 34 C */
    put_ata_attr(attrs, 4, 0xC5, 0x0012, 100, 100, 0ULL);
    put_ata_attr(attrs, 5, 0xC6, 0x0010, 100, 100, 0ULL);
    put_ata_attr(attrs, 6, 0xE7, 0x0013, 92,  92,  8ULL);             /* 92% life left -> 8% wear */
    put_ata_attr(attrs, 7, 0xF1, 0x0032, 99,  99,  2000000000ULL);    /* 2B LBAs * 512 = ~1 TB */

    put_ata_thresh(thresh, 0, 0x05, 10);
    put_ata_thresh(thresh, 1, 0xE7, 10);

    CHECK(disk_smart_parse_ata_attributes(attrs, sizeof attrs, thresh, sizeof thresh, false, &info));
    CHECK(info.supported);
    CHECK(info.protocol == DISK_SMART_PROTO_ATA);
    CHECK(info.status == DISK_SMART_HEALTHY);
    CHECK(info.attr_count == 8);
    CHECK(info.has_reallocated && info.reallocated_sectors == 0);
    CHECK(info.has_power_on_hours && info.power_on_hours == 2150ULL);
    CHECK(info.has_power_cycles && info.power_cycles == 410ULL);
    CHECK(info.has_temp && info.temp_c == 34);
    CHECK(info.has_pending && info.pending_sectors == 0);
    CHECK(info.has_uncorrectable && info.uncorrectable_sectors == 0);
    CHECK(info.has_wear && info.health_remaining == 92 && info.wear_percent == 8);
    CHECK(info.has_bytes_written && info.bytes_written == 2000000000ULL * 512ULL);

    /* Caution: pending sectors > 0 */
    put_ata_attr(attrs, 4, 0xC5, 0x0012, 100, 100, 4ULL);
    CHECK(disk_smart_parse_ata_attributes(attrs, sizeof attrs, thresh, sizeof thresh, false, &info));
    CHECK(info.status == DISK_SMART_CAUTION);
    CHECK(info.pending_sectors == 4ULL);

    /* Caution: reallocated sectors > 0 */
    put_ata_attr(attrs, 4, 0xC5, 0x0012, 100, 100, 0ULL);
    put_ata_attr(attrs, 0, 0x05, 0x0033, 99, 99, 12ULL);
    CHECK(disk_smart_parse_ata_attributes(attrs, sizeof attrs, thresh, sizeof thresh, false, &info));
    CHECK(info.status == DISK_SMART_CAUTION);
    CHECK(info.reallocated_sectors == 12ULL);

    /* Critical: PredictFailure == true */
    put_ata_attr(attrs, 0, 0x05, 0x0033, 100, 100, 0ULL);
    CHECK(disk_smart_parse_ata_attributes(attrs, sizeof attrs, thresh, sizeof thresh, true, &info));
    CHECK(info.status == DISK_SMART_CRITICAL);

    /* Critical: pre-fail attribute drops to threshold (0xE7 current=10 <= thresh=10) */
    put_ata_attr(attrs, 6, 0xE7, 0x0013, 10, 10, 90ULL);
    CHECK(disk_smart_parse_ata_attributes(attrs, sizeof attrs, thresh, sizeof thresh, false, &info));
    CHECK(info.status == DISK_SMART_CRITICAL);

    /* Unavailable classification when unsupported */
    memset(&info, 0, sizeof info);
    info.supported = false;
    CHECK(disk_smart_classify_health(&info) == DISK_SMART_UNAVAILABLE);

    /* Fallback 0xE8 Endurance Remaining with current=0 and raw=95 (Apple / OEM SMART style) */
    memset(attrs, 0, sizeof attrs);
    put_ata_attr(attrs, 0, 0xE8, 0x0000, 0, 0, 95ULL);
    put_ata_attr(attrs, 1, 0xBE, 0x0000, 0, 0, 41ULL);
    CHECK(disk_smart_parse_ata_attributes(attrs, sizeof attrs, NULL, 0, false, &info));
    CHECK(info.status == DISK_SMART_HEALTHY);
    CHECK(info.has_wear && info.health_remaining == 95 && info.wear_percent == 5);
    CHECK(info.has_temp && info.temp_c == 41);
}

static int count_dir_entries(const char *dir) {
    char pattern[544];
    snprintf(pattern, sizeof pattern, "%s\\*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE hf = FindFirstFileA(pattern, &fd);
    int count = 0;
    if (hf != INVALID_HANDLE_VALUE) {
        do {
            if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
            count++;
        } while (FindNextFileA(hf, &fd));
        FindClose(hf);
    }
    return count;
}

static void test_benchmark_math_and_sandbox(void) {
    /* Pure benchmark math checks */
    CHECK(disk_bench_preset_bytes(DISK_BENCH_SIZE_64MB) == 64ULL * 1024ULL * 1024ULL);
    CHECK(disk_bench_preset_bytes(DISK_BENCH_SIZE_128MB) == 128ULL * 1024ULL * 1024ULL);
    CHECK(disk_bench_preset_bytes(DISK_BENCH_SIZE_256MB) == 256ULL * 1024ULL * 1024ULL);

    double mbps = disk_bench_calc_mbps(128ULL * 1024ULL * 1024ULL, 0.5);
    CHECK(mbps > 255.9 && mbps < 256.1);
    CHECK(disk_bench_calc_mbps(1024, 0.0) == 0.0);
    CHECK(disk_bench_calc_mbps(1024, -1.0) == 0.0);

    double iops = disk_bench_calc_iops(2000, 0.25);
    CHECK(iops > 7999.9 && iops < 8000.1);
    CHECK(disk_bench_calc_iops(100, 0.0) == 0.0);

    CHECK(strstr(disk_bench_classify_tier(4500.0, 20000.0), "Gen4") != NULL);
    CHECK(strstr(disk_bench_classify_tier(520.0, 8000.0), "SATA") != NULL);
    CHECK(strstr(disk_bench_classify_tier(20.0, 500.0), "USB 2.0") != NULL);

    /* Sandbox end-to-end unbuffered benchmark on a small 256 KiB temp file */
    char temp_base[MAX_PATH] = { 0 };
    DWORD n = GetTempPathA(sizeof temp_base, temp_base);
    CHECK(n > 0 && n < sizeof temp_base);

    char sandbox[512];
    snprintf(sandbox, sizeof sandbox, "%swinkit_bench_test_%d", temp_base, (int)_getpid());
    CHECK(_mkdir(sandbox) == 0);

    disk_bench_result res;
    CHECK(disk_bench_run_in_dir(sandbox, 256ULL * 1024ULL, false, NULL, NULL, NULL, &res));
    CHECK(res.completed && !res.cancelled);
    CHECK(res.seq_write_mbps > 0.0);
    CHECK(res.seq_read_mbps > 0.0);
    CHECK(res.rand4k_read_iops > 0.0 && res.rand4k_read_mbps > 0.0);
    CHECK(res.rand4k_write_iops > 0.0 && res.rand4k_write_mbps > 0.0);
    CHECK(res.summary[0] != '\0');
    CHECK(count_dir_entries(sandbox) == 0);

    /* Cancellation cleans up temp file cleanly */
    volatile bool cancel = true;
    CHECK(!disk_bench_run_in_dir(sandbox, 256ULL * 1024ULL, false, &cancel, NULL, NULL, &res));
    CHECK(res.cancelled && !res.completed);
    CHECK(count_dir_entries(sandbox) == 0);

    _rmdir(sandbox);
}

static void hook_corrupt_blackhole(const char *test_dir, void *user) {
    (void)user;
    char path[600];
    snprintf(path, sizeof path, "%s\\chunk_00000.bin", test_dir);
    FILE *f = fopen(path, "r+b");
    if (f) {
        uint8_t zeros[8192];
        memset(zeros, 0, sizeof zeros);
        fseek(f, 0, SEEK_SET);
        fwrite(zeros, 1, sizeof zeros, f);
        fflush(f);
        fclose(f);
    }
}

static void hook_simulate_wraparound(const char *test_dir, void *user) {
    (void)user;
    /* Copy the 4 KiB tagged page from chunk_00001.bin (offset 1 MiB) onto byte 0 of chunk_00000.bin */
    char p0[600], p1[600];
    snprintf(p0, sizeof p0, "%s\\chunk_00000.bin", test_dir);
    snprintf(p1, sizeof p1, "%s\\chunk_00001.bin", test_dir);
    FILE *f1 = fopen(p1, "rb");
    if (!f1) return;
    uint8_t page[4096];
    size_t got = fread(page, 1, sizeof page, f1);
    fclose(f1);
    if (got != sizeof page) return;

    FILE *f0 = fopen(p0, "r+b");
    if (f0) {
        fseek(f0, 0, SEEK_SET);
        fwrite(page, 1, sizeof page, f0);
        fflush(f0);
        fclose(f0);
    }
}

static void test_usb_capacity_tester_sandbox(void) {
    /* 1. Pure block tagger & verifier unit tests */
    uint8_t blk[4096];
    uint64_t found_off = 0;
    const uint64_t nlo = 0x1122334455667788ULL;
    const uint64_t nhi = 0xAABBCCDDEEFF0011ULL;

    disk_usb_fill_tagged_block(blk, sizeof blk, nlo, nhi, 4096ULL * 100ULL);
    CHECK(disk_usb_verify_tagged_block(blk, sizeof blk, nlo, nhi, 4096ULL * 100ULL, &found_off) == DISK_USB_BLOCK_OK);

    /* Wrap-around: valid tag + matching session nonce, but wrong logical offset */
    CHECK(disk_usb_verify_tagged_block(blk, sizeof blk, nlo, nhi, 0ULL, &found_off) == DISK_USB_BLOCK_WRAPPED);
    CHECK(found_off == 4096ULL * 100ULL);

    /* Wrong nonce -> corrupted */
    CHECK(disk_usb_verify_tagged_block(blk, sizeof blk, nlo ^ 1ULL, nhi, 4096ULL * 100ULL, &found_off) == DISK_USB_BLOCK_CORRUPTED);

    /* Single-bit flip in payload -> corrupted */
    blk[512] ^= 0x01u;
    CHECK(disk_usb_verify_tagged_block(blk, sizeof blk, nlo, nhi, 4096ULL * 100ULL, &found_off) == DISK_USB_BLOCK_CORRUPTED);

    /* 2. End-to-end bounded genuine capacity test */
    char temp_base[MAX_PATH] = { 0 };
    DWORD n = GetTempPathA(sizeof temp_base, temp_base);
    CHECK(n > 0 && n < sizeof temp_base);

    char sandbox[512];
    snprintf(sandbox, sizeof sandbox, "%swinkit_usb_cap_test_%d", temp_base, (int)_getpid());
    CHECK(_mkdir(sandbox) == 0);

    const uint64_t test_bytes = 2ULL * 1024ULL * 1024ULL; /* 2 MiB (two 1 MiB Quick chunks) */
    disk_usb_test_result res;
    CHECK(disk_usb_capacity_test_bounded(sandbox, test_bytes, DISK_USB_TEST_FULL, NULL, NULL, NULL, &res));
    CHECK(res.verdict == DISK_USB_VERDICT_GENUINE);
    CHECK(res.verified_bytes == test_bytes);
    CHECK(res.corrupted_bytes == 0);
    CHECK(res.wrapped_bytes == 0);
    CHECK(res.avg_write_mbps > 0.0 && res.avg_read_mbps > 0.0);
    CHECK(count_dir_entries(sandbox) == 0);

    /* 3. End-to-end simulated black-hole / corruption detection */
    CHECK(disk_usb_capacity_test_bounded_ex(sandbox, test_bytes, DISK_USB_TEST_QUICK, false,
                                            NULL, NULL, NULL,
                                            hook_corrupt_blackhole, NULL, &res));
    CHECK(res.verdict == DISK_USB_VERDICT_FAKE_OR_FAULTY);
    CHECK(res.corrupted_bytes == 8192ULL);
    CHECK(res.wrapped_bytes == 0);
    CHECK(res.verified_bytes == test_bytes - 8192ULL);
    CHECK(res.has_first_bad_offset && res.first_bad_offset == 0);
    CHECK(count_dir_entries(sandbox) == 0);

    /* 4. End-to-end simulated controller wrap-around counterfeit detection */
    CHECK(disk_usb_capacity_test_bounded_ex(sandbox, test_bytes, DISK_USB_TEST_QUICK, false,
                                            NULL, NULL, NULL,
                                            hook_simulate_wraparound, NULL, &res));
    CHECK(res.verdict == DISK_USB_VERDICT_FAKE_OR_FAULTY);
    CHECK(res.wrapped_bytes == 4096ULL);
    CHECK(res.corrupted_bytes == 0);
    CHECK(res.has_first_bad_offset && res.first_bad_offset == 0);
    CHECK(res.has_wrap_target_offset && res.wrap_target_offset == 1024ULL * 1024ULL);
    CHECK(count_dir_entries(sandbox) == 0);

    /* 5. Cancellation cleans up temp folder completely */
    volatile bool cancel = true;
    CHECK(!disk_usb_capacity_test_bounded(sandbox, test_bytes, DISK_USB_TEST_QUICK, &cancel, NULL, NULL, &res));
    CHECK(res.verdict == DISK_USB_VERDICT_CANCELLED);
    CHECK(count_dir_entries(sandbox) == 0);

    _rmdir(sandbox);
}

static void test_disk_page_headless_render(void) {
    disk_page_state page;
    disk_page_init(&page, true);

    disk_service *saved_svc = page.service;
    page.service = NULL;
    page.status.scan_loaded = true;
    page.status.is_admin = true;

    /* Seed sample Internal, External HDD, External USB Flash, and RAW SD Card */
    disk_inventory_clear(&page.inventory);
    page.inventory.system_disk_index = 0;

    disk_drive_info d0;
    memset(&d0, 0, sizeof d0);
    d0.disk_index = 0;
    snprintf(d0.device_path, sizeof d0.device_path, "\\\\.\\PhysicalDrive0");
    snprintf(d0.model, sizeof d0.model, "Samsung SSD 990 PRO 2TB");
    snprintf(d0.bus_type, sizeof d0.bus_type, "NVMe");
    snprintf(d0.media_type, sizeof d0.media_type, "NVMe SSD");
    snprintf(d0.serial, sizeof d0.serial, "S73WNJ0T123456");
    snprintf(d0.drive_letters, sizeof d0.drive_letters, "C:");
    d0.category = DISK_CAT_INTERNAL;
    d0.part_style = DISK_PART_GPT;
    d0.sector_size = 512;
    d0.size_bytes = 2000ULL * 1000ULL * 1000ULL * 1000ULL;
    d0.is_ssd = true;
    d0.trim_enabled = true;
    d0.is_system_disk = true;
    d0.volume_count = 1;
    snprintf(d0.volumes[0].root_path, sizeof d0.volumes[0].root_path, "C:\\");
    snprintf(d0.volumes[0].label, sizeof d0.volumes[0].label, "Windows");
    snprintf(d0.volumes[0].filesystem, sizeof d0.volumes[0].filesystem, "NTFS");
    d0.volumes[0].total_bytes = 1900ULL * 1024ULL * 1024ULL * 1024ULL;
    d0.volumes[0].free_bytes = 900ULL * 1024ULL * 1024ULL * 1024ULL;
    d0.volumes[0].used_bytes = 1000ULL * 1024ULL * 1024ULL * 1024ULL;
    d0.volumes[0].used_percent = 52.6f;
    d0.volumes[0].disk_index = 0;
    d0.volumes[0].is_system_volume = true;
    disk_inventory_push_drive(&page.inventory, &d0);
    disk_inventory_push_volume(&page.inventory, &d0.volumes[0]);

    disk_drive_info d1;
    memset(&d1, 0, sizeof d1);
    d1.disk_index = 1;
    snprintf(d1.device_path, sizeof d1.device_path, "\\\\.\\PhysicalDrive1");
    snprintf(d1.model, sizeof d1.model, "WD Elements 2621 External HDD");
    snprintf(d1.bus_type, sizeof d1.bus_type, "USB");
    snprintf(d1.media_type, sizeof d1.media_type, "HDD");
    snprintf(d1.serial, sizeof d1.serial, "WXB2A5199999");
    snprintf(d1.drive_letters, sizeof d1.drive_letters, "D:");
    d1.category = DISK_CAT_EXTERNAL_DRIVE;
    d1.part_style = DISK_PART_GPT;
    d1.sector_size = 4096;
    d1.size_bytes = 2000ULL * 1000ULL * 1000ULL * 1000ULL;
    d1.can_eject = true;
    d1.volume_count = 1;
    snprintf(d1.volumes[0].root_path, sizeof d1.volumes[0].root_path, "D:\\");
    snprintf(d1.volumes[0].label, sizeof d1.volumes[0].label, "Backups");
    snprintf(d1.volumes[0].filesystem, sizeof d1.volumes[0].filesystem, "NTFS");
    d1.volumes[0].total_bytes = 1860ULL * 1024ULL * 1024ULL * 1024ULL;
    d1.volumes[0].free_bytes = 1200ULL * 1024ULL * 1024ULL * 1024ULL;
    d1.volumes[0].used_bytes = 660ULL * 1024ULL * 1024ULL * 1024ULL;
    d1.volumes[0].used_percent = 35.5f;
    d1.volumes[0].disk_index = 1;
    disk_inventory_push_drive(&page.inventory, &d1);
    disk_inventory_push_volume(&page.inventory, &d1.volumes[0]);

    disk_drive_info d2;
    memset(&d2, 0, sizeof d2);
    d2.disk_index = 2;
    snprintf(d2.device_path, sizeof d2.device_path, "\\\\.\\PhysicalDrive2");
    snprintf(d2.model, sizeof d2.model, "SanDisk Ultra USB 3.0");
    snprintf(d2.bus_type, sizeof d2.bus_type, "USB");
    snprintf(d2.media_type, sizeof d2.media_type, "USB Flash");
    snprintf(d2.drive_letters, sizeof d2.drive_letters, "E:");
    d2.category = DISK_CAT_USB_REMOVABLE;
    d2.part_style = DISK_PART_MBR;
    d2.sector_size = 512;
    d2.size_bytes = 32ULL * 1000ULL * 1000ULL * 1000ULL;
    d2.is_removable = true;
    d2.is_ssd = true;
    d2.can_eject = true;
    d2.volume_count = 1;
    snprintf(d2.volumes[0].root_path, sizeof d2.volumes[0].root_path, "E:\\");
    snprintf(d2.volumes[0].label, sizeof d2.volumes[0].label, "USB_DATA");
    snprintf(d2.volumes[0].filesystem, sizeof d2.volumes[0].filesystem, "exFAT");
    /* Simulate a bootable-ISO USB stick showing only 4 MB of 32 GB to exercise Fix Capacity UI */
    d2.partition_count = 2;
    d2.volumes[0].total_bytes = 4ULL * 1024ULL * 1024ULL;
    d2.volumes[0].free_bytes = 1ULL * 1024ULL * 1024ULL;
    d2.volumes[0].used_bytes = 3ULL * 1024ULL * 1024ULL;
    d2.volumes[0].used_percent = 75.0f;
    d2.volumes[0].disk_index = 2;
    disk_inventory_push_drive(&page.inventory, &d2);
    disk_inventory_push_volume(&page.inventory, &d2.volumes[0]);

    page.wipe_selected_disk_index = 2;
    snprintf(page.wipe_selected_volume, sizeof page.wipe_selected_volume, "E:\\");
    page.smart_selected_disk_index = 0;
    snprintf(page.bench_selected_volume, sizeof page.bench_selected_volume, "C:\\");
    snprintf(page.usb_test_selected_volume, sizeof page.usb_test_selected_volume, "E:\\");

    /* Seed sample NVMe & ATA S.M.A.R.T. telemetry for headless rendering */
    page.status.smart_loaded = true;
    page.smart_count = 2;
    memset(&page.smart_items[0], 0, sizeof page.smart_items[0]);
    page.smart_items[0].disk_index = 0;
    page.smart_items[0].supported = true;
    page.smart_items[0].protocol = DISK_SMART_PROTO_NVME;
    page.smart_items[0].has_temp = true;
    page.smart_items[0].temp_c = 39;
    page.smart_items[0].has_wear = true;
    page.smart_items[0].wear_percent = 3;
    page.smart_items[0].health_remaining = 97;
    page.smart_items[0].has_spare = true;
    page.smart_items[0].available_spare = 100;
    page.smart_items[0].has_spare_threshold = true;
    page.smart_items[0].spare_threshold = 10;
    page.smart_items[0].has_bytes_written = true;
    page.smart_items[0].bytes_written = 14ULL * 1000ULL * 1000ULL * 1000ULL * 1000ULL;
    page.smart_items[0].has_bytes_read = true;
    page.smart_items[0].bytes_read = 21ULL * 1000ULL * 1000ULL * 1000ULL * 1000ULL;
    page.smart_items[0].has_power_on_hours = true;
    page.smart_items[0].power_on_hours = 1420;
    page.smart_items[0].has_power_cycles = true;
    page.smart_items[0].power_cycles = 312;
    page.smart_items[0].has_unsafe_shutdowns = true;
    page.smart_items[0].unsafe_shutdowns = 4;
    page.smart_items[0].has_media_errors = true;
    page.smart_items[0].media_errors = 0;
    disk_smart_classify_health(&page.smart_items[0]);

    {
        uint8_t ata_raw[512] = { 0 };
        put_ata_attr(ata_raw, 0, 0x05, 0x0033, 100, 100, 2ULL);
        put_ata_attr(ata_raw, 1, 0x09, 0x0032, 95, 95, 5120ULL);
        put_ata_attr(ata_raw, 2, 0xC2, 0x0022, 60, 52, 41ULL);
        page.smart_items[1].disk_index = 1;
        disk_smart_parse_ata_attributes(ata_raw, sizeof ata_raw, NULL, 0, false, &page.smart_items[1]);
    }

    cui_ctx *ui = cui_create(NULL);
    CHECK(ui != NULL);
    cui_set_reduced_motion(ui, true);

    static const float widths[] = { 1080.0f, 520.0f };
    static const cui_theme_mode themes[] = { CUI_THEME_LIGHT, CUI_THEME_DARK };
    for (int t = 0; t < 2; ++t) {
        cui_set_theme(ui, themes[t]);
        for (int w = 0; w < 2; ++w) {
            cui_set_viewport(ui, widths[w], 740.0f, 1.0f);
            bool narrow = widths[w] < 640.0f;

            /* Drives tab + Inspector sheet + Fix Capacity modal dialog */
            page.active_tab = DISK_TAB_DRIVES;
            page.inspector_open = (w == 0);
            page.inspector_disk_index = 1;
            page.fix_dialog_open = (w == 0);
            page.fix_disk_index = 2;
            page.fix_fs = DISK_FS_EXFAT;
            page.fix_part_style = 1;
            cui_begin_frame(ui, 1.0f / 60.0f);
            disk_page_draw(&page, ui, NULL, narrow);
            cui_end_frame(ui);
            page.inspector_open = false;
            page.fix_dialog_open = false;

            /* USB Virus Cleaner modal dialog with findings + Defender result */
            page.virus_dialog_open = (w == 0);
            page.virus_disk_index = 2;
            snprintf(page.virus_volume_root, sizeof page.virus_volume_root, "E:\\");
            page.virus_scan_loaded = true;
            page.status.defender_available = true;
            disk_virus_report_clear(&page.virus_report);
            {
                disk_virus_finding f1 = {
                    .kind = DISK_THREAT_SHORTCUT_WORM,
                    .action = DISK_THREAT_ACTION_DELETE,
                    .rel_path = "Photos.lnk",
                    .full_path = "E:\\Photos.lnk",
                    .reason = "Malicious shortcut launches cmd.exe",
                    .selected = true,
                };
                disk_virus_finding f2 = {
                    .kind = DISK_THREAT_HIDDEN_USER_ITEM,
                    .action = DISK_THREAT_ACTION_UNHIDE,
                    .rel_path = "Photos",
                    .full_path = "E:\\Photos",
                    .reason = "Folder marked Hidden + System — restores visibility",
                    .is_dir = true,
                    .selected = true,
                };
                disk_virus_report_push(&page.virus_report, &f1);
                disk_virus_report_push(&page.virus_report, &f2);
                if (page.virus_selected_cap < 2) {
                    page.virus_selected = realloc(page.virus_selected, 2 * sizeof(bool));
                    page.virus_selected_cap = 2;
                }
                if (page.virus_selected) {
                    page.virus_selected[0] = true;
                    page.virus_selected[1] = true;
                }
            }
            cui_begin_frame(ui, 1.0f / 60.0f);
            disk_page_draw(&page, ui, NULL, narrow);
            cui_end_frame(ui);
            page.virus_dialog_open = false;

            /* Active Fix Capacity banner & badge */
            page.status.fix_active = true;
            snprintf(page.status.wipe_target_label, sizeof page.status.wipe_target_label, "Disk 2 (SanDisk Ultra USB 3.0)");
            snprintf(page.status.wipe_phase, sizeof page.status.wipe_phase, "Creating full-capacity partition & formatting (exfat)…");
            CHECK(disk_page_sidebar_badge(&page) != NULL);
            cui_begin_frame(ui, 1.0f / 60.0f);
            disk_page_draw(&page, ui, NULL, narrow);
            cui_end_frame(ui);
            page.status.fix_active = false;

            /* Drive Wiper tab: Entire Drive + Format options + Confirm Dialog */
            page.active_tab = DISK_TAB_WIPER;
            page.wipe_scope = DISK_WIPE_SCOPE_ENTIRE_DRIVE;
            page.wipe_format_after = true;
            page.confirm_open = (w == 0);
            cui_begin_frame(ui, 1.0f / 60.0f);
            disk_page_draw(&page, ui, NULL, narrow);
            cui_end_frame(ui);
            page.confirm_open = false;

            /* Drive Wiper tab: Free Space mode + Active Wipe Banner */
            page.wipe_scope = DISK_WIPE_SCOPE_FREE_SPACE;
            page.status.wipe_active = true;
            page.status.wipe_scope = DISK_WIPE_SCOPE_ENTIRE_DRIVE;
            snprintf(page.status.wipe_target_label, sizeof page.status.wipe_target_label, "Disk 2 (SanDisk Ultra USB 3.0)");
            snprintf(page.status.wipe_phase, sizeof page.status.wipe_phase, "Pass 2/3 · Ones Fill (0xFF)");
            page.status.overall_progress = 0.48f;
            page.status.overall_bytes_done = 45ULL * 1024ULL * 1024ULL * 1024ULL;
            page.status.overall_bytes_total = 96ULL * 1024ULL * 1024ULL * 1024ULL;
            page.status.speed_bps = 142.5 * 1024.0 * 1024.0;
            page.status.eta_seconds = 360.0;
            CHECK(disk_page_sidebar_badge(&page) != NULL);
            cui_begin_frame(ui, 1.0f / 60.0f);
            disk_page_draw(&page, ui, NULL, narrow);
            cui_end_frame(ui);
            page.status.wipe_active = false;

            /* Health & Tests tab: S.M.A.R.T. NVMe + ATA views */
            page.active_tab = DISK_TAB_HEALTH;
            page.health_subview = DISK_HEALTH_VIEW_SMART;
            page.smart_selected_disk_index = 0;
            cui_begin_frame(ui, 1.0f / 60.0f);
            disk_page_draw(&page, ui, NULL, narrow);
            cui_end_frame(ui);

            page.smart_selected_disk_index = 1;
            cui_begin_frame(ui, 1.0f / 60.0f);
            disk_page_draw(&page, ui, NULL, narrow);
            cui_end_frame(ui);

            /* Health & Tests tab: Speed Benchmark running + completed result */
            page.health_subview = DISK_HEALTH_VIEW_BENCH;
            page.status.bench_active = true;
            snprintf(page.status.bench_target, sizeof page.status.bench_target, "C:\\");
            snprintf(page.status.bench_phase, sizeof page.status.bench_phase, "Sequential Read…");
            page.status.bench_progress = 0.55f;
            page.status.bench_live_mbps = 3420.5;
            CHECK(disk_page_sidebar_badge(&page) != NULL);
            cui_begin_frame(ui, 1.0f / 60.0f);
            disk_page_draw(&page, ui, NULL, narrow);
            cui_end_frame(ui);
            page.status.bench_active = false;

            page.has_bench_result = true;
            memset(&page.bench_result, 0, sizeof page.bench_result);
            page.bench_result.completed = true;
            page.bench_result.unbuffered = true;
            snprintf(page.bench_result.volume_root, sizeof page.bench_result.volume_root, "C:\\");
            page.bench_result.test_size_bytes = 128ULL * 1024ULL * 1024ULL;
            page.bench_result.seq_read_mbps = 3510.2;
            page.bench_result.seq_write_mbps = 2890.4;
            page.bench_result.rand4k_read_mbps = 68.4;
            page.bench_result.rand4k_read_iops = 17510.0;
            page.bench_result.rand4k_write_mbps = 152.0;
            page.bench_result.rand4k_write_iops = 38912.0;
            page.bench_result.elapsed_seconds = 3.8;
            snprintf(page.bench_result.tier_label, sizeof page.bench_result.tier_label, "NVMe PCIe Gen4/5 Class");
            cui_begin_frame(ui, 1.0f / 60.0f);
            disk_page_draw(&page, ui, NULL, narrow);
            cui_end_frame(ui);

            /* Health & Tests tab: Fake USB Tester active + Fake verdict */
            page.health_subview = DISK_HEALTH_VIEW_USB;
            page.status.usb_test_active = true;
            snprintf(page.status.usb_test_target, sizeof page.status.usb_test_target, "E:\\");
            snprintf(page.status.usb_test_phase, sizeof page.status.usb_test_phase, "Phase 2/2: Verifying written data integrity…");
            page.status.usb_test_progress = 0.72f;
            page.status.usb_test_bytes_done = 180ULL * 1024ULL * 1024ULL;
            page.status.usb_test_bytes_total = 256ULL * 1024ULL * 1024ULL;
            page.status.usb_test_speed_bps = 95.0 * 1024.0 * 1024.0;
            page.status.usb_test_eta_seconds = 4.0;
            CHECK(disk_page_sidebar_badge(&page) != NULL);
            cui_begin_frame(ui, 1.0f / 60.0f);
            disk_page_draw(&page, ui, NULL, narrow);
            cui_end_frame(ui);
            page.status.usb_test_active = false;

            page.has_usb_test_result = true;
            memset(&page.usb_test_result, 0, sizeof page.usb_test_result);
            page.usb_test_result.verdict = DISK_USB_VERDICT_FAKE_OR_FAULTY;
            page.usb_test_result.mode = DISK_USB_TEST_FULL;
            snprintf(page.usb_test_result.volume_root, sizeof page.usb_test_result.volume_root, "E:\\");
            page.usb_test_result.verified_bytes = 8ULL * 1024ULL * 1024ULL * 1024ULL;
            page.usb_test_result.wrapped_bytes = 24ULL * 1024ULL * 1024ULL * 1024ULL;
            page.usb_test_result.avg_write_mbps = 18.4;
            page.usb_test_result.avg_read_mbps = 42.1;
            page.usb_test_result.has_first_bad_offset = true;
            page.usb_test_result.first_bad_offset = 0;
            page.usb_test_result.has_wrap_target_offset = true;
            page.usb_test_result.wrap_target_offset = 8ULL * 1024ULL * 1024ULL * 1024ULL;
            snprintf(page.usb_test_result.summary, sizeof page.usb_test_result.summary,
                     "Counterfeit / Wrapped Storage Detected on E:\\!");
            cui_begin_frame(ui, 1.0f / 60.0f);
            disk_page_draw(&page, ui, NULL, narrow);
            cui_end_frame(ui);
        }
    }

    page.service = saved_svc;
    cui_destroy(ui);
    disk_page_shutdown(&page);
}

int main(void) {
    test_disk_classification_and_labels();
    test_wipe_method_catalog();
    test_safety_guards_and_validation();
    test_sandbox_raw_overwrite_and_verify();
    test_sandbox_free_space_shred();
    test_usb_virus_rules_and_sandbox_clean();
    test_smart_nvme_parser_and_health();
    test_smart_ata_parser_and_health();
    test_benchmark_math_and_sandbox();
    test_usb_capacity_tester_sandbox();
    test_live_disk_enumeration_readonly();
    test_disk_page_headless_render();

    if (failures > 0) {
        fprintf(stderr, "disk_tests: %d failure(s)\n", failures);
        return 1;
    }
    puts("All disk tests passed.");
    return 0;
}
