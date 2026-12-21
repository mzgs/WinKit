#ifndef WINKIT_POWER_MODEL_H
#define WINKIT_POWER_MODEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---------------- GUID Helpers (platform-independent layout) ---------------- */

typedef struct {
    uint32_t data1;
    uint16_t data2;
    uint16_t data3;
    uint8_t data4[8];
} power_guid;

/* Format a GUID as canonical lowercase "xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx". */
bool power_format_guid(const power_guid *guid, char *out, size_t cap);

/* Parse a GUID string (with or without surrounding { } braces, case-insensitive). */
bool power_parse_guid(const char *str, power_guid *out);

bool power_guid_equals(const power_guid *a, const power_guid *b);

/* Well-known Windows Power Scheme checks. */
bool power_is_builtin_scheme_guid(const char *guid_str);
bool power_is_ultimate_scheme(const char *guid_str, const char *name);

/* ---------------- Power Plans & Active Plan Settings ---------------- */

typedef struct {
    char guid[48];
    char name[160];
    char description[320];
    bool is_active;
    bool is_builtin;    /* Balanced, High performance, or Power saver */
    bool is_ultimate;   /* Ultimate Performance scheme */
} power_plan_item;

typedef struct {
    power_plan_item *items;
    size_t count;
    size_t cap;
} power_plan_list;

void power_plan_list_init(power_plan_list *list);
void power_plan_list_free(power_plan_list *list);
void power_plan_list_clear(power_plan_list *list);
bool power_plan_list_push(power_plan_list *list, const power_plan_item *item);
bool power_plan_list_copy(const power_plan_list *src, power_plan_list *dst);

typedef struct {
    bool valid;
    char scheme_guid[48];
    char scheme_name[160];

    /* Display turn-off timeout in minutes (0 = Never) */
    bool has_display_timeout;
    uint32_t display_timeout_ac_min;
    uint32_t display_timeout_dc_min;

    /* Sleep timeout in minutes (0 = Never) */
    bool has_sleep_timeout;
    uint32_t sleep_timeout_ac_min;
    uint32_t sleep_timeout_dc_min;

    /* Maximum Processor State % (0..100; UI edits 50..100) */
    bool has_cpu_max;
    uint32_t cpu_max_ac_pct;
    uint32_t cpu_max_dc_pct;

    /* Minimum Processor State % (0..100) */
    bool has_cpu_min;
    uint32_t cpu_min_ac_pct;
    uint32_t cpu_min_dc_pct;

    /* Processor Performance Boost Mode (Windows value: 0, 1, 2, 3, 4, 5, 6) */
    bool has_boost_mode;
    uint32_t boost_mode_ac;
    uint32_t boost_mode_dc;

    /* Lid Close Action (0=Do nothing, 1=Sleep, 2=Hibernate, 3=Shut down) */
    bool has_lid_action;
    uint32_t lid_action_ac;
    uint32_t lid_action_dc;
} power_plan_settings;

uint32_t power_seconds_to_minutes(uint32_t seconds);
uint32_t power_minutes_to_seconds(uint32_t minutes);

/* Map Windows PERFBOOSTMODE indices <-> 4-item UI combo (Disabled/Enabled/Aggressive/Efficient Aggressive). */
int power_boost_mode_to_ui_index(uint32_t win_val);
uint32_t power_boost_mode_from_ui_index(int ui_idx);
const char *power_boost_mode_label(uint32_t win_val);

const char *power_lid_action_label(uint32_t win_val);
void power_format_timeout_min(uint32_t minutes, char *out, size_t cap);

/* ---------------- Battery Health Model ---------------- */

typedef enum {
    POWER_AC_UNKNOWN = 0,
    POWER_AC_OFFLINE,
    POWER_AC_ONLINE,
} power_ac_status;

typedef struct {
    bool present;
    uint32_t battery_count;
    power_ac_status ac_status;
    bool battery_saver_on;

    char name[128];
    char manufacturer[128];
    char serial_number[64];
    char chemistry_raw[8];
    char chemistry_label[48];

    bool capacity_relative;
    uint32_t design_capacity_mwh;
    uint32_t full_charged_capacity_mwh;
    bool has_health;
    float health_pct;          /* 0.0 .. 100.0 */
    float wear_pct;            /* 0.0 .. 100.0 (100 - health_pct) */

    bool has_cycle_count;
    uint32_t cycle_count;

    bool has_current_charge;
    uint32_t current_charge_mwh;
    bool has_charge_pct;
    float charge_pct;          /* 0.0 .. 100.0 */

    bool has_rate;
    int32_t rate_mw;           /* >0 charging, <0 discharging, 0 idle */

    bool has_voltage;
    uint32_t voltage_mv;

    bool is_charging;
    bool is_discharging;
    bool is_critical;

    bool has_estimated_time;
    uint32_t estimated_seconds;
} power_battery_info;

/* Format 4-byte ACPI/SMBIOS battery chemistry identifier (e.g. "LION", "LiP "). */
void power_format_chemistry(const char *raw4, char *out, size_t cap);

/* Compute derived health %, wear %, charge %, chemistry label, and estimated runtime. */
void power_compute_battery_metrics(power_battery_info *info);

const char *power_battery_health_grade(float health_pct, bool has_health);
const char *power_battery_status_label(const power_battery_info *info);
void power_format_duration(uint32_t seconds, char *out, size_t cap);

/* ---------------- Sleep & Wake Troubleshooter Models ---------------- */

typedef enum {
    POWER_REQ_DISPLAY = 0,
    POWER_REQ_SYSTEM,
    POWER_REQ_AWAYMODE,
    POWER_REQ_EXECUTION,
    POWER_REQ_PERFBOOST,
    POWER_REQ_ACTIVELOCKSCREEN,
    POWER_REQ_OTHER,
} power_request_category;

const char *power_request_category_label(power_request_category cat);

typedef struct {
    power_request_category category;
    char caller_type[32];
    char caller[260];
    char short_name[128];
    char reason[256];
} power_request_item;

typedef struct {
    power_request_item *items;
    size_t count;
    size_t cap;
} power_request_list;

void power_request_list_init(power_request_list *list);
void power_request_list_free(power_request_list *list);
void power_request_list_clear(power_request_list *list);
bool power_request_list_push(power_request_list *list, const power_request_item *item);
bool power_request_list_copy(const power_request_list *src, power_request_list *dst);

typedef struct {
    char owner_type[32];
    char owner[260];
    char short_name[128];
    char expires_at[128];
    char reason[320];
} power_waketimer_item;

typedef struct {
    power_waketimer_item *items;
    size_t count;
    size_t cap;
} power_waketimer_list;

void power_waketimer_list_init(power_waketimer_list *list);
void power_waketimer_list_free(power_waketimer_list *list);
void power_waketimer_list_clear(power_waketimer_list *list);
bool power_waketimer_list_push(power_waketimer_list *list, const power_waketimer_item *item);
bool power_waketimer_list_copy(const power_waketimer_list *src, power_waketimer_list *dst);

typedef struct {
    int history_count;
    int source_count;
    char source_type[64];
    char friendly_name[192];
    char description[256];
    char instance_path[260];
    char manufacturer[128];
    char summary[320];
    char raw_text[2048];
} power_lastwake_info;

typedef struct {
    char name[256];
} power_wake_device_item;

typedef struct {
    power_wake_device_item *items;
    size_t count;
    size_t cap;
} power_wake_device_list;

void power_wake_device_list_init(power_wake_device_list *list);
void power_wake_device_list_free(power_wake_device_list *list);
void power_wake_device_list_clear(power_wake_device_list *list);
bool power_wake_device_list_push(power_wake_device_list *list, const power_wake_device_item *item);
bool power_wake_device_list_copy(const power_wake_device_list *src, power_wake_device_list *dst);

/* Pure parsers for powercfg CLI outputs (unit-testable). */
size_t power_parse_requests(const char *text, power_request_list *out, bool *requires_admin_out);
size_t power_parse_waketimers(const char *text, power_waketimer_list *out);
bool power_parse_lastwake(const char *text, power_lastwake_info *out);
size_t power_parse_wake_armed(const char *text, power_wake_device_list *out);

/* Validate device name before passing to `powercfg /devicedisablewake`. */
bool power_is_safe_device_name(const char *name);

/* Export full Power & Battery snapshot as pretty-printed JSON (caller must free()). */
char *power_export_snapshot_json(const power_plan_list *plans,
                                 const power_plan_settings *settings,
                                 bool hibernation_enabled,
                                 const power_battery_info *battery,
                                 const power_lastwake_info *lastwake,
                                 const power_request_list *requests,
                                 const power_waketimer_list *timers,
                                 const power_wake_device_list *wake_devices);

#endif
