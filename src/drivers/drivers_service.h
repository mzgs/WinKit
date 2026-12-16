#ifndef WINKIT_DRIVERS_SERVICE_H
#define WINKIT_DRIVERS_SERVICE_H

#include "drivers_model.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    WUA_STATUS_IDLE = 0,
    WUA_STATUS_SCANNING,
    WUA_STATUS_READY,
    WUA_STATUS_SERVICE_DISABLED,
    WUA_STATUS_ERROR,
} wua_scan_status;

typedef enum {
    DRIVER_JOB_INSTALL_UPDATE = 0,
    DRIVER_JOB_BACKUP_ALL,
    DRIVER_JOB_BACKUP_ONE,
    DRIVER_JOB_RESTORE_FOLDER,
    DRIVER_JOB_DELETE_STORE_PKG,
    DRIVER_JOB_CREATE_RESTORE_POINT,
} driver_job_kind;

typedef enum {
    DRIVER_JOB_QUEUED = 0,
    DRIVER_JOB_RUNNING,
    DRIVER_JOB_SUCCEEDED,
    DRIVER_JOB_FAILED,
    DRIVER_JOB_CANCELLED,
} driver_job_status;

enum {
    DRIVER_MAX_JOBS = 128,
    DRIVER_PATH_MAX = 512,
};

typedef struct {
    uint64_t job_id;
    driver_job_kind kind;
    driver_job_status status;
    char target_id[DRIVER_ID_MAX];   /* UpdateID, oemXX.inf, or folder path */
    char extra_path[DRIVER_PATH_MAX];/* Destination folder for backup jobs */
    char name[DRIVER_TITLE_MAX];     /* Human-readable job title */
    bool reboot_required;
    int exit_code;
    char error[200];
} driver_job;

typedef struct {
    bool local_busy;
    bool local_loaded;
    char local_error[160];
    uint64_t local_generation;
    size_t device_count;
    size_t key_device_count;
    size_t missing_count;
    size_t error_count;
    size_t third_party_count;
    size_t store_count;
    size_t store_unused_count;

    wua_scan_status wua_status;
    bool wua_busy;
    bool wua_loaded;
    char wua_error[200];
    uint64_t wua_generation;
    size_t updates_count;

    bool queue_running;
    uint64_t queue_generation;
    size_t job_count;
    size_t queued_count;
    size_t succeeded_count;
    size_t failed_count;
    bool reboot_required;
    bool has_pending_output;

    bool is_admin;
} drivers_service_status;

typedef struct drivers_service drivers_service;

drivers_service *drivers_service_create(void);
void drivers_service_destroy(drivers_service *svc);

/* Asynchronous scans */
void drivers_service_request_local_scan(drivers_service *svc);
void drivers_service_request_wua_scan(drivers_service *svc);

/* Action queue controls */
bool drivers_service_enqueue_update(drivers_service *svc, const char *update_id,
                                    const char *title, uint64_t *job_id_out);
bool drivers_service_enqueue_backup_all(drivers_service *svc, const char *dest_folder,
                                        uint64_t *job_id_out);
bool drivers_service_enqueue_backup_one(drivers_service *svc, const char *oem_inf,
                                        const char *device_name, const char *dest_folder,
                                        uint64_t *job_id_out);
bool drivers_service_enqueue_restore_folder(drivers_service *svc, const char *src_folder,
                                            uint64_t *job_id_out);
bool drivers_service_enqueue_delete_store_pkg(drivers_service *svc, const char *oem_inf,
                                              const char *display_name, uint64_t *job_id_out);
bool drivers_service_enqueue_restore_point(drivers_service *svc, uint64_t *job_id_out);

bool drivers_service_cancel_current(drivers_service *svc);
void drivers_service_cancel_all(drivers_service *svc);
bool drivers_service_remove_job(drivers_service *svc, uint64_t job_id);
bool drivers_service_retry_job(drivers_service *svc, uint64_t job_id);
void drivers_service_clear_finished(drivers_service *svc);

/* Thread-safe snapshots & polling for UI thread */
void drivers_service_get_status(drivers_service *svc, drivers_service_status *out);
bool drivers_service_is_busy(drivers_service *svc);
bool drivers_service_copy_devices(drivers_service *svc, driver_device_list *dst);
bool drivers_service_copy_updates(drivers_service *svc, driver_update_list *dst);
bool drivers_service_copy_store(drivers_service *svc, driver_store_list *dst);
void drivers_service_copy_system_info(drivers_service *svc, driver_system_info *out);
size_t drivers_service_copy_jobs(drivers_service *svc, driver_job *out, size_t cap);
size_t drivers_service_drain_output(drivers_service *svc, char *out, size_t cap);
bool drivers_service_pop_event(drivers_service *svc, driver_job *out);

/* Privilege helpers */
bool drivers_is_process_elevated(void);
bool drivers_relaunch_as_admin(const char *settings_path, bool software_renderer,
                               bool *user_cancelled_out);

#endif
