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
