#ifndef WINKIT_FRESH_PAGE_H
#define WINKIT_FRESH_PAGE_H

#include "app_chrome.h"
#include "app_icons.h"
#include "fresh_model.h"
#include "fresh_service.h"
#include <cui/cui.h>
#include <stdbool.h>
#include <stdint.h>

typedef void (*fresh_navigate_fn)(cui_ctx *ui, const char *page_slug, void *user);

typedef struct {
    fresh_service *service;
    fresh_service_status status;
    bool screenshot_mode;
    bool initial_scan_started;

    /* Live readiness snapshots */
    uint64_t synced_readiness_gen;
    uint64_t synced_run_gen;
    tweak_state tweak_states[TWEAK_MAX_ITEMS];
    size_t tweak_state_count;
    bloat_app_list bloat_apps;
    winget_package_list installed_apps;
    winget_package_list updates;
    fresh_step_progress steps[FRESH_STEP_COUNT];

    /* User's configured Fresh Install plan */
    fresh_plan plan;

    /* App filter & custom package ID state in Step 5 */
    char app_search[128];
    char custom_app_id[WINGET_ID_MAX];
    int app_filter_mode; /* -2 = All, -1 = Selected Only, 0..APPS_POPULAR_CAT_COUNT-1 = Category */
    bool focus_search_pending;

    /* Capture This PC workflow */
    bool pending_capture_pc;
    bool last_captured_pc;

    /* UI chrome & drawer state */
    bool auto_open_log;
    bool drawer_open;
    bool preview_tweaks_open;
    bool admin_banner_dismissed;
    bool explorer_banner_dismissed;
    bool reboot_banner_dismissed;

    /* Pending cross-page refresh flags (consumed by main.c after a run finishes) */
    bool pending_refresh_bloat;
    bool pending_refresh_tweaks;
    bool pending_refresh_apps;

    /* Optional callback to jump to another WinKit sidebar page */
    fresh_navigate_fn navigate_fn;
    void *navigate_user;

    /* Non-owning shared icon cache (owned by Apps page) for real app/runtime icons */
    app_icon_cache *icons;

    /* Live output terminal */
    cui_terminal_buffer term;
    char *term_text;
    cui_terminal_line *term_lines;
    bool has_term_output;

    char badge_buf[24];
} fresh_page_state;

void fresh_page_init(fresh_page_state *page, bool screenshot_mode, const char *backup_dir);
void fresh_page_set_navigator(fresh_page_state *page, fresh_navigate_fn fn, void *user);
void fresh_page_set_icon_cache(fresh_page_state *page, app_icon_cache *icons);
void fresh_page_set_winget_service(fresh_page_state *page, winget_service *shared_winget);
void fresh_page_shutdown(fresh_page_state *page);

void fresh_page_draw(fresh_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow);
void fresh_page_tick_background(fresh_page_state *page, cui_ctx *ui, app_chrome *chrome);
void fresh_page_focus_search(fresh_page_state *page);
void fresh_page_trigger_export(fresh_page_state *page, cui_ctx *ui, app_chrome *chrome);
void fresh_page_trigger_capture(fresh_page_state *page, cui_ctx *ui, app_chrome *chrome);
bool fresh_page_consume_changes(fresh_page_state *page,
                                bool *bloat_out, bool *tweaks_out, bool *apps_out);
const char *fresh_page_sidebar_badge(fresh_page_state *page);
void fresh_page_provide_palette_commands(fresh_page_state *page, app_palette_builder *builder);

#endif
