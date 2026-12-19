#ifndef WINKIT_TWEAK_PAGE_H
#define WINKIT_TWEAK_PAGE_H

#include <cui/cui.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "app_chrome.h"
#include "bloat_service.h"
#include "tweak_service.h"

typedef struct {
    tweak_service *service;
    bool screenshot_mode;
    bool initial_scan_started;

    /* Search */
    char filter[128];
    bool focus_search_pending;

    /* Options */
    bool create_restore_point;
    bool deprovision_all_users;
    bool restore_point_created_session;
    bool admin_banner_dismissed;
    bool explorer_banner_dismissed;
    bool reboot_banner_dismissed;

    /* Live vs staged desired states */
    tweak_service_status status;
    uint64_t synced_generation;
    tweak_state live_states[TWEAK_MAX_ITEMS];
    bool desired[TWEAK_MAX_ITEMS];
    bool desired_initialized;
    size_t item_count;

    /* Preinstalled / bloatware apps removal card */
    bloat_service *bloat_service;
    bool bloat_initial_scan_started;
    bloat_service_status bloat_status;
    uint64_t synced_apps_gen;
    uint64_t synced_bloat_queue_gen;
    bloat_app_list bloat_apps;
    bool *bloat_sel;
    size_t bloat_sel_cap;
    int *bloat_view_indices;
    size_t bloat_view_cap;
    bloat_job bloat_jobs[BLOAT_MAX_JOBS];
    size_t bloat_job_count;

    /* Inspector sheet (tweak or app package) */
    bool inspector_open;
    bool inspector_is_app;
    int inspector_index;
    char inspector_app_full_name[220];

    /* Cached filtered/sorted views (rebuilt only when scan generation or filter changes) */
    bool tweak_filter_cache_valid;
    size_t tweak_filter_cache_count;
    char tweak_filter_cache_query[128];
    size_t cached_cat_items[TWEAK_CAT_COUNT][TWEAK_MAX_ITEMS];
    size_t cached_cat_counts[TWEAK_CAT_COUNT];
    size_t cached_tweak_shown;

    bool apps_view_cache_valid;
    uint64_t apps_view_cache_gen;
    size_t apps_view_cache_count;
    char apps_view_cache_filter[128];
    size_t cached_apps_view_count;
    size_t cached_apps_total_removable;
    size_t cached_apps_recommended;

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
