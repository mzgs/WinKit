#ifndef WINKIT_STARTUP_PAGE_H
#define WINKIT_STARTUP_PAGE_H

#include <cui/cui.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "app_chrome.h"
#include "startup_service.h"

typedef enum {
    STARTUP_TAB_STARTUP = 0,
    STARTUP_TAB_TASKS,
    STARTUP_TAB_SERVICES,
    STARTUP_TAB_PROCESSES,
    STARTUP_TAB_COUNT,
} startup_tab;

typedef enum {
    STARTUP_INSPECT_NONE = 0,
    STARTUP_INSPECT_STARTUP,
    STARTUP_INSPECT_TASK,
    STARTUP_INSPECT_SERVICE,
    STARTUP_INSPECT_PROCESS,
} startup_inspect_kind;

typedef struct {
    startup_service *service;
    bool screenshot_mode;
    bool initial_scan_started;

    int active_tab;

    /* Startup tab filters & sort */
    char startup_filter[128];
    int startup_status_filter; /* 0 = All, 1 = Enabled, 2 = Disabled */
    int startup_source_filter; /* 0 = All, 1 = Registry, 2 = Folders, 3 = Store Apps, 4 = Winlogon/IFEO/BHO */
    bool startup_missing_only;
    bool startup_unsigned_only;
    cui_table_sort startup_sort;

    /* Scheduled Tasks tab filters & sort */
    char tasks_filter[128];
    int tasks_status_filter; /* 0 = All, 1 = Enabled, 2 = Disabled, 3 = Running */
    bool tasks_third_party_only;
    bool tasks_unsigned_only;
    cui_table_sort tasks_sort;

    /* Windows Services tab filters & sort */
    char services_filter[128];
    int services_state_filter; /* 0 = All, 1 = Running, 2 = Stopped, 3 = Disabled */
    bool services_third_party_only;
    bool services_unsigned_only;
    cui_table_sort services_sort;

    /* Processes tab filters & sort */
    char procs_filter[128];
    int procs_scope_filter; /* 0 = All, 1 = Third-Party, 2 = Microsoft */
    bool procs_services_only;
    bool procs_unsigned_only;
    bool procs_live_monitoring;
    double procs_last_poll_time;
    cui_table_sort procs_sort;

    bool focus_search_pending;

    /* Slide-over detail inspector */
    bool inspector_open;
    startup_inspect_kind inspect_kind;
    char inspect_key[512];
    uint32_t inspect_pid;
    int inspect_svc_start_idx; /* 0=Auto, 1=Auto Delayed, 2=Manual, 3=Disabled */
    char inspect_svc_start_for[160];
    int inspect_proc_prio_idx; /* 0=Idle, 1=Below Normal, 2=Normal, 3=Above Normal, 4=High */
    uint64_t inspect_proc_affinity;
    uint32_t inspect_proc_ctrl_pid;
    uint32_t inspect_proc_synced_prio;
    uint64_t inspect_proc_synced_affinity;

    /* Add Startup Entry dialog */
    bool add_dialog_open;
    char add_name[128];
    char add_exe[512];
    char add_args[256];
    int add_scope; /* 0 = Current User, 1 = All Users (Admin) */
    char add_error[160];

    /* Cached service snapshots */
    startup_service_status status;
    uint64_t synced_startup_gen;
    uint64_t synced_tasks_gen;
    uint64_t synced_services_gen;
    uint64_t synced_processes_gen;

    startup_item_list startups;
    sched_task_list tasks;
    win_service_list services;
    win_process_list processes;

    /* Reusable scratch buffer for filtered/sorted view indices */
    int *view_indices;
    size_t view_cap;

    /* Sidebar badge text cache */
    char badge_buf[16];
} startup_page_state;

void startup_page_init(startup_page_state *page, bool screenshot_mode);
void startup_page_shutdown(startup_page_state *page);

void startup_page_draw(startup_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow);
void startup_page_tick_background(startup_page_state *page, cui_ctx *ui, app_chrome *chrome);
void startup_page_focus_search(startup_page_state *page);
void startup_page_trigger_export(startup_page_state *page, cui_ctx *ui, app_chrome *chrome);
const char *startup_page_sidebar_badge(startup_page_state *page);
void startup_page_provide_palette_commands(startup_page_state *page, app_palette_builder *builder);

#endif
