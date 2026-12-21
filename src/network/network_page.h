#ifndef WINKIT_NETWORK_PAGE_H
#define WINKIT_NETWORK_PAGE_H

#include <cui/cui.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "app_chrome.h"
#include "network_service.h"

typedef enum {
    NETWORK_TAB_DNS = 0,
    NETWORK_TAB_HOSTS,
    NETWORK_TAB_CONNS,
    NETWORK_TAB_WIFI,
    NETWORK_TAB_FIREWALL,
    NETWORK_TAB_COUNT,
} network_tab;

typedef enum {
    NETWORK_INSPECT_NONE = 0,
    NETWORK_INSPECT_CONN,
    NETWORK_INSPECT_WIFI,
    NETWORK_INSPECT_FW_RULE,
} network_inspect_kind;

typedef struct {
    network_service *service;
    bool screenshot_mode;
    bool initial_scan_started;

    int active_tab;
    bool focus_search_pending;

    /* Tab 0: DNS & Adapters */
    char selected_adapter_id[128];
    char custom_dns_primary[64];
    char custom_dns_secondary[64];
    char custom_dns_error[160];

    /* Tab 1: Hosts File */
    char hosts_filter[128];
    int hosts_status_filter;    /* 0 = All, 1 = Enabled, 2 = Disabled, 3 = WinKit Presets */
    network_hosts_doc hosts_working;
    bool hosts_dirty;
    bool add_host_open;
    char add_host_ip[64];
    char add_host_name[256];
    char add_host_comment[256];
    char add_host_error[192];

    /* Tab 2: Active Connections */
    char conns_filter[128];
    int conns_mode_filter;      /* 0 = All, 1 = Listening, 2 = Established, 3 = UDP */
    bool conns_auto_refresh;
    double conns_last_refresh;
    cui_table_sort conns_sort;

    /* Tab 3: Saved Wi-Fi */
    char wifi_filter[128];
    cui_table_sort wifi_sort;

    /* Tab 4: App Firewall */
    char fw_filter[128];
    int fw_mode_filter;         /* 0 = All, 1 = Blocked, 2 = Allowed, 3 = Outbound, 4 = Inbound, 5 = WinKit Rules */
    cui_table_sort fw_sort;
    bool add_fw_open;
    char add_fw_name[200];
    char add_fw_app[512];
    int add_fw_action;          /* 0 = Block, 1 = Allow */
    int add_fw_dir_mode;        /* 0 = Both (In+Out), 1 = Outbound, 2 = Inbound */
    char add_fw_error[192];

    /* Slide-over detail inspector */
    bool inspector_open;
    network_inspect_kind inspect_kind;
    char inspect_id[320];

    /* Cached service state & snapshots */
    network_service_status status;
    uint64_t synced_adapters_gen;
    uint64_t synced_bench_gen;
    uint64_t synced_hosts_gen;
    uint64_t synced_conns_gen;
    uint64_t synced_wifi_gen;
    uint64_t synced_fw_gen;

    network_adapter_list adapters;
    network_dns_bench_result bench;
    network_hosts_doc hosts;
    network_conn_list conns;
    network_wifi_list wifi;
    network_fw_status fw_status;
    network_fw_rule_list fw_rules;

    /* Reusable scratch array for filtered/sorted row indices */
    int *view_indices;
    size_t view_cap;

    /* Sidebar badge cache */
    char badge_buf[16];
} network_page_state;

void network_page_init(network_page_state *page, bool screenshot_mode, const char *settings_dir);
void network_page_shutdown(network_page_state *page);

void network_page_draw(network_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow);
void network_page_tick_background(network_page_state *page, cui_ctx *ui, app_chrome *chrome);
void network_page_focus_search(network_page_state *page);
void network_page_trigger_export(network_page_state *page, cui_ctx *ui, app_chrome *chrome);
const char *network_page_sidebar_badge(network_page_state *page);
void network_page_provide_palette_commands(network_page_state *page, app_palette_builder *builder);

#endif
