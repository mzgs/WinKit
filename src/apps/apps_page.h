#ifndef WINKIT_APPS_PAGE_H
#define WINKIT_APPS_PAGE_H

#include <cui/cui.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "app_chrome.h"
#include "app_icons.h"
#include "winget_service.h"

typedef enum {
    APPS_TAB_CATALOG = 0,
    APPS_TAB_INSTALLED,
    APPS_TAB_UPDATES,
    APPS_TAB_DISCOVER,
    APPS_TAB_COUNT,
} apps_tab;

enum {
    APPS_CATALOG_MAX = 128,
};

typedef struct {
    winget_service *service;
    app_icon_cache *icons;
    bool screenshot_mode;
    bool initial_refresh_started;

    /* Active tab and filters */
    int active_tab;
    int catalog_category; /* -1 = All, 0..APPS_CAT_COUNT-1 */
    char catalog_filter[128];
    bool catalog_selected[APPS_CATALOG_MAX];

    char installed_filter[128];
    int installed_source_filter; /* 0 = All, 1 = winget, 2 = msstore, 3 = Local */
    cui_table_sort installed_sort;

    char updates_filter[128];
    cui_table_sort updates_sort;

    char discover_query[WINGET_SEARCH_QUERY_MAX];
    int discover_source; /* 0 = All, 1 = winget, 2 = msstore */
    cui_table_sort discover_sort;

    bool focus_search_pending;

    /* Options */
    bool silent_mode;
    bool auto_open_log;

    /* Collapsible output / queue drawer */
    bool drawer_open;
    int drawer_narrow_tab; /* 0 = Output, 1 = Queue */

    /* Cached UI snapshots from winget_service */
    winget_service_status status;
    uint64_t synced_inv_gen;
    uint64_t synced_search_gen;
    uint64_t synced_queue_gen;

    winget_package_list installed;
    bool *installed_sel;
    size_t installed_sel_cap;

    winget_package_list updates;
    bool *updates_sel;
    size_t updates_sel_cap;

    winget_package_list search_results;
    bool search_truncated;

    winget_job jobs[WINGET_MAX_JOBS];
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
} apps_page_state;

void apps_page_init(apps_page_state *page, bool screenshot_mode);
void apps_page_shutdown(apps_page_state *page);

/* Draw the complete Apps page inside a bounded FILL column. */
void apps_page_draw(apps_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow);

/* Poll background service even when another sidebar page is active (for badge & toasts). */
void apps_page_tick_background(apps_page_state *page, cui_ctx *ui, app_chrome *chrome);

/* Focus the active tab's search input on the next frame (e.g. Ctrl+F). */
void apps_page_focus_search(apps_page_state *page);

/* Optional badge string for the Apps sidebar nav item (e.g. available update count), or NULL. */
const char *apps_page_sidebar_badge(apps_page_state *page);

/* Command Palette integration. */
void apps_page_provide_palette_commands(apps_page_state *page, app_palette_builder *builder);

#endif
