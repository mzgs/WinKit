#ifndef WINKIT_DIAG_PAGE_H
#define WINKIT_DIAG_PAGE_H

#include <cui/cui.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "app_chrome.h"
#include "diag_service.h"

typedef enum {
    DIAG_TAB_BSOD = 0,
    DIAG_TAB_EVENTS,
    DIAG_TAB_COUNT,
} diag_tab;

typedef enum {
    DIAG_INSPECT_NONE = 0,
    DIAG_INSPECT_CRASH,
    DIAG_INSPECT_EVENT,
} diag_inspect_kind;

typedef struct {
    diag_service *service;
    bool screenshot_mode;
    bool initial_scan_started;

    int active_tab;

    /* Tab 0: BSOD & Minidump Analyzer filters & sort */
    char crash_filter[128];
    int crash_source_filter;    /* 0 = All, 1 = Minidumps / MEMORY.DMP, 2 = Event Log */
    cui_table_sort crash_sort;

    /* Tab 1: Critical Event Log filters & sort */
    char event_filter[128];
    int event_category_filter;  /* diag_event_category: 0 = All Errors & Critical, 1..5 = curated */
    int event_level_filter;     /* 0 = All, 1 = Critical, 2 = Error, 3 = Warning */
    int event_channel_filter;   /* 0 = All Channels, 1 = System, 2 = Application */
    cui_table_sort event_sort;

    bool focus_search_pending;

    /* Slide-over detail inspector */
    bool inspector_open;
    diag_inspect_kind inspect_kind;
    char inspect_id[256];
    bool event_raw_xml_open;

    /* Cached service state & snapshots */
    diag_service_status status;
    uint64_t synced_crashes_gen;
    uint64_t synced_events_gen;

    diag_crash_list crashes;
    diag_event_list events;
    diag_summary summary;

    /* Reusable scratch array for filtered/sorted view indices */
    int *view_indices;
    size_t view_cap;

    /* Sidebar badge cache */
    char badge_buf[16];
} diag_page_state;

void diag_page_init(diag_page_state *page, bool screenshot_mode, const char *settings_dir);
void diag_page_shutdown(diag_page_state *page);

void diag_page_draw(diag_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow);
void diag_page_tick_background(diag_page_state *page, cui_ctx *ui, app_chrome *chrome);
void diag_page_focus_search(diag_page_state *page);
void diag_page_trigger_export(diag_page_state *page, cui_ctx *ui, app_chrome *chrome);
const char *diag_page_sidebar_badge(diag_page_state *page);
void diag_page_provide_palette_commands(diag_page_state *page, app_palette_builder *builder);

#endif
