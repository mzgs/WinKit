#ifndef WINKIT_REPAIR_MODEL_H
#define WINKIT_REPAIR_MODEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    REPAIR_CAT_INTEGRITY = 0,
    REPAIR_CAT_UPDATE,
    REPAIR_CAT_NETWORK,
    REPAIR_CAT_SHELL,
    REPAIR_CAT_COUNT,
} repair_category;

typedef enum {
    REPAIR_RISK_SAFE = 0,
    REPAIR_RISK_MODERATE,
    REPAIR_RISK_DISRUPTIVE,
} repair_risk;

typedef enum {
    REPAIR_TASK_DISM_CHECK = 0,
    REPAIR_TASK_DISM_SCAN,
    REPAIR_TASK_DISM_RESTORE,
    REPAIR_TASK_SFC_SCANNOW,
    REPAIR_TASK_FULL_INTEGRITY,
    REPAIR_TASK_WU_RESET,
    REPAIR_TASK_NET_FLUSH_DNS,
    REPAIR_TASK_NET_RENEW_IP,
    REPAIR_TASK_NET_STACK_RESET,
    REPAIR_TASK_ICON_THUMB_CACHE,
    REPAIR_TASK_PRINT_SPOOLER,
    REPAIR_TASK_STORE_CACHE,
    REPAIR_TASK_TIME_SYNC,
    REPAIR_TASK_CHKDSK_CHECK,
    REPAIR_TASK_COUNT,
} repair_task_id;

typedef enum {
    REPAIR_RUN_NONE = 0,
    REPAIR_RUN_QUEUED,
    REPAIR_RUN_RUNNING,
    REPAIR_RUN_OK,
    REPAIR_RUN_FAILED,
    REPAIR_RUN_CANCELLED,
} repair_run_state;

typedef struct {
    repair_task_id id;
    const char *slug;
    const char *name;
    const char *description;
    const char *command_preview;
    const char *duration_hint;
    repair_category category;
    repair_risk risk;
    bool needs_admin;
    bool needs_confirm;
    bool recommends_reboot;
} repair_task_def;

typedef struct {
    uint32_t sequence_number;
    char description[160];
    char created_display[40];
    char raw_time[48];
    uint32_t restore_point_type;
    uint32_t event_type;
} repair_restore_point;

typedef struct {
    repair_restore_point *items;
    size_t count;
    size_t cap;
} repair_restore_point_list;

typedef struct {
    bool queried;
    bool has_shadow_storage;
    char drive_label[16];
    char used_text[48];
    char allocated_text[48];
    char max_text[48];
} repair_protection_info;

/* ---------------- Catalog & labels ---------------- */

size_t repair_task_count(void);
const repair_task_def *repair_task_get(size_t index);
int repair_task_find(const char *slug);

const char *repair_category_label(repair_category cat);
const char *repair_category_icon(repair_category cat);
const char *repair_risk_label(repair_risk risk);
const char *repair_rp_type_label(uint32_t rp_type);

/* ---------------- Restore Point list lifecycle ---------------- */

void repair_rp_list_init(repair_restore_point_list *list);
void repair_rp_list_free(repair_restore_point_list *list);
bool repair_rp_list_push(repair_restore_point_list *list, const repair_restore_point *rp);
bool repair_rp_list_copy(repair_restore_point_list *dst, const repair_restore_point_list *src);

/* ---------------- Pure parsers & decoders (unit-testable) ---------------- */

/* Format WMI DMTF ("20261218073000.000000-000"), .NET "/Date(ms)/", or ISO timestamps. */
bool repair_format_timestamp(const char *raw, char *out, size_t cap);

/* Parse PowerShell ConvertTo-Json output from Win32 SystemRestore / Get-ComputerRestorePoint.
 * Sorts results newest-first by sequence_number descending. */
bool repair_parse_restore_points_json(const char *json, repair_restore_point_list *out);

/* Parse `vssadmin list shadowstorage` output for used/allocated/maximum shadow storage. */
bool repair_parse_shadow_storage(const char *vss_output, repair_protection_info *out);

/* Decode process stdout bytes (handling UTF-16LE as emitted by sfc.exe as well as UTF-8/ASCII)
 * into clean UTF-8 text safe for cui_terminal. Returns bytes written (excluding NUL). */
size_t repair_decode_process_output(const uint8_t *raw, size_t raw_len,
                                    char *out, size_t out_cap);

#endif
