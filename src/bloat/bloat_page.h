#ifndef WINKIT_BLOAT_PAGE_H
#define WINKIT_BLOAT_PAGE_H

#include <cui/cui.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "app_chrome.h"
#include "bloat_service.h"

typedef enum {
    BLOAT_TAB_APPS = 0,
    BLOAT_TAB_FEATURES,
    BLOAT_TAB_STARTUP,
    BLOAT_TAB_COUNT,
} bloat_tab;

typedef struct {
    bloat_service *service;
    bool screenshot_mode;
    bool initial_scan_started;
    bool features_scan_started;

    int active_tab;

    /* Preinstalled Apps filters */
    char apps_filter[128];
    int apps_tier_filter; /* 0 = Bloatware, 1 = Removable, 2 = All incl. Protected */
    cui_table_sort apps_sort;

    /* Optional Features filters */
    char features_filter[128];
    cui_table_sort features_sort;

    /* Startup Apps filters */
    char startup_filter[128];
    int startup_status_filter; /* 0 = All, 1 = Enabled, 2 = Disabled */
    cui_table_sort startup_sort;

    bool focus_search_pending;

    /* Options */
    bool deprovision_all_users;
    bool create_restore_point;
    bool restore_point_created_session;
    bool auto_open_log;

    /* App Inspector sheet */
    bool inspector_open;
    char inspector_full_name[220];

    /* Collapsible output / queue drawer */
    bool drawer_open;
    int drawer_narrow_tab;

    /* Cached UI snapshots */
    bloat_service_status status;
    uint64_t synced_apps_gen;
    uint64_t synced_features_gen;
    uint64_t synced_startup_gen;
    uint64_t synced_queue_gen;

    bloat_app_list apps;
    bool *apps_sel;
    size_t apps_sel_cap;

    bloat_feature_list features;
    bool *features_sel;
    size_t features_sel_cap;

    bloat_startup_list startup;

    bloat_job jobs[BLOAT_MAX_JOBS];
    size_t job_count;

    /* Reusable scratch buffers for grids */
    int *view_indices;
    bool *view_sel;
    size_t view_cap;

    /* Live terminal output */
    char *term_text;
    cui_terminal_line *term_lines;
    cui_terminal_buffer term;
    bool has_term_output;

    /* Sidebar badge text cache */
    char badge_buf[16];
} bloat_page_state;

void bloat_page_init(bloat_page_state *page, bool screenshot_mode);
void bloat_page_shutdown(bloat_page_state *page);

void bloat_page_draw(bloat_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow);
void bloat_page_tick_background(bloat_page_state *page, cui_ctx *ui, app_chrome *chrome);
void bloat_page_focus_search(bloat_page_state *page);
const char *bloat_page_sidebar_badge(bloat_page_state *page);
void bloat_page_provide_palette_commands(bloat_page_state *page, app_palette_builder *builder);

#endif
