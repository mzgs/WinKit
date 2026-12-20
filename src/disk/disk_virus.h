#ifndef WINKIT_DISK_VIRUS_H
#define WINKIT_DISK_VIRUS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    DISK_THREAT_AUTORUN = 0,        /* autorun.inf with open/shellexecute/shell directives */
    DISK_THREAT_SHORTCUT_WORM,      /* .lnk targeting cmd/powershell/wscript/mshta/scripts */
    DISK_THREAT_FOLDER_CLONE,       /* .exe/.scr/.pif cloning a hidden folder or known worm name */
    DISK_THREAT_DOUBLE_EXT,         /* Double-extension masquerade (e.g. photo.jpg.exe) */
    DISK_THREAT_SUSPICIOUS_SCRIPT,  /* Root-level .vbs/.vbe/.js/.jse/.wsf/.wsh/.hta/.pif/.scr */
    DISK_THREAT_HIDDEN_PAYLOAD,     /* Hidden+System executable/script on USB root or worm folder */
    DISK_THREAT_HIDDEN_USER_ITEM,   /* Hidden/System user file or folder to UNHIDE (never deleted) */
} disk_threat_kind;

typedef enum {
    DISK_THREAT_ACTION_DELETE = 0,  /* Delete malicious file */
    DISK_THREAT_ACTION_UNHIDE,      /* Strip HIDDEN/SYSTEM attributes to restore visibility */
} disk_threat_action;

typedef struct {
    disk_threat_kind kind;
    disk_threat_action action;
    char rel_path[260];
    char full_path[520];
    char reason[192];
    uint64_t size_bytes;
    bool is_dir;
    bool selected;
} disk_virus_finding;

typedef struct {
    char volume_root[16];           /* e.g. "E:\\" */
    disk_virus_finding *items;
    size_t count;
    size_t cap;
    size_t threat_count;            /* Items with DISK_THREAT_ACTION_DELETE */
    size_t unhide_count;            /* Items with DISK_THREAT_ACTION_UNHIDE */
    size_t scanned_entries;
    char error[256];
} disk_virus_report;

typedef struct {
    size_t threats_removed;
    size_t items_unhidden;
    size_t failed_count;
    char summary[256];
    char error[256];
} disk_virus_clean_result;

typedef struct {
    bool available;
    bool succeeded;
    bool threats_found;
    uint32_t exit_code;
    char summary[256];
    char detail[512];
} disk_defender_result;

/* Report lifecycle */
void disk_virus_report_init(disk_virus_report *rep);
void disk_virus_report_clear(disk_virus_report *rep);
void disk_virus_report_free(disk_virus_report *rep);
bool disk_virus_report_copy(disk_virus_report *dst, const disk_virus_report *src);
bool disk_virus_report_push(disk_virus_report *rep, const disk_virus_finding *item);

/* Pure classification & safety helpers (unit-testable) */
const char *disk_threat_kind_label(disk_threat_kind kind);
bool disk_virus_is_safe_volume_root(const char *root_path, char sys_drive_letter);
bool disk_virus_is_system_metadata_name(const char *name);
bool disk_virus_has_double_extension(const char *filename);
bool disk_virus_is_known_worm_name(const char *filename);
bool disk_virus_is_suspicious_root_script(const char *filename);
bool disk_virus_inspect_autorun_content(const char *content, char *reason_out, size_t reason_cap);
bool disk_virus_is_malicious_lnk_target(const char *target_path, const char *args,
                                        char *reason_out, size_t reason_cap);

/* Scan & clean operations (safe on non-system volumes or sandbox directories) */
bool disk_virus_scan_directory(const char *root_dir, bool enforce_non_system_volume,
                               disk_virus_report *out);
bool disk_virus_clean_selected(const disk_virus_report *report, const bool *selected_flags,
                               size_t flag_count, bool enforce_non_system_volume,
                               disk_virus_clean_result *out);

/* Microsoft Defender Antivirus CLI scan (MpCmdRun.exe -Scan -ScanType 3 -File <path>) */
bool disk_virus_defender_available(void);
bool disk_virus_run_defender_scan(const char *target_path, const volatile bool *cancel_flag,
                                  disk_defender_result *out);

#endif
