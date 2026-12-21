#ifndef WINKIT_FILETOOLS_PAGE_H
#define WINKIT_FILETOOLS_PAGE_H

#include <cui/cui.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "app_chrome.h"
#include "filetools_service.h"

typedef struct {
    filetools_service *service;
    bool screenshot_mode;
    bool focus_search_pending;

    /* File Lock Finder */
    char lock_path[FILETOOLS_PATH_MAX];
    filetools_lock_list locks;
    uint64_t synced_lock_gen;

    bool confirm_kill_open;
    filetools_lock_entry confirm_kill_target;

    bool confirm_delete_reboot_open;
    char confirm_delete_reboot_path[FILETOOLS_PATH_MAX];

    /* Cached service status & sidebar badge */
    filetools_service_status status;
    char badge_buf[16];
} filetools_page_state;

void filetools_page_init(filetools_page_state *page, bool screenshot_mode, const char *settings_dir);
void filetools_page_shutdown(filetools_page_state *page);

void filetools_page_draw(filetools_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow);
void filetools_page_tick_background(filetools_page_state *page, cui_ctx *ui, app_chrome *chrome);
void filetools_page_focus_search(filetools_page_state *page);
const char *filetools_page_sidebar_badge(filetools_page_state *page);
void filetools_page_provide_palette_commands(filetools_page_state *page, app_palette_builder *builder);

#endif
