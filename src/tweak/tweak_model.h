#ifndef WINKIT_TWEAK_MODEL_H
#define WINKIT_TWEAK_MODEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    TWEAK_CAT_PRIVACY = 0,
    TWEAK_CAT_AI,
    TWEAK_CAT_UI,
    TWEAK_CAT_PERFORMANCE,
    TWEAK_CAT_GAMING,
    TWEAK_CAT_NETWORK,
    TWEAK_CAT_COUNT,
} tweak_category;

typedef enum {
    TWEAK_RISK_SAFE = 0,
    TWEAK_RISK_ADVANCED,
} tweak_risk;

typedef enum {
    TWEAK_PRESET_RECOMMENDED = 1u << 0,
    TWEAK_PRESET_GAMING      = 1u << 1,
    TWEAK_PRESET_MINIMAL     = 1u << 2,
    TWEAK_PRESET_PRIVACY     = 1u << 3,
} tweak_preset_bit;

typedef enum {
    TWEAK_HIVE_HKCU = 0,
    TWEAK_HIVE_HKLM,
} tweak_reg_hive;

typedef enum {
    TWEAK_OP_REG_DWORD = 0,
    TWEAK_OP_REG_SZ,
    TWEAK_OP_REG_KEY_DEFAULT_EMPTY, /* Apply: create key + "" default; Revert: delete subkey tree */
    TWEAK_OP_SERVICE_START,         /* Win32 SCM service Start DWORD (subkey = service name) + stop/start */
    TWEAK_OP_POWER_HIGH_PERF,       /* powercfg High Performance vs Balanced */
    TWEAK_OP_HIBERNATE_OFF,         /* powercfg /hibernate off vs on */
    TWEAK_OP_FSUTIL_LAST_ACCESS,    /* fsutil behavior set disablelastaccess 1 vs 2 */
    TWEAK_OP_TELEMETRY_TASKS,       /* Disable/Enable 8 Windows telemetry scheduled tasks */
    TWEAK_OP_REG_SUBKEYS_DWORD,     /* Set DWORD value on all direct subkeys of subkey (if present) */
    TWEAK_OP_FIREWALL_RULE_GROUP,   /* Enable/Disable a Windows Firewall rule group (subkey = group ID) */
} tweak_op_kind;

typedef struct {
    const char *task_path;
    const char *task_name;
} tweak_sched_task;

typedef struct {
    tweak_op_kind kind;
    tweak_reg_hive hive;
    const char *subkey;
    const char *value_name;
    uint32_t apply_dword;
    uint32_t revert_dword;
    const char *apply_sz;
    const char *revert_sz;
    bool has_revert_value; /* If false, reverting removes the registry value */
} tweak_op;

typedef struct {
    const char *id;
    const char *name;
    const char *description;
    tweak_category category;
    tweak_risk risk;
    uint32_t presets;
    bool needs_admin;
    bool needs_explorer_restart;
    bool needs_reboot;
    const tweak_op *ops;
    size_t op_count;
} tweak_def;

typedef enum {
    TWEAK_STATE_UNKNOWN = 0,
    TWEAK_STATE_DEFAULT,
    TWEAK_STATE_APPLIED,
    TWEAK_STATE_PARTIAL,
} tweak_state;

enum {
    TWEAK_MAX_ITEMS = 96,
};

size_t tweak_catalog_count(void);
const tweak_def *tweak_catalog_get(size_t index);
int tweak_catalog_find(const char *id);

size_t tweak_telemetry_task_count(void);
const tweak_sched_task *tweak_telemetry_task_get(size_t index);

const char *tweak_category_label(tweak_category cat);
const char *tweak_category_icon(tweak_category cat);
const char *tweak_risk_label(tweak_risk risk);
const char *tweak_hive_label(tweak_reg_hive hive);
const char *tweak_state_label(tweak_state st);

bool tweak_str_eq_ci(const char *a, const char *b);
bool tweak_str_contains_ci(const char *text, const char *query);

tweak_state tweak_eval_state(size_t matched_ops, size_t total_ops);
void tweak_format_op_summary(const tweak_op *op, bool for_apply, char *out, size_t cap);

/* Profile JSON export / import (caller frees returned string from tweak_profile_to_json). */
char *tweak_profile_to_json(const bool *desired, size_t count);
bool tweak_profile_from_json(const char *json, bool *desired_out, size_t count, size_t *matched_out);

#endif
