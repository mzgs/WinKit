#ifndef WINKIT_TWEAK_SERVICE_H
#define WINKIT_TWEAK_SERVICE_H

#include "tweak_model.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    bool is_admin;
    bool scan_busy;
    bool scan_loaded;
    bool apply_busy;
    bool has_backup;
    bool explorer_restart_recommended;
    bool reboot_recommended;
    uint64_t generation;

    size_t total_count;
    size_t applied_count;
    size_t partial_count;
    bool has_pending_output;
} tweak_service_status;

typedef struct {
    bool is_restore_backup;
    bool is_reinforce;
    bool had_errors;
    size_t applied_ok;
    size_t reverted_ok;
    size_t failed_count;
    bool explorer_restart_needed;
    bool reboot_needed;
    char summary[200];
} tweak_event;

typedef struct tweak_service tweak_service;

tweak_service *tweak_service_create(const char *backup_dir);
void tweak_service_destroy(tweak_service *svc);

/* Async operations */
void tweak_service_request_scan(tweak_service *svc);
bool tweak_service_request_apply(tweak_service *svc,
                                 const bool *change_mask,
                                 const bool *desired_values,
                                 size_t count,
                                 bool create_restore_point);
bool tweak_service_request_restore_backup(tweak_service *svc);
bool tweak_service_request_reinforce(tweak_service *svc);
bool tweak_service_restart_explorer(tweak_service *svc);

/* Thread-safe snapshots & polling */
void tweak_service_get_status(tweak_service *svc, tweak_service_status *out);
bool tweak_service_is_busy(tweak_service *svc);
size_t tweak_service_copy_states(tweak_service *svc, tweak_state *out, size_t cap);
size_t tweak_service_drain_output(tweak_service *svc, char *out, size_t cap);
bool tweak_service_pop_event(tweak_service *svc, tweak_event *out);

/* Direct live evaluation / single-op execution helpers */
tweak_state tweak_service_evaluate_def(const tweak_def *def);
bool tweak_service_apply_op(const tweak_op *op, bool apply, char *err_out, size_t err_cap);

/* UTF-8 file helpers for profile export/import */
bool tweak_write_utf8_file(const char *path, const char *content);
char *tweak_read_utf8_file(const char *path);

#endif
