#ifndef WINKIT_DISK_PAGE_H
#define WINKIT_DISK_PAGE_H

#include <cui/cui.h>
#include <stdbool.h>
#include <stdint.h>
#include "app_chrome.h"
#include "disk_model.h"
#include "disk_service.h"

enum {
    DISK_TAB_DRIVES = 0,
    DISK_TAB_WIPER,
    DISK_TAB_HEALTH,
    DISK_TAB_COUNT,
};

enum {
    DISK_HEALTH_VIEW_SMART = 0,
    DISK_HEALTH_VIEW_BENCH,
    DISK_HEALTH_VIEW_USB,
    DISK_HEALTH_VIEW_COUNT,
};

enum {
    DISK_SMART_MAX_CACHED = 32,
};

typedef struct {
    disk_service *service;
    disk_service_status status;
    disk_inventory inventory;
    uint64_t synced_generation;

    bool screenshot_mode;
    bool initial_scan_started;
    int active_tab;

    /* Drives tab filter & search */
    char filter[128];
    bool focus_search_pending;
    int category_filter; /* 0 = All, 1..DISK_CAT_COUNT = disk_category + 1 */

    /* Right-side Drive Inspector sheet */
    bool inspector_open;
    int inspector_disk_index;

    /* Drive Wiper configuration */
    int wipe_scope;                  /* DISK_WIPE_SCOPE_* */
    int wipe_selected_disk_index;    /* PhysicalDrive index or -1 */
    char wipe_selected_volume[16];   /* e.g. "E:\\" */
    int wipe_method;                 /* DISK_WIPE_* */
    bool wipe_verify;
    bool wipe_format_after;
    int wipe_format_fs;              /* DISK_FS_* */
    int wipe_format_part_style;      /* 0 = GPT, 1 = MBR */
    char wipe_format_label[DISK_WIPE_LABEL_MAX + 1];
    bool wipe_scrub_filenames;

    /* Permanent wipe confirmation dialog */
    bool confirm_open;
    bool confirm_ack_checked;
    char confirm_typed[64];
    char confirm_error[160];

    /* Fix & Restore Full Capacity dialog (USB / Flash / External drives) */
    bool fix_dialog_open;
    int fix_disk_index;
    int fix_fs;                      /* DISK_FS_* */
    int fix_part_style;              /* 0 = GPT, 1 = MBR */
    char fix_label[DISK_WIPE_LABEL_MAX + 1];
    bool fix_ack_checked;
    char fix_error[160];

    /* USB Virus Cleaner modal dialog */
    bool virus_dialog_open;
    int virus_disk_index;
    char virus_volume_root[16];
    uint64_t synced_virus_gen;
    uint64_t synced_defender_gen;
    bool virus_scan_loaded;
    disk_virus_report virus_report;
    bool *virus_selected;
    size_t virus_selected_cap;
    bool has_virus_clean_msg;
    bool virus_clean_ok;
    char virus_clean_msg[256];
    bool has_defender_result;
    disk_defender_result defender_result;

    /* Last completed wipe/fix result banner */
    bool has_last_result;
    bool last_result_is_fix;
    bool last_result_ok;
    bool last_result_cancelled;
    char last_result_summary[320];
    char last_result_error[256];

    /* Health & Tests tab: S.M.A.R.T., Speed Benchmark, Fake USB Tester */
    int health_subview;                  /* DISK_HEALTH_VIEW_* */
    int smart_selected_disk_index;       /* PhysicalDrive index or -1 */
    uint64_t synced_smart_gen;
    size_t smart_count;
    disk_smart_info smart_items[DISK_SMART_MAX_CACHED];

    char bench_selected_volume[16];      /* e.g. "C:\\" */
    int bench_size_preset;               /* DISK_BENCH_SIZE_* */
    uint64_t synced_bench_gen;
    bool has_bench_result;
    disk_bench_result bench_result;

    char usb_test_selected_volume[16];   /* e.g. "E:\\" */
    int usb_test_mode;                   /* DISK_USB_TEST_* */
    uint64_t synced_usb_test_gen;
    bool has_usb_test_result;
    disk_usb_test_result usb_test_result;

    char badge_buf[24];

    void (*on_navigate)(cui_ctx *ui, const char *slug, void *user);
    void *on_navigate_user;
} disk_page_state;

void disk_page_init(disk_page_state *page, bool screenshot_mode);
void disk_page_set_navigator(disk_page_state *page,
                             void (*fn)(cui_ctx *ui, const char *slug, void *user),
                             void *user);
void disk_page_shutdown(disk_page_state *page);
void disk_page_tick_background(disk_page_state *page, cui_ctx *ui, app_chrome *chrome);
void disk_page_draw(disk_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow);
void disk_page_focus_search(disk_page_state *page);
const char *disk_page_sidebar_badge(disk_page_state *page);
void disk_page_provide_palette_commands(disk_page_state *page, app_palette_builder *builder);

#endif
