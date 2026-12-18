#ifndef WINKIT_CLEANER_PAGE_H
#define WINKIT_CLEANER_PAGE_H

#include <cui/cui.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "app_chrome.h"
#include "cleaner_analyzer.h"
#include "cleaner_service.h"

typedef enum {
    CLEANER_TAB_TARGETS = 0,
    CLEANER_TAB_ANALYZER,
    CLEANER_TAB_COUNT,
} cleaner_tab;

enum {
    CLEANER_ANALYZER_HISTORY_MAX = 64,
};

typedef struct {
    cleaner_service *service;
    cleaner_analyzer_service *analyzer;
    bool screenshot_mode;
    bool initial_scan_started;

    /* Top-level Cleaner tab */
    int active_tab;

    /* Cleanup Targets filters & sorting */
    int active_category; /* 0 = All, 1..CLEANER_CAT_COUNT */
    char filter[128];
    cui_table_sort sort;
    bool focus_search_pending;

    /* Options */
    bool skip_recent_24h;
    bool auto_open_log;

    /* Selection per target index */
    bool selected[CLEANER_MAX_TARGETS];
    bool selection_initialized;

    /* Inspector sheet */
    bool inspector_open;
    char inspector_target_id[48];

    /* Collapsible output drawer */
    bool drawer_open;

    /* Cached Cleanup service snapshot */
    cleaner_service_status status;
    uint64_t synced_generation;
    cleaner_target targets[CLEANER_MAX_TARGETS];
    size_t target_count;

    /* Cleanup Targets view scratch buffers */
    int view_indices[CLEANER_MAX_TARGETS];
    bool view_sel[CLEANER_MAX_TARGETS];

    /* Disk Space Analyzer state */
    cleaner_drive_info drives[CLEANER_ANALYZER_MAX_DRIVES];
    size_t drive_count;
    int selected_drive;
    bool drives_loaded;

    cleaner_analyzer_status analyzer_status;
    uint64_t synced_analyzer_gen;
    int current_node;
    int nav_history[CLEANER_ANALYZER_HISTORY_MAX];
    size_t nav_history_count;

    int analyzer_view_mode; /* 0 = Folder Drilldown, 1 = Largest Files */
    int analyzer_viz_mode;  /* 0 = Breakdown Bar, 1 = Treemap */
    bool analyzer_dirs_only;
    char analyzer_filter[128];
    cui_table_sort analyzer_sort;

    cleaner_analyzer_node_info current_node_info;
    cleaner_analyzer_breadcrumbs breadcrumbs;
    cleaner_analyzer_entry_list analyzer_entries;
    cleaner_large_file top_files[CLEANER_ANALYZER_TOP_FILES];
    size_t top_file_count;

    int *analyzer_view_indices;
    size_t analyzer_view_cap;

    /* Pending Recycle Bin confirmation from Disk Analyzer */
    bool recycle_confirm_open;
    char pending_recycle_path[CLEANER_ANALYZER_PATH_MAX];
    char pending_recycle_name[260];
    int pending_recycle_node;
    uint64_t pending_recycle_size;
    bool pending_recycle_is_dir;

    /* Live terminal output buffer */
    char *term_text;
    cui_terminal_line *term_lines;
    cui_terminal_buffer term;
    bool has_term_output;

    /* Sidebar badge text cache */
    char badge_buf[24];
} cleaner_page_state;

void cleaner_page_init(cleaner_page_state *page, bool screenshot_mode);
void cleaner_page_shutdown(cleaner_page_state *page);

void cleaner_page_draw(cleaner_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow);
void cleaner_page_tick_background(cleaner_page_state *page, cui_ctx *ui, app_chrome *chrome);
void cleaner_page_focus_search(cleaner_page_state *page);
const char *cleaner_page_sidebar_badge(cleaner_page_state *page);
void cleaner_page_provide_palette_commands(cleaner_page_state *page, app_palette_builder *builder);

/* Switch directly to Disk Analyzer tab (optionally starting a scan of root_path). */
void cleaner_page_open_analyzer(cleaner_page_state *page, const char *root_path);

#endif
