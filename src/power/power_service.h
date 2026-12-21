#ifndef WINKIT_POWER_SERVICE_H
#define WINKIT_POWER_SERVICE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "power_model.h"

typedef struct power_service power_service;

typedef enum {
    POWER_EVENT_OK = 0,
    POWER_EVENT_WARN,
    POWER_EVENT_ERROR,
} power_event_level;

typedef struct {
    power_event_level level;
    char message[256];
} power_event;

typedef struct {
    bool is_admin;
    bool hibernation_supported;
    bool hibernation_enabled;
    uint64_t hiberfile_bytes;

    bool plans_busy;
    bool plans_loaded;
    uint64_t plans_gen;
    char plans_error[256];

    bool battery_busy;
    bool battery_loaded;
    uint64_t battery_gen;
    char battery_error[256];

    bool wake_busy;
    bool wake_loaded;
    uint64_t wake_gen;
    char wake_error[256];
    bool requests_requires_admin;

    bool action_busy;
    size_t queued_actions;
    char active_action_label[160];

    char last_battery_report_path[1024];
} power_service_status;

power_service *power_service_create(const char *settings_dir);
void power_service_destroy(power_service *svc);

void power_service_get_status(power_service *svc, power_service_status *out);
bool power_service_is_busy(power_service *svc);

/* Async scan requests (worker thread starts lazily on first request). */
void power_service_request_scan_plans(power_service *svc);
void power_service_request_scan_battery(power_service *svc);
void power_service_request_scan_wake(power_service *svc);
void power_service_request_scan_all(power_service *svc);

/* Thread-safe snapshot copies */
bool power_service_copy_plans(power_service *svc, power_plan_list *out);
bool power_service_copy_settings(power_service *svc, power_plan_settings *out);
bool power_service_copy_battery(power_service *svc, power_battery_info *out);
bool power_service_copy_wake(power_service *svc,
                             power_lastwake_info *lastwake_out,
                             power_request_list *requests_out,
                             power_waketimer_list *timers_out,
                             power_wake_device_list *devices_out);

/* Event & report-open polling for UI thread */
bool power_service_pop_event(power_service *svc, power_event *out);
bool power_service_consume_open_report(power_service *svc, char *path_out, size_t cap);

/* Async mutations (each records to winkit_history_record) */
bool power_service_activate_plan(power_service *svc, const char *guid_str, const char *plan_name);
bool power_service_delete_plan(power_service *svc, const char *guid_str, const char *plan_name);
bool power_service_unlock_ultimate_plan(power_service *svc);
bool power_service_set_hibernation(power_service *svc, bool enabled);
bool power_service_apply_plan_settings(power_service *svc, const power_plan_settings *desired);
bool power_service_generate_battery_report(power_service *svc);
bool power_service_disarm_wake_device(power_service *svc, const char *device_name);

/* Reusable synchronous hardware battery health query (can also be called by System Info).
 * Returns true if at least one system battery was detected; still fills AC status when false. */
bool power_query_battery_health(power_battery_info *out);

/* UTF-8 file export helper */
bool power_service_write_utf8_file(const char *path, const char *content);

#endif
