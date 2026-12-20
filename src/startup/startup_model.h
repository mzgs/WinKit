#ifndef WINKIT_STARTUP_MODEL_H
#define WINKIT_STARTUP_MODEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---------------- Startup Entries ---------------- */

typedef enum {
    STARTUP_SRC_HKCU_RUN = 0,
    STARTUP_SRC_HKCU_RUN_ONCE,
    STARTUP_SRC_HKLM_RUN,
    STARTUP_SRC_HKLM_RUN_ONCE,
    STARTUP_SRC_HKLM_RUN32,
    STARTUP_SRC_HKLM_RUN_ONCE32,
    STARTUP_SRC_FOLDER_USER,
    STARTUP_SRC_FOLDER_COMMON,
    STARTUP_SRC_UWP,
    STARTUP_SRC_COUNT,
} startup_source;

typedef struct {
    char id[320];
    char name[160];
    char value_name[260];
    char location[384];
    char command[1024];
    char target_path[512];
    char publisher[160];
    char description[256];
    startup_source source;
    bool enabled;
    bool can_toggle;
    bool can_delete;
    bool policy_locked;
    bool needs_admin;
    bool target_missing;
    bool is_microsoft;
} startup_item;

typedef struct {
    startup_item *items;
    size_t count;
    size_t capacity;
} startup_item_list;

/* ---------------- Scheduled Tasks ---------------- */

typedef enum {
    SCHED_STATE_UNKNOWN = 0,
    SCHED_STATE_DISABLED,
    SCHED_STATE_QUEUED,
    SCHED_STATE_READY,
    SCHED_STATE_RUNNING,
} sched_task_state;

typedef struct {
    char name[192];
    char folder_path[320];
    char full_path[512];
    char author[160];
    char description[384];
    char triggers[192];
    char command[512];
    char arguments[512];
    char target_path[512];
    char run_as[128];
    char last_run[24];
    char next_run[24];
    uint32_t last_result;
    sched_task_state state;
    bool enabled;
    bool highest_privileges;
    bool hidden;
    bool is_microsoft;
} sched_task_item;

typedef struct {
    sched_task_item *items;
    size_t count;
    size_t capacity;
} sched_task_list;

/* ---------------- Windows Services ---------------- */

typedef enum {
    SVC_STATE_UNKNOWN = 0,
    SVC_STATE_STOPPED,
    SVC_STATE_START_PENDING,
    SVC_STATE_STOP_PENDING,
    SVC_STATE_RUNNING,
    SVC_STATE_CONTINUE_PENDING,
    SVC_STATE_PAUSE_PENDING,
    SVC_STATE_PAUSED,
} win_service_state;

typedef enum {
    SVC_START_UNKNOWN = 0,
    SVC_START_BOOT,
    SVC_START_SYSTEM,
    SVC_START_AUTO,
    SVC_START_AUTO_DELAYED,
    SVC_START_MANUAL,
    SVC_START_DISABLED,
} win_service_start_type;

typedef struct {
    char name[160];
    char display_name[256];
    char description[512];
    char binary_path[512];
    char target_path[512];
    char account[128];
    char publisher[160];
    char dependencies[384];
    win_service_state state;
    win_service_start_type start_type;
    uint32_t pid;
    uint32_t controls_accepted;
    bool can_stop;
    bool is_microsoft;
    bool is_protected;
} win_service_item;

typedef struct {
    win_service_item *items;
    size_t count;
    size_t capacity;
} win_service_list;

/* ---------------- Running Processes ---------------- */

typedef struct {
    uint32_t pid;
    uint32_t parent_pid;
    uint32_t thread_count;
    uint64_t working_set_bytes;
    uint64_t private_bytes;
    uint64_t cpu_time_ms;
    float cpu_percent;
    bool has_cpu_percent;
    char name[160];
    char image_path[512];
    char publisher[160];
    char description[256];
    char hosted_services[384];
    uint32_t hosted_service_count;
    bool is_microsoft;
    bool is_system_critical;
    bool is_self;
} win_process_item;

typedef struct {
    win_process_item *items;
    size_t count;
    size_t capacity;
} win_process_list;

/* ---------------- Dynamic list operations ---------------- */

void startup_item_list_init(startup_item_list *list);
void startup_item_list_free(startup_item_list *list);
bool startup_item_list_push(startup_item_list *list, const startup_item *item);
bool startup_item_list_copy(startup_item_list *dst, const startup_item_list *src);

void sched_task_list_init(sched_task_list *list);
void sched_task_list_free(sched_task_list *list);
bool sched_task_list_push(sched_task_list *list, const sched_task_item *item);
bool sched_task_list_copy(sched_task_list *dst, const sched_task_list *src);

void win_service_list_init(win_service_list *list);
void win_service_list_free(win_service_list *list);
bool win_service_list_push(win_service_list *list, const win_service_item *item);
bool win_service_list_copy(win_service_list *dst, const win_service_list *src);

void win_process_list_init(win_process_list *list);
void win_process_list_free(win_process_list *list);
bool win_process_list_push(win_process_list *list, const win_process_item *item);
bool win_process_list_copy(win_process_list *dst, const win_process_list *src);

/* ---------------- Labels & classification helpers ---------------- */

const char *startup_source_label(startup_source src);
const char *startup_source_short_label(startup_source src);
bool startup_source_is_machine(startup_source src);
bool startup_source_is_registry(startup_source src);
bool startup_source_is_folder(startup_source src);

const char *sched_state_label(sched_task_state st);
const char *win_service_state_label(win_service_state st);
const char *win_service_start_label(win_service_start_type st);

/* Extract the primary executable/file path from a Windows command line. */
bool startup_extract_exe_path(const char *command, char *out, size_t cap);

/* Build a command line from an executable path and optional arguments. */
bool startup_build_command_line(const char *exe_path, const char *args, char *out, size_t cap);

/* Windows Task Manager StartupApproved 12-byte REG_BINARY helpers. */
bool startup_approved_is_enabled(const uint8_t *data, size_t len);
void startup_approved_build(bool enabled, uint64_t filetime_100ns, uint8_t out[12]);

/* UWP StartupTask State DWORD decoder (0..4). */
void startup_uwp_state_info(uint32_t state_dword, bool *enabled_out, bool *policy_locked_out);

/* Safety guards for essential Windows services and processes. */
bool startup_is_protected_service(const char *service_name);
bool startup_is_critical_process(uint32_t pid, const char *exe_name);

/* Heuristic check for Microsoft/Windows components based on publisher, author, or path. */
bool startup_is_microsoft_publisher(const char *publisher, const char *path_or_folder);

/* Human-friendly formatting for Task Scheduler LastTaskResult codes. */
void startup_format_task_result(uint32_t code, char *out, size_t cap);

/* Compute normalized 0..100% CPU usage from 100ns process and total-system deltas. */
float startup_compute_cpu_percent(uint64_t proc_delta_100ns, uint64_t sys_total_delta_100ns);

/* Format a CPU usage percentage (or "—" when not yet sampled). */
void startup_format_cpu_percent(float pct, bool valid, char *out, size_t cap);

/* Format a concise CPU time label (e.g. "0.4 s", "1m 12s", "2h 05m"). */
void startup_format_cpu_time(uint64_t ms, char *out, size_t cap);

/* Export snapshot of all loaded lists as formatted JSON (caller frees returned string). */
char *startup_export_snapshot_json(const startup_item_list *startups,
                                   const sched_task_list *tasks,
                                   const win_service_list *services,
                                   const win_process_list *processes);

#endif
