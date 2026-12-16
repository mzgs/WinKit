#ifndef WINKIT_DRIVERS_PAGE_H
#define WINKIT_DRIVERS_PAGE_H

#include <cui/cui.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "app_chrome.h"
#include "drivers_service.h"

typedef enum {
    DRIVERS_TAB_UPDATES = 0,
    DRIVERS_TAB_INSTALLED,
    DRIVERS_TAB_BACKUP,
    DRIVERS_TAB_COUNT,
} drivers_tab;

typedef struct {
    drivers_service *service;
    bool screenshot_mode;
    bool initial_scan_started;

    /* Active tab and filters */
    int active_tab;

    char updates_filter[128];
    cui_table_sort updates_sort;

    char installed_filter[128];
    int installed_scope;       /* 0 = Hardware, 1 = All Devices */
    int installed_status_filter; /* 0 = All, 1 = Updates / Issues, 2 = Third-Party */
    int installed_category;    /* 0 = All Categories, 1..DRIVER_CAT_COUNT */
    cui_table_sort installed_sort;

    char store_filter[128];
    int store_usage_filter;    /* 0 = All, 1 = In Use, 2 = Unused */
    cui_table_sort store_sort;

    bool focus_search_pending;

    /* Options */
    bool auto_open_log;
    bool create_restore_point;
    bool restore_point_created_session;
    bool reboot_banner_dismissed;

    /* Device inspector sheet */
    bool inspector_open;
    char inspector_instance_id[DRIVER_ID_MAX];

    /* Collapsible output / queue drawer */
    bool drawer_open;
    int drawer_narrow_tab; /* 0 = Output, 1 = Queue */

    /* Cached UI snapshots from drivers_service */
    drivers_service_status status;
    uint64_t synced_local_gen;
    uint64_t synced_wua_gen;
    uint64_t synced_queue_gen;

    driver_device_list devices;
    driver_update_list updates;
    driver_store_list store;
    driver_system_info sys_info;

    bool *updates_sel;
    size_t updates_sel_cap;

    driver_job jobs[DRIVER_MAX_JOBS];
    size_t job_count;

    /* Reusable scratch buffers for filtered/sorted data grids */
    int *view_indices;
    bool *view_sel;
    size_t view_cap;

    /* Live terminal output buffer */
    char *term_text;
    cui_terminal_line *term_lines;
    cui_terminal_buffer term;
    bool has_term_output;

    /* Sidebar badge text cache */
    char badge_buf[16];
} drivers_page_state;

void drivers_page_init(drivers_page_state *page, bool screenshot_mode);
void drivers_page_shutdown(drivers_page_state *page);

/* Draw the complete Drivers page inside a bounded FILL column. */
void drivers_page_draw(drivers_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow);

/* Poll background service even when another sidebar page is active (for badge & toasts). */
void drivers_page_tick_background(drivers_page_state *page, cui_ctx *ui, app_chrome *chrome);

/* Focus the active tab's search input on the next frame (e.g. Ctrl+F). */
void drivers_page_focus_search(drivers_page_state *page);

/* Optional badge string for the Drivers sidebar nav item (updates + missing/error count), or NULL. */
const char *drivers_page_sidebar_badge(drivers_page_state *page);

/* Command Palette integration. */
void drivers_page_provide_palette_commands(drivers_page_state *page, app_palette_builder *builder);

#endif
