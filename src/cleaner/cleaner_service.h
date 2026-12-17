#ifndef WINKIT_CLEANER_SERVICE_H
#define WINKIT_CLEANER_SERVICE_H

#include "cleaner_model.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    bool is_admin;
    bool scan_busy;
    bool scan_loaded;
    bool clean_busy;
    bool clean_dry_run;
    bool cancel_requested;
    uint64_t generation;

    size_t target_count;
    uint64_t total_reclaimable_bytes;
    uint64_t total_files;

    uint64_t session_freed_bytes;
    uint64_t session_deleted_files;
    uint64_t session_skipped_files;

    char active_target_name[96];
    size_t clean_done_count;
    size_t clean_total_count;

    cleaner_disk_space sys_drive;
    bool has_pending_output;
} cleaner_service_status;

typedef struct {
    bool is_dry_run;
    bool cancelled;
    bool had_errors;
    uint64_t freed_bytes;
    uint64_t deleted_files;
    uint64_t skipped_files;
    char summary[200];
} cleaner_event;

typedef struct cleaner_service cleaner_service;

cleaner_service *cleaner_service_create(void);
void cleaner_service_destroy(cleaner_service *svc);

/* Async operations */
void cleaner_service_request_scan(cleaner_service *svc, bool skip_recent_24h);
bool cleaner_service_request_clean(cleaner_service *svc, const bool *selected_mask,
                                   size_t mask_count, bool dry_run, bool skip_recent_24h);
void cleaner_service_cancel(cleaner_service *svc);

/* Thread-safe snapshots & polling */
void cleaner_service_get_status(cleaner_service *svc, cleaner_service_status *out);
bool cleaner_service_is_busy(cleaner_service *svc);
size_t cleaner_service_copy_targets(cleaner_service *svc, cleaner_target *out, size_t cap);
size_t cleaner_service_drain_output(cleaner_service *svc, char *out, size_t cap);
bool cleaner_service_pop_event(cleaner_service *svc, cleaner_event *out);

/* Testable low-level directory scan & clean routines (skip reparse points, safe guard enforced). */
typedef struct {
    uint64_t bytes;
    uint64_t files;
    uint64_t skipped;
    bool dir_exists;
} cleaner_dir_stats;

bool cleaner_scan_directory(const char *dir_path, const char *file_pattern,
                            uint64_t min_age_seconds, bool *cancel_flag,
                            cleaner_dir_stats *out);

bool cleaner_clean_directory(const char *dir_path, const char *file_pattern,
                             uint64_t min_age_seconds, bool dry_run,
                             bool *cancel_flag, cleaner_dir_stats *out);

#endif
