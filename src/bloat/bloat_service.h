#ifndef WINKIT_BLOAT_SERVICE_H
#define WINKIT_BLOAT_SERVICE_H

#include "bloat_model.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    BLOAT_JOB_REMOVE_APP = 0,
    BLOAT_JOB_REMOVE_FEATURE,
    BLOAT_JOB_CREATE_RESTORE_POINT,
} bloat_job_kind;

typedef enum {
    BLOAT_JOB_QUEUED = 0,
    BLOAT_JOB_RUNNING,
    BLOAT_JOB_SUCCEEDED,
    BLOAT_JOB_FAILED,
    BLOAT_JOB_CANCELLED,
} bloat_job_status;

enum {
    BLOAT_MAX_JOBS = 128,
};

typedef struct {
    uint64_t job_id;
    bloat_job_kind kind;
    bloat_job_status status;
    bloat_removal_method method;
    char target_id[220];   /* PackageFullName, WinGet ID, or Capability Name */
    char extra_id[220];    /* Provisioned PackageName (optional) */
    char name[128];        /* Friendly display label */
    bool deprovision;      /* Appx: AllUsers + deprovision */
    int exit_code;
    char error[200];
} bloat_job;

typedef struct {
    bool is_admin;

    bool apps_busy;
    bool apps_loaded;
    char apps_error[160];
    uint64_t apps_generation;
    size_t app_count;
    size_t recommended_count;
    size_t default_preset_count;
    size_t oem_preset_count;
    size_t xbox_preset_count;
    size_t provisioned_count;

    bool features_busy;
    bool features_loaded;
    bool features_needs_admin;
    char features_error[160];
    uint64_t features_generation;
    size_t feature_count;

    bool startup_loaded;
    uint64_t startup_generation;
    size_t startup_count;
    size_t startup_enabled_count;

    bool queue_running;
    uint64_t queue_generation;
    size_t job_count;
    size_t queued_count;
    size_t succeeded_count;
    size_t failed_count;
    bool has_pending_output;
} bloat_service_status;

typedef struct bloat_service bloat_service;

bloat_service *bloat_service_create(void);
void bloat_service_destroy(bloat_service *svc);

/* Async scans */
void bloat_service_request_apps_scan(bloat_service *svc);
void bloat_service_request_features_scan(bloat_service *svc);
void bloat_service_refresh_startup(bloat_service *svc);

/* Startup toggle (immediate Win32 Registry StartupApproved write) */
bool bloat_service_set_startup_enabled(bloat_service *svc, const bloat_startup *item,
                                       bool enabled, char *err_out, size_t err_cap);

/* Action queue controls */
bool bloat_service_enqueue_remove_app(bloat_service *svc, const bloat_app *app,
                                      bool deprovision, uint64_t *job_id_out);
bool bloat_service_enqueue_remove_feature(bloat_service *svc, const bloat_feature *feat,
                                          uint64_t *job_id_out);
bool bloat_service_enqueue_restore_point(bloat_service *svc, uint64_t *job_id_out);

bool bloat_service_cancel_current(bloat_service *svc);
void bloat_service_cancel_all(bloat_service *svc);
bool bloat_service_remove_job(bloat_service *svc, uint64_t job_id);
bool bloat_service_retry_job(bloat_service *svc, uint64_t job_id);
void bloat_service_clear_finished(bloat_service *svc);

/* Thread-safe snapshots & polling */
void bloat_service_get_status(bloat_service *svc, bloat_service_status *out);
bool bloat_service_is_busy(bloat_service *svc);
bool bloat_service_copy_apps(bloat_service *svc, bloat_app_list *dst);
bool bloat_service_copy_features(bloat_service *svc, bloat_feature_list *dst);
bool bloat_service_copy_startup(bloat_service *svc, bloat_startup_list *dst);
size_t bloat_service_copy_jobs(bloat_service *svc, bloat_job *out, size_t cap);
size_t bloat_service_drain_output(bloat_service *svc, char *out, size_t cap);
bool bloat_service_pop_event(bloat_service *svc, bloat_job *out);

#endif
