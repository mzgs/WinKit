#ifndef WINKIT_WINGET_SERVICE_H
#define WINKIT_WINGET_SERVICE_H

#include "winget_parser.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    WINGET_AVAIL_UNKNOWN = 0,
    WINGET_AVAIL_CHECKING,
    WINGET_AVAIL_READY,
    WINGET_AVAIL_UNAVAILABLE,
} winget_availability;

typedef enum {
    WINGET_JOB_INSTALL = 0,
    WINGET_JOB_UPGRADE,
    WINGET_JOB_UNINSTALL,
    WINGET_JOB_PIN,
    WINGET_JOB_UNPIN,
} winget_job_kind;

typedef enum {
    WINGET_JOB_QUEUED = 0,
    WINGET_JOB_RUNNING,
    WINGET_JOB_SUCCEEDED,
    WINGET_JOB_FAILED,
    WINGET_JOB_CANCELLED,
} winget_job_status;

enum {
    WINGET_MAX_JOBS = 128,
    WINGET_SEARCH_QUERY_MAX = 128,
};

typedef struct {
    uint64_t job_id;
    winget_job_kind kind;
    winget_job_status status;
    char pkg_id[WINGET_ID_MAX];
    char name[WINGET_NAME_MAX];
    char source[WINGET_SOURCE_MAX];
    bool silent;
    int exit_code;
    char error[160];
} winget_job;

typedef struct {
    winget_availability availability;
    char winget_version[64];

    bool inventory_busy;
    bool inventory_loaded;
    bool inventory_from_cache;
    bool inventory_preliminary;
    char inventory_error[160];
    uint64_t inventory_generation;
    size_t installed_count;
    size_t updates_count;

    bool search_busy;
    bool search_completed;
    char search_query[WINGET_SEARCH_QUERY_MAX];
    char search_error[160];
    uint64_t search_generation;
    size_t search_count;
    bool search_truncated;

    bool queue_running;
    uint64_t queue_generation;
    size_t job_count;
    size_t queued_count;
    size_t succeeded_count;
    size_t failed_count;
    bool has_pending_output;
} winget_service_status;

typedef struct winget_service winget_service;
typedef void (*winget_wakeup_fn)(void *user);

winget_service *winget_service_create(void);
void winget_service_destroy(winget_service *svc);

/* Optional thread-safe UI wakeup callback invoked when worker state changes. */
void winget_service_set_wakeup(winget_service *svc, winget_wakeup_fn fn, void *user);

/* Optional persistent JSON cache path for instant repeat-launch inventory loading. */
void winget_service_set_cache_path(winget_service *svc, const char *path_utf8);
bool winget_service_load_cache(winget_service *svc);

/* Trigger asynchronous operations. */
void winget_service_request_refresh(winget_service *svc);
bool winget_service_request_search(winget_service *svc, const char *query, const char *source);

/* Action queue controls. Returns false if invalid, full, or already queued/running. */
bool winget_service_enqueue(winget_service *svc, winget_job_kind kind,
                            const char *pkg_id, const char *name,
                            const char *source, bool silent, uint64_t *job_id_out);
bool winget_service_pin_package(winget_service *svc, const char *pkg_id,
                                const char *name, const char *source,
                                bool pin, uint64_t *job_id_out);
bool winget_service_cancel_current(winget_service *svc);
void winget_service_cancel_all(winget_service *svc);
bool winget_service_remove_job(winget_service *svc, uint64_t job_id);
bool winget_service_retry_job(winget_service *svc, uint64_t job_id);
void winget_service_clear_finished(winget_service *svc);

/* Thread-safe polling & snapshots for the UI thread. */
void winget_service_get_status(winget_service *svc, winget_service_status *out);
bool winget_service_is_busy(winget_service *svc);
bool winget_service_copy_installed(winget_service *svc, winget_package_list *dst);
bool winget_service_copy_updates(winget_service *svc, winget_package_list *dst);
bool winget_service_copy_search(winget_service *svc, winget_package_list *dst, bool *truncated_out);
size_t winget_service_copy_jobs(winget_service *svc, winget_job *out, size_t cap);
size_t winget_service_drain_output(winget_service *svc, char *out, size_t cap);
bool winget_service_pop_event(winget_service *svc, winget_job *out);

/* Human-readable explanation for common winget exit codes. */
void winget_format_exit_error(int exit_code, char *out, size_t cap);

#endif
