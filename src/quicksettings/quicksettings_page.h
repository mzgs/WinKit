#ifndef WINKIT_QUICKSETTINGS_PAGE_H
#define WINKIT_QUICKSETTINGS_PAGE_H

#include <cui/cui.h>
#include <stdbool.h>
#include <stdint.h>
#include "app_chrome.h"
#include "quicksettings_service.h"

typedef struct {
    qs_service *service;
    bool screenshot_mode;
    bool initial_scan_started;

    /* Search & category filter */
    char filter[128];
    bool focus_search_pending;
    qs_category active_category;

    /* Power timeout view selector (0 = Plugged In / AC, 1 = On Battery / DC) */
    int power_source_tab;
    bool power_source_initialized;
    bool admin_banner_dismissed;

    /* Inline RDP Port input buffer */
    char rdp_port_buf[16];
    uint32_t rdp_port_synced;
    bool rdp_port_initialized;

    /* Synced live state */
    qs_service_status status;
    uint64_t synced_gen;
    qs_snapshot snap;

    /* Sidebar badge text */
    char badge_buf[16];
} quicksettings_page_state;

void quicksettings_page_init(quicksettings_page_state *page, bool screenshot_mode);
void quicksettings_page_shutdown(quicksettings_page_state *page);

void quicksettings_page_draw(quicksettings_page_state *page, cui_ctx *ui,
                             app_chrome *chrome, bool narrow);
void quicksettings_page_tick_background(quicksettings_page_state *page, cui_ctx *ui,
                                        app_chrome *chrome);
void quicksettings_page_focus_search(quicksettings_page_state *page);
const char *quicksettings_page_sidebar_badge(quicksettings_page_state *page);
void quicksettings_page_provide_palette_commands(quicksettings_page_state *page,
                                                 app_palette_builder *builder);

#endif /* WINKIT_QUICKSETTINGS_PAGE_H */
