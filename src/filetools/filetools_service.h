#ifndef WINKIT_FILETOOLS_SERVICE_H
#define WINKIT_FILETOOLS_SERVICE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "filetools_model.h"

typedef struct filetools_service filetools_service;

typedef enum {
    FILETOOLS_EVENT_OK = 0,
    FILETOOLS_EVENT_WARN,
    FILETOOLS_EVENT_ERROR,
} filetools_event_level;

typedef struct {
    filetools_event_level level;
    char message[256];
} filetools_event;

typedef struct {
    bool is_admin;

    bool lock_busy;
    bool lock_scanned;
    bool lock_truncated;
    size_t lock_files_scanned;
    size_t lock_count;
    uint64_t lock_gen;
    char lock_target[FILETOOLS_PATH_MAX];
    char lock_error[256];

    bool action_busy;
    char active_action_label[160];
} filetools_service_status;

filetools_service *filetools_service_create(void);
void filetools_service_destroy(filetools_service *svc);

void filetools_service_get_status(filetools_service *svc, filetools_service_status *out);
bool filetools_service_is_busy(filetools_service *svc);
bool filetools_service_pop_event(filetools_service *svc, filetools_event *out);

/* File Lock Finder */
bool filetools_service_scan_locks(filetools_service *svc, const char *target_path);
bool filetools_service_copy_locks(filetools_service *svc, filetools_lock_list *out);
bool filetools_service_kill_process(filetools_service *svc, uint32_t pid,
                                    const char *app_name, const char *image_path,
                                    filetools_proc_type proc_type);
bool filetools_service_schedule_delete_reboot(filetools_service *svc, const char *target_path);

/* Shell helper */
bool filetools_service_reveal_in_explorer(const char *path);

/* Synchronous primitive (directly unit-testable) */
bool filetools_scan_locks_sync(const char *target_path,
                               filetools_lock_list *out,
                               size_t *files_scanned_out,
                               bool *truncated_out,
                               char *err, size_t err_cap);

#endif
