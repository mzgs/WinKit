#ifndef WINKIT_POWER_PAGE_H
#define WINKIT_POWER_PAGE_H

#include <cui/cui.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "app_chrome.h"
#include "power_service.h"

typedef enum {
    POWER_TAB_PLANS = 0,
    POWER_TAB_BATTERY,
    POWER_TAB_WAKE,
    POWER_TAB_COUNT,
} power_tab;

typedef struct {
    power_service *service;
    bool screenshot_mode;
    bool initial_scan_started;

    int active_tab;

    /* Search filters */
    char plans_filter[128];
    char wake_filter[128];
    bool focus_search_pending;

    /* Raw output accordion state */
    bool lastwake_raw_open;

    /* Active Plan Quick Controls editable draft */
    power_plan_settings draft_settings;
    bool draft_initialized;
    bool draft_dirty;

    /* Periodic live battery telemetry refresh (Tab 2) */
    double last_battery_poll_time;

    /* Cached service state & snapshots */
    power_service_status status;
    uint64_t synced_plans_gen;
    uint64_t synced_battery_gen;
    uint64_t synced_wake_gen;

    power_plan_list plans;
    power_plan_settings settings;
    power_battery_info battery;
    power_lastwake_info lastwake;
    power_request_list requests;
    power_waketimer_list timers;
    power_wake_device_list wake_devices;

    /* Sidebar badge cache */
    char badge_buf[16];
} power_page_state;

void power_page_init(power_page_state *page, bool screenshot_mode, const char *settings_dir);
void power_page_shutdown(power_page_state *page);

void power_page_draw(power_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow);
void power_page_tick_background(power_page_state *page, cui_ctx *ui, app_chrome *chrome);
void power_page_focus_search(power_page_state *page);
void power_page_trigger_export(power_page_state *page, cui_ctx *ui, app_chrome *chrome);
const char *power_page_sidebar_badge(power_page_state *page);
void power_page_provide_palette_commands(power_page_state *page, app_palette_builder *builder);

#endif
