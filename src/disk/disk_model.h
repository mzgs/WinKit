#ifndef WINKIT_DISK_MODEL_H
#define WINKIT_DISK_MODEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    DISK_MAX_VOLUMES_PER_DISK = 16,
    DISK_MAX_PASSES = 7,
    DISK_WIPE_LABEL_MAX = 32,
};

typedef enum {
    DISK_CAT_INTERNAL = 0,
    DISK_CAT_EXTERNAL_DRIVE,  /* External HDD / External SSD (USB/FireWire fixed media) */
    DISK_CAT_USB_REMOVABLE,   /* USB Flash Drive, SD / MicroSD / MMC removable media */
    DISK_CAT_VIRTUAL,         /* Virtual Disk / VHD / Storage Spaces / iSCSI */
    DISK_CAT_COUNT,
} disk_category;

typedef enum {
    DISK_PART_UNKNOWN = 0,
    DISK_PART_MBR,
    DISK_PART_GPT,
    DISK_PART_RAW,
} disk_partition_style;

typedef enum {
    DISK_WIPE_SCOPE_ENTIRE_DRIVE = 0,
    DISK_WIPE_SCOPE_FREE_SPACE,
    DISK_WIPE_SCOPE_COUNT,
} disk_wipe_scope;

typedef enum {
    DISK_WIPE_ZERO_1PASS = 0,     /* 1 pass: 0x00 (NIST 800-88 Clear) */
    DISK_WIPE_RANDOM_1PASS,       /* 1 pass: CSPRNG random bytes */
    DISK_WIPE_DOD_3PASS,          /* 3 passes: 0x00, 0xFF, Random (DoD 5220.22-M) */
    DISK_WIPE_DOD_7PASS,          /* 7 passes: 0x00, 0xFF, Rand, 0x96, 0x00, 0xFF, Rand (DoD ECE) */
    DISK_WIPE_METHOD_COUNT,
} disk_wipe_method;

typedef enum {
    DISK_PASS_ZERO = 0,
    DISK_PASS_ONES,
    DISK_PASS_BYTE,
    DISK_PASS_RANDOM,
} disk_pass_kind;

typedef enum {
    DISK_FS_EXFAT = 0,
    DISK_FS_NTFS,
    DISK_FS_FAT32,
    DISK_FS_COUNT,
} disk_format_fs;

typedef struct {
    disk_pass_kind kind;
    uint8_t byte_value;
    const char *label;
} disk_wipe_pass_spec;

typedef struct {
    disk_wipe_method id;
    const char *slug;
    const char *name;
    const char *badge;
    const char *short_desc;
    const char *detail_desc;
    int pass_count;
    bool recommends_hdd_only;     /* True for multi-pass (3/7) to display SSD wear advisory */
    disk_wipe_pass_spec passes[DISK_MAX_PASSES];
} disk_wipe_method_def;

typedef struct {
    char root_path[16];           /* e.g. "C:\\" */
    char volume_guid[64];         /* e.g. "\\\\?\\Volume{...}\\" */
    char label[64];
    char filesystem[32];          /* "NTFS", "exFAT", "FAT32", "ReFS" */
    uint64_t total_bytes;
    uint64_t free_bytes;
    uint64_t used_bytes;
    float used_percent;
    int disk_index;               /* PhysicalDrive index, or -1 if unknown */
    uint32_t drive_type;          /* Win32 DRIVE_FIXED, DRIVE_REMOVABLE, etc. */
    bool is_system_volume;        /* Hosts Windows OS directory */
    bool hosts_winkit;            /* Hosts running winkit.exe */
    bool is_read_only;
} disk_volume_info;

typedef struct {
    int disk_index;               /* N for \\.\PhysicalDriveN */
    char device_path[64];         /* "\\\\.\\PhysicalDriveN" */
    char model[160];
    char vendor[64];
    char serial[96];
    char firmware[48];
    char bus_type[32];            /* "NVMe", "SATA", "USB", "SD", "Virtual", ... */
    char media_type[32];          /* "NVMe SSD", "SSD", "HDD", "USB Flash", ... */
    char pnp_instance_id[224];
    disk_category category;
    disk_partition_style part_style;
    uint32_t partition_count;
    uint32_t sector_size;         /* Logical bytes per sector (512 or 4096) */
    uint64_t size_bytes;
    bool is_removable;
    bool is_ssd;
    bool trim_enabled;
    bool is_system_disk;          /* Hosts Windows OS / Boot volume (HARD-PROTECTED) */
    bool hosts_winkit;            /* Hosts running winkit.exe */
    bool has_pagefile;            /* Hosts active Windows pagefile */
    bool is_read_only;            /* Write-protected media or read-only attribute */
    bool is_offline;
    bool can_eject;               /* Safe eject supported (USB / removable / external) */

    /* Summary of mounted volumes belonging to this physical disk */
    char drive_letters[64];       /* e.g. "E:, F:" */
    size_t volume_count;
    disk_volume_info volumes[DISK_MAX_VOLUMES_PER_DISK];
} disk_drive_info;

typedef struct {
    disk_drive_info *drives;
    size_t drive_count;
    size_t drive_cap;

    disk_volume_info *volumes;
    size_t volume_count;
    size_t volume_cap;

    int system_disk_index;        /* Physical disk index of Windows OS, or -1 if unresolved */
    int winkit_disk_index;        /* Physical disk index hosting winkit.exe, or -1 */
    char collected_at[32];
} disk_inventory;

/* Inventory lifecycle */
void disk_inventory_init(disk_inventory *inv);
void disk_inventory_free(disk_inventory *inv);
void disk_inventory_clear(disk_inventory *inv);
bool disk_inventory_copy(disk_inventory *dst, const disk_inventory *src);
bool disk_inventory_push_drive(disk_inventory *inv, const disk_drive_info *drive);
bool disk_inventory_push_volume(disk_inventory *inv, const disk_volume_info *vol);

/* Classification & display helpers */
disk_category disk_classify_device(const char *bus_type, bool is_removable);
const char *disk_category_label(disk_category cat);
const char *disk_category_short_label(disk_category cat);
const char *disk_part_style_label(disk_partition_style style);
const char *disk_format_fs_label(disk_format_fs fs);
const char *disk_format_fs_arg(disk_format_fs fs);
void disk_trim_and_sanitize(char *s);

/* Wipe method catalog */
size_t disk_wipe_method_count(void);
const disk_wipe_method_def *disk_wipe_method_get(disk_wipe_method method);

/* Safety & validation guards */
bool disk_can_wipe_entire_disk(const disk_drive_info *drive, int system_disk_index,
                               char *reason, size_t reason_cap);
bool disk_can_wipe_free_space(const disk_volume_info *vol, char *reason, size_t reason_cap);
bool disk_has_capacity_issue(const disk_drive_info *drive, uint64_t *missing_bytes_out);
void disk_wipe_expected_confirm_phrase(int disk_index, char *out, size_t cap);
bool disk_wipe_confirm_matches(int disk_index, const char *typed);
bool disk_is_valid_volume_label(const char *label, disk_format_fs fs);
bool disk_fs_supports_capacity(disk_format_fs fs, uint64_t size_bytes);
bool disk_part_style_supports_capacity(bool use_gpt, uint64_t size_bytes);

/* Formatting helpers */
void disk_format_speed(double bytes_per_sec, char *out, size_t cap);
void disk_format_eta(double seconds, char *out, size_t cap);

#endif
