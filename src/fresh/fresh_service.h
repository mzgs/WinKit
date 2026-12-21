#ifndef WINKIT_FRESH_SERVICE_H
#define WINKIT_FRESH_SERVICE_H

#include "fresh_model.h"
#include "bloat_service.h"
#include "tweak_service.h"
#include "winget_service.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    FRESH_STEP_RESTORE_POINT = 0,
    FRESH_STEP_BLOAT,
    FRESH_STEP_TWEAKS,
    FRESH_STEP_RUNTIMES,
    FRESH_STEP_APPS,
    FRESH_STEP_UPGRADES,
    FRESH_STEP_COUNT,
} fresh_step_id;

typedef enum {
    FRESH_STEP_IDLE = 0,
    FRESH_STEP_PENDING,
    FRESH_STEP_RUNNING,
    FRESH_STEP_SUCCEEDED,
    FRESH_STEP_PARTIAL,
    FRESH_STEP_FAILED,
    FRESH_STEP_SKIPPED,
    FRESH_STEP_CANCELLED,
} fresh_step_status;

typedef struct {
    fresh_step_id id;
    bool planned;
    fresh_step_status status;
    size_t total_items;
    size_t completed_items;
    size_t succeeded_items;
    size_t failed_items;
    char detail[200];
} fresh_step_progress;

typedef struct {
    bool is_admin;

    /* System readiness scan state */
    bool scan_busy;
    bool scan_loaded;
    bool tweak_scan_busy;
    bool tweak_scan_loaded;
    size_t tweak_total;
    size_t tweak_applied;

    bool bloat_scan_busy;
    bool bloat_scan_loaded;
    size_t bloat_default_count;
    size_t bloat_oem_count;
    size_t bloat_xbox_count;
    char bloat_error[160];

    bool winget_scan_busy;
    bool winget_scan_loaded;
    winget_availability winget_avail;
    char winget_version[64];
    size_t winget_installed_count;
    size_t winget_updates_count;
    char winget_error[160];

    uint64_t readiness_generation;

    /* Pipeline run state */
    bool run_active;
    bool run_cancelling;
    bool run_completed;
    bool run_cancelled;
    int active_step_index;
    size_t steps_planned;
    size_t steps_done;
    size_t steps_failed;
    float progress;
    bool explorer_restart_recommended;
    bool reboot_recommended;
    uint64_t run_generation;

    bool has_pending_output;
} fresh_service_status;

typedef struct {
    bool cancelled;
    bool had_errors;
    bool changed_bloat;
    bool changed_tweaks;
    bool changed_apps;
    bool explorer_restart_needed;
    bool reboot_needed;
    char summary[240];
} fresh_run_event;

typedef struct fresh_service fresh_service;

const char *fresh_step_label(fresh_step_id id);
const char *fresh_step_status_label(fresh_step_status st);

fresh_service *fresh_service_create(const char *backup_dir);
void fresh_service_destroy(fresh_service *svc);

/* Optional non-owning shared winget_service (e.g. from Apps page) used to share
 * inventory snapshots and avoid running duplicate concurrent winget scans. */
void fresh_service_set_shared_winget(fresh_service *svc, winget_service *shared_winget);

/* Async readiness scan (tweaks, bloatware, installed WinGet packages & updates). */
void fresh_service_request_scan(fresh_service *svc);

/* Start executing the configured Fresh Install setup plan sequentially. */
bool fresh_service_start_run(fresh_service *svc, const fresh_plan *plan);
void fresh_service_cancel_run(fresh_service *svc);
void fresh_service_reset_run_state(fresh_service *svc);

/* Helpers for post-setup actions. */
bool fresh_service_restart_explorer(fresh_service *svc);
bool fresh_service_open_windows_update(void);

/* Thread-safe snapshots & polling for UI thread. */
void fresh_service_get_status(fresh_service *svc, fresh_service_status *out);
bool fresh_service_is_busy(fresh_service *svc);
size_t fresh_service_copy_steps(fresh_service *svc, fresh_step_progress *out, size_t cap);
size_t fresh_service_copy_tweak_states(fresh_service *svc, tweak_state *out, size_t cap);
bool fresh_service_copy_bloat_apps(fresh_service *svc, bloat_app_list *dst);
bool fresh_service_copy_installed_apps(fresh_service *svc, winget_package_list *dst);
bool fresh_service_copy_updates(fresh_service *svc, winget_package_list *dst);
size_t fresh_service_drain_output(fresh_service *svc, char *out, size_t cap);
bool fresh_service_pop_event(fresh_service *svc, fresh_run_event *out);

/* Blocking/headless plan runner for CLI automation (e.g. --apply-plan <path.json>).
 * Streams plain log lines to on_log (if non-NULL) and returns true on clean completion. */
typedef void (*fresh_log_fn)(const char *line, void *user);
bool fresh_service_run_plan_sync(const fresh_plan *plan,
                                 const char *settings_dir,
                                 fresh_log_fn on_log, void *user,
                                 char *err, size_t err_cap);

#endif
