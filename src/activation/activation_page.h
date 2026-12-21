#ifndef WINKIT_ACTIVATION_PAGE_H
#define WINKIT_ACTIVATION_PAGE_H

#include <cui/cui.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "app_chrome.h"
#include "activation_service.h"

typedef struct {
    activation_service *service;
    bool screenshot_mode;
    bool initial_status_started;

    /* Cached service status snapshot */
    activation_service_status status;

    /* Script runner state */
    char script_path[1024];
    char script_error[160];

    /* Genuine product key entry */
    bool key_panel_open;
    bool oem_key_revealed;
    char product_key[40];
    char product_key_error[160];

    bool focus_script_pending;

    /* Detailed license inspector sheet (slmgr /dlv) */
    bool details_open;
    activation_details_info details;
    uint64_t cached_details_gen;

    /* Sidebar badge cache */
    char badge_buf[16];
} activation_page_state;

void activation_page_init(activation_page_state *page, bool screenshot_mode);
void activation_page_shutdown(activation_page_state *page);

void activation_page_draw(activation_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow);
void activation_page_tick_background(activation_page_state *page, cui_ctx *ui, app_chrome *chrome);
void activation_page_focus_search(activation_page_state *page);
const char *activation_page_sidebar_badge(activation_page_state *page);
void activation_page_provide_palette_commands(activation_page_state *page, app_palette_builder *builder);

#endif
