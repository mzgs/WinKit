#ifndef WINKIT_CLEANER_PAGE_H
#define WINKIT_CLEANER_PAGE_H

#include <cui/cui.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "app_chrome.h"
#include "cleaner_service.h"

typedef struct {
    cleaner_service *service;
    bool screenshot_mode;
    bool initial_scan_started;

    /* Filters & sorting */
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

    /* Cached service snapshot */
    cleaner_service_status status;
    uint64_t synced_generation;
    cleaner_target targets[CLEANER_MAX_TARGETS];
    size_t target_count;

    /* View scratch buffers */
    int view_indices[CLEANER_MAX_TARGETS];
    bool view_sel[CLEANER_MAX_TARGETS];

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

#endif
