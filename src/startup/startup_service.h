#ifndef WINKIT_STARTUP_SERVICE_H
#define WINKIT_STARTUP_SERVICE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "startup_model.h"

typedef struct startup_service startup_service;

typedef enum {
    STARTUP_EVENT_OK = 0,
    STARTUP_EVENT_WARN,
    STARTUP_EVENT_ERROR,
} startup_event_level;

typedef struct {
    startup_event_level level;
    char message[256];
} startup_event;

typedef struct {
    bool is_admin;

    bool startup_busy;
    bool startup_loaded;
    uint64_t startup_gen;
    char startup_error[256];

    bool tasks_busy;
    bool tasks_loaded;
    uint64_t tasks_gen;
    char tasks_error[256];

    bool services_busy;
    bool services_loaded;
    uint64_t services_gen;
    char services_error[256];

    bool processes_busy;
    bool processes_loaded;
    uint64_t processes_gen;
    char processes_error[256];
    float total_cpu_percent;
    bool has_cpu_sample;
    uint64_t system_affinity_mask;
    uint32_t logical_cpu_count;

    bool action_busy;
    size_t queued_actions;
    char active_action_label[160];
} startup_service_status;

startup_service *startup_service_create(void);
void startup_service_destroy(startup_service *svc);

void startup_service_get_status(startup_service *svc, startup_service_status *out);
bool startup_service_is_busy(startup_service *svc);

/* Async scan triggers */
void startup_service_request_scan_startup(startup_service *svc);
void startup_service_request_scan_tasks(startup_service *svc);
void startup_service_request_scan_services(startup_service *svc);
void startup_service_request_scan_processes(startup_service *svc);
void startup_service_request_scan_all(startup_service *svc);

/* Snapshot copy helpers (thread-safe) */
bool startup_service_copy_startups(startup_service *svc, startup_item_list *out);
bool startup_service_copy_tasks(startup_service *svc, sched_task_list *out);
bool startup_service_copy_services(startup_service *svc, win_service_list *out);
bool startup_service_copy_processes(startup_service *svc, win_process_list *out);

/* Event queue for UI toasts */
bool startup_service_pop_event(startup_service *svc, startup_event *out);

/* Startup mutations */
bool startup_service_set_startup_enabled(startup_service *svc, const startup_item *item, bool enabled);
bool startup_service_add_startup_entry(startup_service *svc, const char *name,
                                       const char *command, bool machine_scope);
bool startup_service_delete_startup_entry(startup_service *svc, const startup_item *item);

/* Scheduled task mutations */
bool startup_service_set_task_enabled(startup_service *svc, const char *full_path,
                                      const char *name, bool enabled);
bool startup_service_run_task(startup_service *svc, const char *full_path, const char *name);
bool startup_service_stop_task(startup_service *svc, const char *full_path, const char *name);
bool startup_service_delete_task(startup_service *svc, const char *folder_path,
                                 const char *name, const char *full_path);

/* Windows service mutations */
bool startup_service_start_win_service(startup_service *svc, const char *service_name,
                                       const char *display_name);
bool startup_service_stop_win_service(startup_service *svc, const char *service_name,
                                      const char *display_name);
bool startup_service_restart_win_service(startup_service *svc, const char *service_name,
                                         const char *display_name);
bool startup_service_set_win_service_start_type(startup_service *svc, const char *service_name,
                                                const char *display_name,
                                                win_service_start_type start_type);

/* Running process mutations */
bool startup_service_terminate_process(startup_service *svc, uint32_t pid, const char *name);
bool startup_service_kill_process_tree(startup_service *svc, uint32_t pid, const char *name);
bool startup_service_set_process_priority(startup_service *svc, uint32_t pid, const char *name,
                                          uint32_t priority_class);
bool startup_service_set_process_affinity(startup_service *svc, uint32_t pid, const char *name,
                                          uint64_t affinity_mask);

/* Shell / OS utilities (non-blocking UI helpers) */
bool startup_service_reveal_in_explorer(const char *file_path);
bool startup_service_launch_mmc(const char *tool_name);
bool startup_service_write_utf8_file(const char *path, const char *content);

#endif
