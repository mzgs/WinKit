#ifndef WINKIT_REPAIR_SERVICE_H
#define WINKIT_REPAIR_SERVICE_H

#include "repair_model.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    REPAIR_JOB_TASK = 0,
    REPAIR_JOB_CREATE_RP,
    REPAIR_JOB_DELETE_RP,
} repair_job_kind;

typedef enum {
    REPAIR_JOB_QUEUED = 0,
    REPAIR_JOB_RUNNING,
    REPAIR_JOB_SUCCEEDED,
    REPAIR_JOB_FAILED,
    REPAIR_JOB_CANCELLED,
} repair_job_status;

enum {
    REPAIR_MAX_JOBS = 64,
};

typedef struct {
    uint64_t job_id;
    repair_job_kind kind;
    repair_job_status status;
    repair_task_id task_id;
    uint32_t rp_sequence;
    char name[128];
    char description[160];
    bool recommends_reboot;
    int exit_code;
    char error[200];
} repair_job;

typedef struct {
    bool is_admin;

    bool rp_busy;
    bool rp_loaded;
    bool rp_needs_admin;
    char rp_error[160];
    uint64_t rp_generation;
    size_t rp_count;
    repair_protection_info protection;

    bool queue_running;
    uint64_t queue_generation;
    size_t job_count;
    size_t queued_count;
    size_t succeeded_count;
    size_t failed_count;
    bool reboot_recommended;
    bool has_pending_output;

    repair_run_state task_states[REPAIR_TASK_COUNT];
    char task_notes[REPAIR_TASK_COUNT][128];
} repair_service_status;

typedef struct repair_service repair_service;

repair_service *repair_service_create(void);
void repair_service_destroy(repair_service *svc);

/* Async restore point inventory scan */
void repair_service_request_rp_scan(repair_service *svc);

/* Enqueue repair actions or restore point mutations */
bool repair_service_enqueue_task(repair_service *svc, repair_task_id task_id,
                                 uint64_t *job_id_out);
bool repair_service_enqueue_create_rp(repair_service *svc, const char *description,
                                      uint64_t *job_id_out);
bool repair_service_enqueue_delete_rp(repair_service *svc, uint32_t sequence_number,
                                      const char *description, uint64_t *job_id_out);

bool repair_service_cancel_current(repair_service *svc);
void repair_service_cancel_all(repair_service *svc);
bool repair_service_remove_job(repair_service *svc, uint64_t job_id);
bool repair_service_retry_job(repair_service *svc, uint64_t job_id);
void repair_service_clear_finished(repair_service *svc);

/* Thread-safe snapshots & polling */
void repair_service_get_status(repair_service *svc, repair_service_status *out);
bool repair_service_is_busy(repair_service *svc);
bool repair_service_copy_restore_points(repair_service *svc, repair_restore_point_list *dst);
size_t repair_service_copy_jobs(repair_service *svc, repair_job *out, size_t cap);
size_t repair_service_drain_output(repair_service *svc, char *out, size_t cap);
bool repair_service_pop_event(repair_service *svc, repair_job *out);

/* Native Windows System Restore UI launchers */
bool repair_launch_rstrui(void);
bool repair_launch_protection_settings(void);

#endif
