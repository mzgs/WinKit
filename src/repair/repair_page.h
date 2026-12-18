#ifndef WINKIT_REPAIR_PAGE_H
#define WINKIT_REPAIR_PAGE_H

#include <cui/cui.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "app_chrome.h"
#include "repair_service.h"

typedef enum {
    REPAIR_TAB_SYSTEM = 0,
    REPAIR_TAB_RESTORE_POINTS,
    REPAIR_TAB_COUNT,
} repair_tab;

typedef struct {
    repair_service *service;
    bool screenshot_mode;
    bool initial_rp_scan_started;

    int active_tab;

    /* System Repair tab filters */
    int active_category; /* 0 = All, 1..REPAIR_CAT_COUNT */
    char repair_filter[128];

    /* Restore Points tab state */
    char rp_filter[128];
    char rp_new_desc[96];
    cui_table_sort rp_sort;

    bool delete_rp_confirm_open;
    uint32_t pending_delete_seq;
    char pending_delete_desc[160];
    char pending_delete_date[40];

    bool focus_search_pending;

    /* Options & banners */
    bool auto_open_log;
    bool reboot_banner_dismissed;

    /* Collapsible output / queue drawer */
    bool drawer_open;
    int drawer_narrow_tab; /* 0 = Output, 1 = Queue */

    /* Cached service snapshots */
    repair_service_status status;
    uint64_t synced_rp_gen;
    uint64_t synced_queue_gen;
    repair_restore_point_list restore_points;
    repair_job jobs[REPAIR_MAX_JOBS];
    size_t job_count;

    int *rp_view_indices;
    size_t rp_view_cap;

    /* Live terminal output buffer */
    char *term_text;
    cui_terminal_line *term_lines;
    cui_terminal_buffer term;
    bool has_term_output;

    /* Sidebar badge text cache */
    char badge_buf[16];
} repair_page_state;

void repair_page_init(repair_page_state *page, bool screenshot_mode);
void repair_page_shutdown(repair_page_state *page);

void repair_page_draw(repair_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow);
void repair_page_tick_background(repair_page_state *page, cui_ctx *ui, app_chrome *chrome);
void repair_page_focus_search(repair_page_state *page);
const char *repair_page_sidebar_badge(repair_page_state *page);
void repair_page_provide_palette_commands(repair_page_state *page, app_palette_builder *builder);

#endif
