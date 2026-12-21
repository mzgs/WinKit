#ifndef WINKIT_DIAG_SERVICE_H
#define WINKIT_DIAG_SERVICE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "diag_model.h"

typedef struct diag_service diag_service;

typedef enum {
    DIAG_NOTICE_OK = 0,
    DIAG_NOTICE_WARN,
    DIAG_NOTICE_ERROR,
} diag_notice_level;

typedef struct {
    diag_notice_level level;
    char message[256];
} diag_notice;

typedef struct {
    bool is_admin;

    bool crashes_busy;
    bool crashes_loaded;
    uint64_t crashes_gen;
    char crashes_error[256];
    bool memory_dmp_exists;
    uint64_t memory_dmp_size;
    char minidump_dir[512];

    bool events_busy;
    bool events_loaded;
    uint64_t events_gen;
    char events_error[256];
    uint32_t last_crashes_ms;
    uint32_t last_events_ms;
} diag_service_status;

diag_service *diag_service_create(const char *settings_dir);
void diag_service_destroy(diag_service *svc);

void diag_service_get_status(diag_service *svc, diag_service_status *out);
bool diag_service_is_busy(diag_service *svc);

/* Async scan requests */
void diag_service_request_scan_crashes(diag_service *svc);
void diag_service_request_scan_events(diag_service *svc);
void diag_service_request_scan_all(diag_service *svc);

/* Thread-safe snapshot copies */
bool diag_service_copy_crashes(diag_service *svc, diag_crash_list *out);
bool diag_service_copy_events(diag_service *svc, diag_event_list *out);

/* Pop pending toast notifications */
bool diag_service_pop_notice(diag_service *svc, diag_notice *out);

/* Non-blocking OS/Shell utilities */
bool diag_service_reveal_in_explorer(const char *file_path);
bool diag_service_open_minidump_folder(void);
bool diag_service_open_event_viewer(void);
bool diag_service_write_utf8_file(const char *path, const char *content);

#endif
