#ifndef WINKIT_SYSINFO_PAGE_H
#define WINKIT_SYSINFO_PAGE_H

#include <cui/cui.h>
#include <stdbool.h>
#include <stdint.h>
#include "app_chrome.h"
#include "sysinfo_service.h"

typedef struct {
    sysinfo_service *service;
    bool screenshot_mode;
    bool initial_scan_started;
    bool pawnio_auto_install_triggered;

    char filter[128];
    bool focus_search_pending;

    bool live_monitoring;
    double last_sample_time;
    bool oem_key_revealed;

    sysinfo_service_status status;
    uint64_t synced_generation;
    sysinfo_snapshot snapshot;
    sysinfo_telemetry telemetry;
} sysinfo_page_state;

void sysinfo_page_init(sysinfo_page_state *page, bool screenshot_mode);
void sysinfo_page_shutdown(sysinfo_page_state *page);

/* Draw the complete System Info page inside a bounded FILL column. */
void sysinfo_page_draw(sysinfo_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow);

/* Poll scan completion while another sidebar page is active (zero work if never opened). */
void sysinfo_page_tick_background(sysinfo_page_state *page, cui_ctx *ui, app_chrome *chrome);

/* Focus the search input on the next frame (Ctrl+F). */
void sysinfo_page_focus_search(sysinfo_page_state *page);

/* Trigger Save/Export dialog (Ctrl+S when System Info is active). */
void sysinfo_page_trigger_export(sysinfo_page_state *page, cui_ctx *ui, app_chrome *chrome);

/* Command Palette integration. */
void sysinfo_page_provide_palette_commands(sysinfo_page_state *page, app_palette_builder *builder);

/* Pure gate determining whether opening System Info should auto-install PawnIO once. */
bool sysinfo_should_auto_install_pawnio(bool active_view, bool screenshot_mode,
                                        bool loaded, bool busy, bool installing,
                                        sysinfo_pawnio_status status,
                                        bool already_attempted);

#endif
