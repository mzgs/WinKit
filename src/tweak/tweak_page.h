#ifndef WINKIT_TWEAK_PAGE_H
#define WINKIT_TWEAK_PAGE_H

#include <cui/cui.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "app_chrome.h"
#include "tweak_service.h"

typedef struct {
    tweak_service *service;
    bool screenshot_mode;
    bool initial_scan_started;

    /* Filters */
    int active_category; /* 0 = All, 1..TWEAK_CAT_COUNT */
    int state_filter;    /* 0 = All, 1 = Applied, 2 = Pending, 3 = Safe Only */
    char filter[128];
    bool focus_search_pending;

    /* Options */
    bool create_restore_point;
    bool auto_open_log;
    bool restore_point_created_session;
    bool explorer_banner_dismissed;
    bool reboot_banner_dismissed;

    /* Live vs staged desired states */
    tweak_service_status status;
    uint64_t synced_generation;
    tweak_state live_states[TWEAK_MAX_ITEMS];
    bool desired[TWEAK_MAX_ITEMS];
    bool desired_initialized;
    size_t item_count;

    /* Inspector sheet */
    bool inspector_open;
    int inspector_index;

    /* Output log drawer */
    bool drawer_open;
    char *term_text;
    cui_terminal_line *term_lines;
    cui_terminal_buffer term;
    bool has_term_output;

    /* Sidebar badge text cache */
    char badge_buf[16];
} tweak_page_state;

void tweak_page_init(tweak_page_state *page, bool screenshot_mode, const char *backup_dir);
void tweak_page_shutdown(tweak_page_state *page);

void tweak_page_draw(tweak_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow);
void tweak_page_tick_background(tweak_page_state *page, cui_ctx *ui, app_chrome *chrome);
void tweak_page_focus_search(tweak_page_state *page);
void tweak_page_trigger_export(tweak_page_state *page, cui_ctx *ui, app_chrome *chrome);
const char *tweak_page_sidebar_badge(tweak_page_state *page);
void tweak_page_provide_palette_commands(tweak_page_state *page, app_palette_builder *builder);

#endif
