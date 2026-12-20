#include "disk_model.h"
#include "winkit_common.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- Inventory lifecycle ---------------- */

void disk_inventory_init(disk_inventory *inv) {
    if (!inv) return;
    memset(inv, 0, sizeof *inv);
    inv->system_disk_index = -1;
    inv->winkit_disk_index = -1;
}

void disk_inventory_clear(disk_inventory *inv) {
    if (!inv) return;
    inv->drive_count = 0;
    inv->volume_count = 0;
    inv->system_disk_index = -1;
    inv->winkit_disk_index = -1;
    inv->collected_at[0] = '\0';
}

void disk_inventory_free(disk_inventory *inv) {
    if (!inv) return;
    free(inv->drives);
    free(inv->volumes);
    disk_inventory_init(inv);
}

bool disk_inventory_push_drive(disk_inventory *inv, const disk_drive_info *drive) {
    if (!inv || !drive) return false;
    if (inv->drive_count >= inv->drive_cap) {
        size_t ncap = inv->drive_cap ? inv->drive_cap * 2 : 8;
        disk_drive_info *next = realloc(inv->drives, ncap * sizeof *next);
        if (!next) return false;
        inv->drives = next;
        inv->drive_cap = ncap;
    }
    inv->drives[inv->drive_count++] = *drive;
    return true;
}

bool disk_inventory_push_volume(disk_inventory *inv, const disk_volume_info *vol) {
    if (!inv || !vol) return false;
    if (inv->volume_count >= inv->volume_cap) {
        size_t ncap = inv->volume_cap ? inv->volume_cap * 2 : 8;
        disk_volume_info *next = realloc(inv->volumes, ncap * sizeof *next);
        if (!next) return false;
        inv->volumes = next;
        inv->volume_cap = ncap;
    }
    inv->volumes[inv->volume_count++] = *vol;
    return true;
}

bool disk_inventory_copy(disk_inventory *dst, const disk_inventory *src) {
    if (!dst || !src) return false;
    disk_inventory_clear(dst);
    dst->system_disk_index = src->system_disk_index;
    dst->winkit_disk_index = src->winkit_disk_index;
    snprintf(dst->collected_at, sizeof dst->collected_at, "%s", src->collected_at);

    for (size_t i = 0; i < src->drive_count; ++i) {
        if (!disk_inventory_push_drive(dst, &src->drives[i])) return false;
    }
    for (size_t i = 0; i < src->volume_count; ++i) {
        if (!disk_inventory_push_volume(dst, &src->volumes[i])) return false;
    }
    return true;
}

/* ---------------- Classification & labels ---------------- */

disk_category disk_classify_device(const char *bus_type, bool is_removable) {
    if (bus_type && (winkit_str_eq_ci(bus_type, "Virtual") ||
                     winkit_str_eq_ci(bus_type, "Storage Spaces") ||
                     winkit_str_eq_ci(bus_type, "iSCSI"))) {
        return DISK_CAT_VIRTUAL;
    }
    if (bus_type && (winkit_str_eq_ci(bus_type, "SD") ||
                     winkit_str_eq_ci(bus_type, "MMC"))) {
        return DISK_CAT_USB_REMOVABLE;
    }
    if (bus_type && (winkit_str_eq_ci(bus_type, "USB") ||
                     winkit_str_eq_ci(bus_type, "FireWire"))) {
        return is_removable ? DISK_CAT_USB_REMOVABLE : DISK_CAT_EXTERNAL_DRIVE;
    }
    if (is_removable) {
        return DISK_CAT_USB_REMOVABLE;
    }
    return DISK_CAT_INTERNAL;
}

const char *disk_category_label(disk_category cat) {
    switch (cat) {
    case DISK_CAT_INTERNAL:       return "Internal Drive";
    case DISK_CAT_EXTERNAL_DRIVE: return "External Hard Disk";
    case DISK_CAT_USB_REMOVABLE:  return "USB / Removable";
    case DISK_CAT_VIRTUAL:        return "Virtual Disk";
    default:                      return "Disk";
    }
}

const char *disk_category_short_label(disk_category cat) {
    switch (cat) {
    case DISK_CAT_INTERNAL:       return "Internal";
    case DISK_CAT_EXTERNAL_DRIVE: return "External";
    case DISK_CAT_USB_REMOVABLE:  return "USB";
    case DISK_CAT_VIRTUAL:        return "Virtual";
    default:                      return "Disk";
    }
}

const char *disk_part_style_label(disk_partition_style style) {
    switch (style) {
    case DISK_PART_GPT: return "GPT";
    case DISK_PART_MBR: return "MBR";
    case DISK_PART_RAW: return "RAW / Uninitialized";
    default:            return "Unknown";
    }
}

const char *disk_format_fs_label(disk_format_fs fs) {
    switch (fs) {
    case DISK_FS_EXFAT: return "exFAT (Best for USB & External)";
    case DISK_FS_NTFS:  return "NTFS (Windows Native)";
    case DISK_FS_FAT32: return "FAT32 (Universal, <= 32 GB)";
    default:            return "exFAT";
    }
}

const char *disk_format_fs_arg(disk_format_fs fs) {
    switch (fs) {
    case DISK_FS_EXFAT: return "exfat";
    case DISK_FS_NTFS:  return "ntfs";
    case DISK_FS_FAT32: return "fat32";
    default:            return "exfat";
    }
}

void disk_trim_and_sanitize(char *s) {
    if (!s || !s[0]) return;
    /* Replace control / non-ASCII garbage with spaces, collapse repeated whitespace */
    size_t r = 0, w = 0;
    bool prev_space = true;
    while (s[r]) {
        unsigned char c = (unsigned char)s[r++];
        if (c < 0x20 || c >= 0x7F) c = ' ';
        if (c == ' ') {
            if (!prev_space) {
                s[w++] = ' ';
                prev_space = true;
            }
        } else {
            s[w++] = (char)c;
            prev_space = false;
        }
    }
    while (w > 0 && s[w - 1] == ' ') --w;
    s[w] = '\0';
}

/* ---------------- Wipe method catalog ---------------- */

static const disk_wipe_method_def k_wipe_methods[DISK_WIPE_METHOD_COUNT] = {
    {
        .id = DISK_WIPE_ZERO_1PASS,
        .slug = "zero-1pass",
        .name = "Zero Fill (1 Pass)",
        .badge = "Fast",
        .short_desc = "Single pass of 0x00 bytes (NIST 800-88 Clear).",
        .detail_desc = "Overwrites every target sector with zeros. Fast and effective against software file recovery on HDDs, SSDs, and USB drives.",
        .pass_count = 1,
        .recommends_hdd_only = false,
        .passes = {
            { DISK_PASS_ZERO, 0x00, "Zero Fill (0x00)" },
        },
    },
    {
        .id = DISK_WIPE_RANDOM_1PASS,
        .slug = "random-1pass",
        .name = "Cryptographic Random (1 Pass)",
        .badge = "Recommended",
        .short_desc = "Single pass of cryptographically secure random data.",
        .detail_desc = "Overwrites every sector with unpredictable CSPRNG bytes. Prevents recovery while minimizing wear on USB flash and SSDs.",
        .pass_count = 1,
        .recommends_hdd_only = false,
        .passes = {
            { DISK_PASS_RANDOM, 0x00, "Cryptographic Random" },
        },
    },
    {
        .id = DISK_WIPE_DOD_3PASS,
        .slug = "dod-3pass",
        .name = "DoD 5220.22-M (3 Passes)",
        .badge = "High Security",
        .short_desc = "Zeros (0x00), Ones (0xFF), then Random bytes.",
        .detail_desc = "Three full overwrite passes (0x00, 0xFF, CSPRNG random). Standard multi-pass sanitization for external and internal hard disks.",
        .pass_count = 3,
        .recommends_hdd_only = true,
        .passes = {
            { DISK_PASS_ZERO,   0x00, "Zero Fill (0x00)" },
            { DISK_PASS_ONES,   0xFF, "Ones Fill (0xFF)" },
            { DISK_PASS_RANDOM, 0x00, "Cryptographic Random" },
        },
    },
    {
        .id = DISK_WIPE_DOD_7PASS,
        .slug = "dod-7pass",
        .name = "DoD 5220.22-M ECE (7 Passes)",
        .badge = "Maximum",
        .short_desc = "Seven alternating fixed, complement, and random passes.",
        .detail_desc = "Extended 7-pass overwrite (0x00, 0xFF, Random, 0x96, 0x00, 0xFF, Random) designed for magnetic hard disks; slow on large drives.",
        .pass_count = 7,
        .recommends_hdd_only = true,
        .passes = {
            { DISK_PASS_ZERO,   0x00, "Zero Fill (0x00)" },
            { DISK_PASS_ONES,   0xFF, "Ones Fill (0xFF)" },
            { DISK_PASS_RANDOM, 0x00, "Cryptographic Random" },
            { DISK_PASS_BYTE,   0x96, "Fixed Pattern (0x96)" },
            { DISK_PASS_ZERO,   0x00, "Zero Fill (0x00)" },
            { DISK_PASS_ONES,   0xFF, "Ones Fill (0xFF)" },
            { DISK_PASS_RANDOM, 0x00, "Cryptographic Random" },
        },
    },
};

size_t disk_wipe_method_count(void) {
    return DISK_WIPE_METHOD_COUNT;
}

const disk_wipe_method_def *disk_wipe_method_get(disk_wipe_method method) {
    if (method < 0 || method >= DISK_WIPE_METHOD_COUNT) return NULL;
    return &k_wipe_methods[method];
}

/* ---------------- Safety & validation guards ---------------- */

static void set_reason(char *reason, size_t cap, const char *msg) {
    if (reason && cap > 0) {
        snprintf(reason, cap, "%s", msg ? msg : "");
    }
}

bool disk_can_wipe_entire_disk(const disk_drive_info *drive, int system_disk_index,
                               char *reason, size_t reason_cap) {
    set_reason(reason, reason_cap, "");
    if (!drive) {
        set_reason(reason, reason_cap, "No drive selected.");
        return false;
    }
    if (drive->disk_index < 0) {
        set_reason(reason, reason_cap, "Invalid physical disk number.");
        return false;
    }
    if (drive->is_system_disk || (system_disk_index >= 0 && drive->disk_index == system_disk_index)) {
        set_reason(reason, reason_cap,
                   "Protected: Windows system disk cannot be full-wiped. Use Free Space Wipe instead.");
        return false;
    }
    /* Conservative guard: if system disk could not be resolved, never expose Disk 0 */
    if (system_disk_index < 0 && drive->disk_index == 0) {
        set_reason(reason, reason_cap,
                   "Protected: System disk could not be verified, so Disk 0 is locked against full wipe.");
        return false;
    }
    if (drive->hosts_winkit) {
        set_reason(reason, reason_cap,
                   "Protected: WinKit is currently running from this drive.");
        return false;
    }
    if (drive->has_pagefile) {
        set_reason(reason, reason_cap,
                   "Protected: This drive hosts an active Windows paging file.");
        return false;
    }
    if (drive->is_read_only) {
        set_reason(reason, reason_cap,
                   "Drive is write-protected or marked read-only.");
        return false;
    }
    if (drive->size_bytes == 0) {
        set_reason(reason, reason_cap,
                   "No media or zero capacity reported by this drive.");
        return false;
    }
    return true;
}

bool disk_can_wipe_free_space(const disk_volume_info *vol, char *reason, size_t reason_cap) {
    set_reason(reason, reason_cap, "");
    if (!vol || !vol->root_path[0]) {
        set_reason(reason, reason_cap, "No volume selected.");
        return false;
    }
    if (vol->is_read_only) {
        set_reason(reason, reason_cap, "Volume is read-only or write-protected.");
        return false;
    }
    if (vol->total_bytes == 0) {
        set_reason(reason, reason_cap, "Volume has no usable capacity.");
        return false;
    }
    uint64_t min_free = vol->is_system_volume ? (64ULL * 1024ULL * 1024ULL) : (2ULL * 1024ULL * 1024ULL);
    if (vol->free_bytes <= min_free) {
        set_reason(reason, reason_cap, "Not enough free space available to wipe safely.");
        return false;
    }
    return true;
}

bool disk_has_capacity_issue(const disk_drive_info *drive, uint64_t *missing_bytes_out) {
    if (missing_bytes_out) *missing_bytes_out = 0;
    if (!drive || drive->size_bytes == 0 || drive->is_system_disk) return false;

    uint64_t mounted = 0;
    for (size_t i = 0; i < drive->volume_count; ++i) {
        mounted += drive->volumes[i].total_bytes;
    }
    uint64_t missing = (drive->size_bytes > mounted) ? (drive->size_bytes - mounted) : 0;
    if (missing_bytes_out) *missing_bytes_out = missing;

    /* RAW / unallocated / Linux-only disk with no mounted Windows volumes */
    if (drive->volume_count == 0) {
        return true;
    }
    /* Significant unallocated or hidden space (> 32 MiB AND > 8% of physical disk) */
    if (missing > (32ULL * 1024ULL * 1024ULL) &&
        (double)mounted < (double)drive->size_bytes * 0.92) {
        return true;
    }
    /* Removable flash drive / SD card split into multiple partitions */
    if (drive->category == DISK_CAT_USB_REMOVABLE &&
        (drive->partition_count > 1 || drive->volume_count > 1)) {
        return true;
    }
    return false;
}

void disk_wipe_expected_confirm_phrase(int disk_index, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (disk_index < 0) {
        out[0] = '\0';
        return;
    }
    snprintf(out, cap, "WIPE DISK %d", disk_index);
}

bool disk_wipe_confirm_matches(int disk_index, const char *typed) {
    if (disk_index < 0 || !typed) return false;
    char expected[32];
    disk_wipe_expected_confirm_phrase(disk_index, expected, sizeof expected);

    /* Trim leading/trailing spaces on user input */
    while (*typed == ' ' || *typed == '\t') ++typed;
    size_t len = strlen(typed);
    while (len > 0 && (typed[len - 1] == ' ' || typed[len - 1] == '\t')) --len;
    if (len == 0 || len >= 64) return false;

    char cleaned[64];
    memcpy(cleaned, typed, len);
    cleaned[len] = '\0';
    return winkit_str_eq_ci(cleaned, expected);
}

bool disk_is_valid_volume_label(const char *label, disk_format_fs fs) {
    if (!label) return true; /* Empty label is allowed (defaults to no label) */
    size_t len = strlen(label);
    size_t max_len = (fs == DISK_FS_NTFS) ? 32 : 11;
    if (len > max_len) return false;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)label[i];
        bool ok = (c >= 'A' && c <= 'Z') ||
                  (c >= 'a' && c <= 'z') ||
                  (c >= '0' && c <= '9') ||
                  c == ' ' || c == '-' || c == '_';
        if (!ok) return false;
    }
    return true;
}

bool disk_fs_supports_capacity(disk_format_fs fs, uint64_t size_bytes) {
    if (fs == DISK_FS_FAT32) {
        /* Windows built-in format limits FAT32 volumes to 32 GiB */
        return size_bytes > 0 && size_bytes <= (32ULL * 1024ULL * 1024ULL * 1024ULL);
    }
    return size_bytes > 0;
}

bool disk_part_style_supports_capacity(bool use_gpt, uint64_t size_bytes) {
    if (use_gpt) return size_bytes > 0;
    /* MBR 32-bit LBA maxes out at 2 TiB (with 512B sectors) */
    return size_bytes > 0 && size_bytes <= (2ULL * 1024ULL * 1024ULL * 1024ULL * 1024ULL);
}

/* ---------------- Formatting helpers ---------------- */

void disk_format_speed(double bytes_per_sec, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (!isfinite(bytes_per_sec) || bytes_per_sec <= 0.0) {
        snprintf(out, cap, "—");
        return;
    }
    const double kb = 1024.0;
    const double mb = kb * 1024.0;
    const double gb = mb * 1024.0;
    if (bytes_per_sec >= gb) {
        snprintf(out, cap, "%.2f GB/s", bytes_per_sec / gb);
    } else if (bytes_per_sec >= mb) {
        snprintf(out, cap, "%.1f MB/s", bytes_per_sec / mb);
    } else if (bytes_per_sec >= kb) {
        snprintf(out, cap, "%.0f KB/s", bytes_per_sec / kb);
    } else {
        snprintf(out, cap, "%.0f B/s", bytes_per_sec);
    }
}

void disk_format_eta(double seconds, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (!isfinite(seconds) || seconds < 0.0) {
        snprintf(out, cap, "—");
        return;
    }
    uint64_t total = (uint64_t)(seconds + 0.5);
    uint64_t h = total / 3600ULL;
    uint64_t m = (total % 3600ULL) / 60ULL;
    uint64_t s = total % 60ULL;
    if (h > 0) {
        snprintf(out, cap, "%lluh %02llum %02llus",
                 (unsigned long long)h, (unsigned long long)m, (unsigned long long)s);
    } else if (m > 0) {
        snprintf(out, cap, "%llum %02llus",
                 (unsigned long long)m, (unsigned long long)s);
    } else {
        snprintf(out, cap, "%llus", (unsigned long long)s);
    }
}
