#include "network_page.h"
#include "winkit_common.h"
#include <cui/cui_app.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- Scratch & Lookup Helpers ---------------- */

static bool ensure_view_scratch(network_page_state *page, size_t needed) {
    if (needed <= page->view_cap) return true;
    size_t next = page->view_cap ? page->view_cap * 2 : 64;
    while (next < needed) next *= 2;
    int *idx = realloc(page->view_indices, next * sizeof(int));
    if (!idx) return false;
    page->view_indices = idx;
    page->view_cap = next;
    return true;
}

static float dialog_body_max_height(cui_ctx *ui) {
    float vp_h = ui ? cui_viewport_size(ui).y : 720.0f;
    float h = vp_h - 220.0f;
    if (h < 180.0f) h = 180.0f;
    if (h > 520.0f) h = 520.0f;
    return h;
}

static const network_adapter *get_selected_adapter(network_page_state *page) {
    if (!page || page->adapters.count == 0) return NULL;
    if (page->selected_adapter_id[0]) {
        for (size_t i = 0; i < page->adapters.count; ++i) {
            if (winkit_str_eq_ci(page->adapters.items[i].id, page->selected_adapter_id)) {
                return &page->adapters.items[i];
            }
        }
    }
    /* Default to first Up adapter with an IPv4 address, else first Up adapter, else index 0 */
    for (size_t i = 0; i < page->adapters.count; ++i) {
        if (page->adapters.items[i].is_up && page->adapters.items[i].ipv4[0]) {
            snprintf(page->selected_adapter_id, sizeof page->selected_adapter_id, "%s",
                     page->adapters.items[i].id);
            return &page->adapters.items[i];
        }
    }
    for (size_t i = 0; i < page->adapters.count; ++i) {
        if (page->adapters.items[i].is_up) {
            snprintf(page->selected_adapter_id, sizeof page->selected_adapter_id, "%s",
                     page->adapters.items[i].id);
            return &page->adapters.items[i];
        }
    }
    snprintf(page->selected_adapter_id, sizeof page->selected_adapter_id, "%s",
             page->adapters.items[0].id);
    return &page->adapters.items[0];
}

static const network_dns_bench_entry *find_bench_entry(const network_page_state *page,
                                                       const char *preset_id) {
    if (!page || !preset_id || !page->bench.has_results) return NULL;
    for (size_t i = 0; i < page->bench.count; ++i) {
        if (winkit_str_eq_ci(page->bench.entries[i].preset_id, preset_id)) {
            return &page->bench.entries[i];
        }
    }
    return NULL;
}

static const network_connection *find_conn_by_id(const network_page_state *page, const char *id) {
    if (!page || !id || !id[0]) return NULL;
    for (size_t i = 0; i < page->conns.count; ++i) {
        if (winkit_str_eq_ci(page->conns.items[i].id, id)) return &page->conns.items[i];
    }
    return NULL;
}

static const network_wifi_profile *find_wifi_by_id(const network_page_state *page, const char *id) {
    if (!page || !id || !id[0]) return NULL;
    for (size_t i = 0; i < page->wifi.count; ++i) {
        if (winkit_str_eq_ci(page->wifi.items[i].id, id)) return &page->wifi.items[i];
    }
    return NULL;
}

static const network_fw_rule *find_fw_rule_by_id(const network_page_state *page, const char *id) {
    if (!page || !id || !id[0]) return NULL;
    for (size_t i = 0; i < page->fw_rules.count; ++i) {
        if (winkit_str_eq_ci(page->fw_rules.items[i].id, id)) return &page->fw_rules.items[i];
    }
    return NULL;
}

static const char *path_basename(const char *path) {
    if (!path || !path[0]) return "Any Program";
    const char *bs = strrchr(path, '\\');
    const char *fs = strrchr(path, '/');
    const char *sep = (bs && fs) ? (bs > fs ? bs : fs) : (bs ? bs : fs);
    return (sep && sep[1]) ? sep + 1 : path;
}

static void open_inspect(network_page_state *page, network_inspect_kind kind, const char *id) {
    if (!page || !id || !id[0]) return;
    page->inspect_kind = kind;
    snprintf(page->inspect_id, sizeof page->inspect_id, "%s", id);
    page->inspector_open = true;
}

static void open_add_host_dialog(network_page_state *page) {
    if (!page) return;
    snprintf(page->add_host_ip, sizeof page->add_host_ip, "0.0.0.0");
    page->add_host_name[0] = '\0';
    page->add_host_comment[0] = '\0';
    page->add_host_error[0] = '\0';
    page->add_host_open = true;
}

static void open_add_fw_dialog(network_page_state *page, const char *prefill_app) {
    if (!page) return;
    page->add_fw_name[0] = '\0';
    if (prefill_app && prefill_app[0]) {
        snprintf(page->add_fw_app, sizeof page->add_fw_app, "%s", prefill_app);
    } else {
        page->add_fw_app[0] = '\0';
    }
    page->add_fw_action = 0;   /* Block */
    page->add_fw_dir_mode = 0; /* Both (In + Out) */
    page->add_fw_error[0] = '\0';
    page->add_fw_open = true;
}

static void open_port_rule_dialog(network_page_state *page, const char *prefill_ports,
                                  int prefill_proto, bool block_mode) {
    if (!page) return;
    if (prefill_ports && prefill_ports[0]) {
        snprintf(page->port_dialog_ports, sizeof page->port_dialog_ports, "%s", prefill_ports);
    } else {
        page->port_dialog_ports[0] = '\0';
    }
    page->port_dialog_name[0] = '\0';
    page->port_dialog_action = block_mode ? 1 : 0; /* 0 = Allow (Open), 1 = Block (Close) */
    page->port_dialog_proto = (prefill_proto >= 0 && prefill_proto <= 2) ? prefill_proto : 0;
    page->port_dialog_dir = 0; /* Inbound */
    page->port_dialog_prof_domain = true;
    page->port_dialog_prof_private = true;
    page->port_dialog_prof_public = true;
    page->port_dialog_error[0] = '\0';
    page->port_rule_dialog_open = true;
}

static void trigger_relaunch_admin(cui_ctx *ui, app_chrome *chrome) {
    if (chrome) {
        app_chrome_relaunch_as_admin(chrome, ui, "network");
    }
}

static void draw_admin_notice(const network_page_state *page, cui_ctx *ui, app_chrome *chrome,
                              const char *reason) {
    if (page->status.is_admin) return;
    cui_row(ui, .width = CUI_FILL, .pad_x = 12, .pad_y = 7, .gap = 10, .radius = 8,
            .bg = CUI_COLOR_SURFACE_MUTED, .border = 1,
            .border_color = CUI_COLOR_BORDER_SUBTLE, .align = CUI_ALIGN_CENTER, .wrap = true) {
        cui_icon(ui, CUI_ICON_SHIELD, 15, CUI_COLOR_WARNING);
        cui_text(ui, reason, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY, .width = CUI_FILL);
        if (cui_button(ui, "Restart as Administrator", .icon = CUI_ICON_SHIELD,
                       .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
            trigger_relaunch_admin(ui, chrome);
        }
    }
}

static void draw_search_input(network_page_state *page, cui_ctx *ui, const char *id,
                              char *buf, size_t cap, const char *placeholder) {
    cui_search(ui, id, buf, cap, .placeholder = placeholder,
               .size = CUI_SIZE_SM, .width = CUI_FILL);
    if (page->focus_search_pending) {
        page->focus_search_pending = false;
        cui_set_focus(ui, cui_make_id(ui, id));
    }
}

static void draw_kv_row(cui_ctx *ui, const char *label, const char *value, bool mono) {
    cui_row(ui, .width = CUI_FILL, .gap = 10, .align = CUI_ALIGN_START) {
        cui_text(ui, label, .size = 11, .color = CUI_COLOR_TEXT_MUTED, .width = CUI_PX(116));
        cui_text(ui, (value && value[0]) ? value : "—",
                 .font = mono ? CUI_FONT_MONO : CUI_FONT_BODY,
                 .size = mono ? 11.0f : 12.0f,
                 .color = (value && value[0]) ? CUI_COLOR_FOREGROUND : CUI_COLOR_TEXT_MUTED,
                 .selectable = true,
                 .width = CUI_FILL);
    }
}

static void copy_with_toast(cui_ctx *ui, app_chrome *chrome, const char *text, const char *label) {
    if (!ui || !text || !text[0]) return;
    cui_clipboard_set(ui, text);
    if (chrome) {
        char msg[160];
        snprintf(msg, sizeof msg, "Copied %s to clipboard.", label ? label : "text");
        app_chrome_notify(chrome, ui, msg, CUI_TONE_SUCCESS);
    }
}

static void export_wifi_xml(const network_wifi_profile *wp, cui_ctx *ui, app_chrome *chrome) {
    if (!wp || !ui) return;
    if (!wp->raw_xml[0]) {
        if (chrome) {
            app_chrome_notify(chrome, ui, "Profile XML is empty for this network.", CUI_TONE_WARNING);
        }
        return;
    }
    char def_name[160];
    snprintf(def_name, sizeof def_name, "wifi-%s.xml", wp->profile_name[0] ? wp->profile_name : "profile");
    for (size_t i = 0; def_name[i]; ++i) {
        char c = def_name[i];
        if (c == '\\' || c == '/' || c == ':' || c == '*' || c == '?' ||
            c == '"' || c == '<' || c == '>' || c == '|') {
            def_name[i] = '_';
        }
    }
    char path[4096] = { 0 };
    if (!cui_app_file_dialog(NULL, &(cui_file_dialog_opts){
            .kind = CUI_FILE_SAVE,
            .title = "Export Wi-Fi Profile XML",
            .filter_name = "XML Files",
            .filter = "xml",
            .default_name = def_name,
        }, path, sizeof path)) {
        return;
    }
    bool ok = network_service_write_utf8_file(path, wp->raw_xml);
    if (chrome) {
        app_chrome_notify(chrome, ui,
                          ok ? "Exported Wi-Fi profile XML." : "Could not write Wi-Fi XML file.",
                          ok ? CUI_TONE_SUCCESS : CUI_TONE_DANGER);
    }
}

/* ---------------- Service Synchronization ---------------- */

static void sync_service_state(network_page_state *page, cui_ctx *ui, app_chrome *chrome,
                               bool start_if_needed) {
    if (!page || !page->service) return;

    if (start_if_needed && !page->initial_scan_started && !page->screenshot_mode) {
        page->initial_scan_started = true;
        network_service_request_scan_all(page->service);
    }

    network_service_get_status(page->service, &page->status);

    if (page->status.adapters_gen != page->synced_adapters_gen) {
        page->synced_adapters_gen = page->status.adapters_gen;
        network_service_copy_adapters(page->service, &page->adapters);
    }
    if (page->status.bench_gen != page->synced_bench_gen) {
        page->synced_bench_gen = page->status.bench_gen;
        network_service_copy_bench(page->service, &page->bench);
    }
    if (page->status.hosts_gen != page->synced_hosts_gen) {
        page->synced_hosts_gen = page->status.hosts_gen;
        network_service_copy_hosts(page->service, &page->hosts);
        if (!page->hosts_dirty) {
            network_hosts_doc_copy(&page->hosts_working, &page->hosts);
        }
    }
    if (page->status.conns_gen != page->synced_conns_gen) {
        page->synced_conns_gen = page->status.conns_gen;
        network_service_copy_conns(page->service, &page->conns);
    }
    if (page->status.wifi_gen != page->synced_wifi_gen) {
        page->synced_wifi_gen = page->status.wifi_gen;
        network_service_copy_wifi(page->service, &page->wifi);
    }
    if (page->status.fw_gen != page->synced_fw_gen) {
        page->synced_fw_gen = page->status.fw_gen;
        network_service_copy_firewall(page->service, &page->fw_status, &page->fw_rules);
    }

    network_event ev;
    while (network_service_pop_event(page->service, &ev)) {
        if (chrome && ui) {
            cui_tone tone = (ev.level == NETWORK_EVENT_OK)   ? CUI_TONE_SUCCESS
                          : (ev.level == NETWORK_EVENT_WARN) ? CUI_TONE_WARNING
                                                             : CUI_TONE_DANGER;
            app_chrome_notify(chrome, ui, ev.message, tone);
        }
    }

    if (ui && network_service_is_busy(page->service)) {
        cui_request_wakeup(ui, 0.08f);
    }
}

/* ---------------- Lifecycle ---------------- */

void network_page_init(network_page_state *page, bool screenshot_mode, const char *settings_dir) {
    if (!page) return;
    memset(page, 0, sizeof *page);
    page->screenshot_mode = screenshot_mode;
    page->active_tab = NETWORK_TAB_DNS;
    page->bench.fastest_index = -1;

    page->conns_sort.column = 5; /* Process */
    page->conns_sort.descending = false;
    page->ports_listen_sort.column = 0; /* Port */
    page->ports_listen_sort.descending = false;
    page->ports_rules_sort.column = 0;  /* Port(s) */
    page->ports_rules_sort.descending = false;
    page->port_dialog_prof_domain = true;
    page->port_dialog_prof_private = true;
    page->port_dialog_prof_public = true;
    page->wifi_sort.column = 0;
    page->wifi_sort.descending = false;
    page->fw_sort.column = 0;
    page->fw_sort.descending = false;

    network_adapter_list_init(&page->adapters);
    network_hosts_doc_init(&page->hosts);
    network_hosts_doc_init(&page->hosts_working);
    network_conn_list_init(&page->conns);
    network_wifi_list_init(&page->wifi);
    network_fw_rule_list_init(&page->fw_rules);

    page->service = network_service_create(settings_dir);
    if (page->service) {
        network_service_get_status(page->service, &page->status);
    }
}

void network_page_shutdown(network_page_state *page) {
    if (!page) return;
    if (page->service) {
        network_service_destroy(page->service);
        page->service = NULL;
    }
    network_adapter_list_free(&page->adapters);
    network_hosts_doc_free(&page->hosts);
    network_hosts_doc_free(&page->hosts_working);
    network_conn_list_free(&page->conns);
    network_wifi_list_free(&page->wifi);
    network_fw_rule_list_free(&page->fw_rules);
    free(page->view_indices);
    memset(page, 0, sizeof *page);
}

void network_page_tick_background(network_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    sync_service_state(page, ui, chrome, false);
}

void network_page_focus_search(network_page_state *page) {
    if (page) page->focus_search_pending = true;
}

const char *network_page_sidebar_badge(network_page_state *page) {
    if (!page) return NULL;
    size_t pending = page->status.queued_actions + (page->status.action_busy ? 1 : 0);
    if (pending > 0) {
        snprintf(page->badge_buf, sizeof page->badge_buf, "%zu", pending);
        return page->badge_buf;
    }
    return NULL;
}

void network_page_trigger_export(network_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    if (!page || !ui) return;
    char path[4096] = { 0 };
    if (!cui_app_file_dialog(NULL, &(cui_file_dialog_opts){
            .kind = CUI_FILE_SAVE,
            .title = "Export Network & Firewall Snapshot",
            .filter_name = "JSON",
            .filter = "json",
            .default_name = "winkit-network-snapshot.json",
        }, path, sizeof path)) {
        return;
    }
    const network_hosts_doc *hdoc = page->hosts_dirty ? &page->hosts_working : &page->hosts;
    char *json = network_export_snapshot_json(&page->adapters, &page->bench, hdoc,
                                              &page->conns, &page->wifi,
                                              &page->fw_status, &page->fw_rules);
    bool ok = json && network_service_write_utf8_file(path, json);
    free(json);
    if (chrome) {
        app_chrome_notify(chrome, ui,
                          ok ? "Exported Network & Firewall snapshot."
                             : "Could not export snapshot file.",
                          ok ? CUI_TONE_SUCCESS : CUI_TONE_DANGER);
    }
}

/* ---------------- Sorting Comparators ---------------- */

typedef struct {
    const network_conn_list *conns;
    const network_wifi_list *wifi;
    const network_fw_rule_list *fw;
    int col;
    bool desc;
} sort_ctx;

static sort_ctx g_sort;

static int cmp_conn_idx(const void *pa, const void *pb) {
    int ia = *(const int *)pa;
    int ib = *(const int *)pb;
    const network_connection *a = &g_sort.conns->items[ia];
    const network_connection *b = &g_sort.conns->items[ib];
    int cmp = 0;
    switch (g_sort.col) {
    case 0: cmp = (int)a->proto - (int)b->proto; break;
    case 1: cmp = winkit_str_cmp_ci(a->local_endpoint, b->local_endpoint); break;
    case 2: cmp = winkit_str_cmp_ci(a->remote_endpoint, b->remote_endpoint); break;
    case 3: cmp = (int)a->state - (int)b->state; break;
    case 4: cmp = (a->pid < b->pid) ? -1 : (a->pid > b->pid ? 1 : 0); break;
    case 5: cmp = winkit_str_cmp_ci(a->process_name, b->process_name); break;
    default: cmp = winkit_str_cmp_ci(a->process_name, b->process_name); break;
    }
    if (cmp == 0) cmp = winkit_str_cmp_ci(a->process_name, b->process_name);
    if (cmp == 0) cmp = ia - ib;
    return g_sort.desc ? -cmp : cmp;
}

static int cmp_wifi_idx(const void *pa, const void *pb) {
    int ia = *(const int *)pa;
    int ib = *(const int *)pb;
    const network_wifi_profile *a = &g_sort.wifi->items[ia];
    const network_wifi_profile *b = &g_sort.wifi->items[ib];
    int cmp = 0;
    switch (g_sort.col) {
    case 0: cmp = winkit_str_cmp_ci(a->ssid, b->ssid); break;
    case 1: cmp = winkit_str_cmp_ci(a->auth, b->auth); break;
    case 2: cmp = winkit_str_cmp_ci(a->connection_mode, b->connection_mode); break;
    default: cmp = winkit_str_cmp_ci(a->ssid, b->ssid); break;
    }
    if (cmp == 0) cmp = ia - ib;
    return g_sort.desc ? -cmp : cmp;
}

static int cmp_fw_idx(const void *pa, const void *pb) {
    int ia = *(const int *)pa;
    int ib = *(const int *)pb;
    const network_fw_rule *a = &g_sort.fw->items[ia];
    const network_fw_rule *b = &g_sort.fw->items[ib];
    int cmp = 0;
    switch (g_sort.col) {
    case 0: cmp = winkit_str_cmp_ci(a->name, b->name); break;
    case 1: cmp = winkit_str_cmp_ci(a->app_path, b->app_path); break;
    case 2: cmp = (int)a->direction - (int)b->direction; break;
    case 3: cmp = (int)a->action - (int)b->action; break;
    case 4: cmp = (a->enabled == b->enabled) ? 0 : (a->enabled ? -1 : 1); break;
    default: cmp = winkit_str_cmp_ci(a->name, b->name); break;
    }
    if (cmp == 0) cmp = winkit_str_cmp_ci(a->name, b->name);
    if (cmp == 0) cmp = ia - ib;
    return g_sort.desc ? -cmp : cmp;
}

static int cmp_port_listen_idx(const void *pa, const void *pb) {
    int ia = *(const int *)pa;
    int ib = *(const int *)pb;
    const network_connection *a = &g_sort.conns->items[ia];
    const network_connection *b = &g_sort.conns->items[ib];
    int cmp = 0;
    switch (g_sort.col) {
    case 0: cmp = (int)a->local_port - (int)b->local_port; break;
    case 1: cmp = (int)a->proto - (int)b->proto; break;
    case 2: cmp = winkit_str_cmp_ci(a->local_addr, b->local_addr); break;
    case 3: cmp = winkit_str_cmp_ci(a->process_name, b->process_name); break;
    case 4: cmp = (a->pid < b->pid) ? -1 : (a->pid > b->pid ? 1 : 0); break;
    case 5: {
        network_port_fw_state fa = network_port_eval_fw_state(g_sort.fw, a->local_port, a->proto,
                                                              a->process_name, a->image_path, NULL);
        network_port_fw_state fb = network_port_eval_fw_state(g_sort.fw, b->local_port, b->proto,
                                                              b->process_name, b->image_path, NULL);
        cmp = (int)fb - (int)fa;
        break;
    }
    default: cmp = (int)a->local_port - (int)b->local_port; break;
    }
    if (cmp == 0) cmp = (int)a->local_port - (int)b->local_port;
    if (cmp == 0) cmp = (int)a->proto - (int)b->proto;
    if (cmp == 0) cmp = ia - ib;
    return g_sort.desc ? -cmp : cmp;
}

static int cmp_port_rule_idx(const void *pa, const void *pb) {
    int ia = *(const int *)pa;
    int ib = *(const int *)pb;
    const network_fw_rule *a = &g_sort.fw->items[ia];
    const network_fw_rule *b = &g_sort.fw->items[ib];
    int cmp = 0;
    switch (g_sort.col) {
    case 0: {
        uint16_t pa_num = network_port_spec_first_port(a->local_ports);
        uint16_t pb_num = network_port_spec_first_port(b->local_ports);
        cmp = (int)pa_num - (int)pb_num;
        if (cmp == 0) cmp = winkit_str_cmp_ci(a->local_ports, b->local_ports);
        break;
    }
    case 1: cmp = a->protocol - b->protocol; break;
    case 2: cmp = winkit_str_cmp_ci(a->name, b->name); break;
    case 3: cmp = (int)a->direction - (int)b->direction; break;
    case 4: cmp = (int)a->action - (int)b->action; break;
    case 5: cmp = (a->enabled == b->enabled) ? 0 : (a->enabled ? -1 : 1); break;
    default: cmp = winkit_str_cmp_ci(a->name, b->name); break;
    }
    if (cmp == 0) cmp = winkit_str_cmp_ci(a->name, b->name);
    if (cmp == 0) cmp = ia - ib;
    return g_sort.desc ? -cmp : cmp;
}

/* ---------------- Tab 0: DNS & Adapters ---------------- */

static void draw_dns_tab(network_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    size_t up_cnt = 0, down_cnt = 0;
    for (size_t i = 0; i < page->adapters.count; ++i) {
        if (page->adapters.items[i].is_up) ++up_cnt; else ++down_cnt;
    }
    const network_adapter *sel = get_selected_adapter(page);

    /* Summary badge bar */
    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
        char buf[64];
        snprintf(buf, sizeof buf, "%zu Up", up_cnt);
        cui_badge(ui, buf, .tone = up_cnt ? CUI_TONE_SUCCESS : CUI_TONE_NEUTRAL,
                  .dot = true, .size = CUI_SIZE_SM);
        if (down_cnt > 0) {
            snprintf(buf, sizeof buf, "%zu Disconnected", down_cnt);
            cui_badge(ui, buf, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
        }
        if (sel) {
            const network_dns_preset *matched =
                network_dns_match_preset(sel->dns_primary, sel->dns_secondary, sel->dhcp_enabled);
            snprintf(buf, sizeof buf, "Active DNS: %s",
                     matched ? matched->name : (sel->dns_primary[0] ? sel->dns_primary : "None"));
            cui_badge(ui, buf, .icon = CUI_ICON_GLOBE, .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
        }
        if (page->bench.has_results && page->bench.fastest_index >= 0 &&
            (size_t)page->bench.fastest_index < page->bench.count) {
            const network_dns_bench_entry *best = &page->bench.entries[page->bench.fastest_index];
            const network_dns_preset *bp = network_dns_find_preset(best->preset_id);
            snprintf(buf, sizeof buf, "Fastest: %s (%.1f ms)",
                     bp ? bp->name : best->ip, best->latency_ms);
            cui_badge(ui, buf, .icon = CUI_ICON_ZAP, .tone = CUI_TONE_SUCCESS, .size = CUI_SIZE_SM);
        }
    }

    draw_admin_notice(page, ui, chrome,
                      "Changing adapter DNS servers requires Administrator privileges. You can still inspect adapters and benchmark DNS providers.");

    if (page->status.adapters_busy && !page->status.adapters_loaded) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 10,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_spinner(ui, 24);
            cui_secondary(ui, "Enumerating Windows network adapters…");
        }
        return;
    }

    if (page->status.adapters_error[0] && page->adapters.count == 0) {
        cui_alert(ui, "Could not enumerate network adapters",
                  .description = page->status.adapters_error, .tone = CUI_TONE_DANGER);
        return;
    }

    cui_scroll(ui, .id = "net-dns-scroll", .width = CUI_FILL, .height = CUI_FILL, .gap = 14) {
        /* Section 1: Network Adapters */
        cui_column(ui, .width = CUI_FILL, .gap = 8) {
            cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
                cui_icon(ui, CUI_ICON_SERVER, 15, CUI_COLOR_ACCENT);
                cui_text(ui, "Network Adapters", .font = CUI_FONT_MEDIUM, .size = 13);
                cui_muted(ui, "Select an adapter to configure its DNS servers");
            }

            if (page->adapters.count == 0) {
                cui_empty_state(ui, "No network adapters found",
                                .icon = CUI_ICON_GLOBE,
                                .description = "No active or configured network interfaces were reported by Windows.");
            } else {
                cui_box(ui, .dir = CUI_GRID, .width = CUI_FILL,
                        .columns = narrow ? 1 : 2, .min_column_width = 340.0f, .gap = 10) {
                    for (size_t i = 0; i < page->adapters.count; ++i) {
                        const network_adapter *a = &page->adapters.items[i];
                        bool is_sel = sel && winkit_str_eq_ci(sel->id, a->id);
                        cui_push_id(ui, a->id[0] ? a->id : a->friendly_name);

                        bool card_clicked = cui_card_begin(ui, &(cui_card_opts){
                            .width = CUI_FILL,
                            .pad = 12,
                            .gap = 6,
                            .hoverable = true,
                            .selected = is_sel,
                        });
                        if (card_clicked) {
                            snprintf(page->selected_adapter_id, sizeof page->selected_adapter_id,
                                     "%s", a->id);
                        }

                        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
                            const char *aicon = (a->type == NETWORK_ADAPTER_WIFI) ? CUI_ICON_WIFI
                                              : (a->type == NETWORK_ADAPTER_VIRTUAL) ? CUI_ICON_LAYERS
                                                                                     : CUI_ICON_GLOBE;
                            cui_icon(ui, aicon, 15,
                                     a->is_up ? CUI_COLOR_ACCENT : CUI_COLOR_TEXT_MUTED);
                            cui_text(ui, a->friendly_name[0] ? a->friendly_name : "Adapter",
                                     .font = CUI_FONT_MEDIUM, .size = 13, .nowrap = true, .width = CUI_FILL);
                            cui_badge(ui, network_adapter_type_label(a->type),
                                      .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                            cui_badge(ui, a->is_up ? "Up" : "Down",
                                      .tone = a->is_up ? CUI_TONE_SUCCESS : CUI_TONE_NEUTRAL,
                                      .dot = true, .size = CUI_SIZE_SM);
                        }

                        if (a->description[0]) {
                            cui_text(ui, a->description, .size = 11,
                                     .color = CUI_COLOR_TEXT_MUTED, .nowrap = true, .width = CUI_FILL);
                        }

                        cui_separator(ui);

                        char speed_str[32];
                        network_format_link_speed(a->link_speed_bps, speed_str, sizeof speed_str);
                        draw_kv_row(ui, "IPv4 / Gateway",
                                    a->ipv4[0] ? a->ipv4 : "—", true);
                        if (a->gateway[0]) {
                            draw_kv_row(ui, "Default Gateway", a->gateway, true);
                        }
                        if (a->ipv6[0]) {
                            draw_kv_row(ui, "IPv6", a->ipv6, true);
                        }
                        draw_kv_row(ui, "DNS Servers",
                                    a->dns_all[0] ? a->dns_all : "—", true);

                        cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER, .wrap = true) {
                            cui_badge(ui, a->dhcp_enabled ? "DHCP" : "Static IP",
                                      .tone = a->dhcp_enabled ? CUI_TONE_TEAL : CUI_TONE_INFO,
                                      .size = CUI_SIZE_SM);
                            if (a->mac_address[0]) {
                                cui_text(ui, a->mac_address, .font = CUI_FONT_MONO, .size = 10.5f,
                                         .color = CUI_COLOR_TEXT_MUTED);
                            }
                            cui_spacer(ui);
                            if (a->is_up && a->link_speed_bps > 0 && a->link_speed_bps != UINT64_MAX) {
                                cui_text(ui, speed_str, .size = 11, .color = CUI_COLOR_TEXT_MUTED);
                            }
                            if (is_sel) {
                                cui_badge(ui, "Selected", .icon = CUI_ICON_CHECK,
                                          .tone = CUI_TONE_ACCENT, .size = CUI_SIZE_SM);
                            }
                        }

                        cui_card_end(ui);
                        cui_pop_id(ui);
                    }
                }
            }
        }

        /* Section 2: DNS Presets & Live Benchmark */
        cui_card(ui, .width = CUI_FILL, .pad = 14, .gap = 10) {
            cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
                cui_icon(ui, CUI_ICON_GLOBE, 15, CUI_COLOR_ACCENT);
                cui_column(ui, .width = CUI_FILL, .gap = 1) {
                    cui_text(ui, "DNS Providers & Latency Benchmark", .font = CUI_FONT_MEDIUM, .size = 13);
                    char sub[220];
                    if (sel) {
                        snprintf(sub, sizeof sub,
                                 "Target adapter: %s  •  Sends 2 UDP A-queries for example.com (1200ms timeout)",
                                 sel->friendly_name);
                    } else {
                        snprintf(sub, sizeof sub, "Select an adapter above to apply DNS presets");
                    }
                    cui_text(ui, sub, .size = 11, .color = CUI_COLOR_TEXT_MUTED, .width = CUI_FILL);
                }

                if (cui_button(ui, "Benchmark DNS", .icon = CUI_ICON_ZAP,
                               .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM,
                               .loading = page->status.bench_busy,
                               .tooltip = "Measure live UDP DNS response time to every preset")) {
                    network_service_request_benchmark_dns(page->service);
                }
                if (cui_button(ui, "Flush Cache", .icon = CUI_ICON_ROTATE_CCW,
                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                               .tooltip = "Run ipconfig /flushdns")) {
                    network_service_flush_dns(page->service);
                }
            }

            size_t preset_count = 0;
            const network_dns_preset *presets = network_dns_presets(&preset_count);
            const network_dns_preset *active_preset = sel
                ? network_dns_match_preset(sel->dns_primary, sel->dns_secondary, sel->dhcp_enabled)
                : NULL;

            const cui_table_column cols[] = {
                { "Provider",   CUI_FILL,    CUI_TEXT_LEFT,  false },
                { "Primary / Secondary", CUI_PX(210), CUI_TEXT_LEFT, false },
                { "Latency",    CUI_PX(148), CUI_TEXT_LEFT,  false },
                { "Action",     CUI_PX(106), CUI_TEXT_END,   false },
            };

            cui_table(ui, "net-dns-presets-tbl", cols, 4, .striped = true, .compact = true) {
                for (size_t i = 0; i < preset_count; ++i) {
                    const network_dns_preset *p = &presets[i];
                    const network_dns_bench_entry *b = find_bench_entry(page, p->id);
                    bool is_active = active_preset && winkit_str_eq_ci(active_preset->id, p->id);

                    cui_table_row(ui, is_active);

                    /* Col 0: Provider */
                    cui_table_cell(ui);
                    cui_column(ui, .width = CUI_FILL, .gap = 1) {
                        cui_row(ui, .gap = 6, .align = CUI_ALIGN_CENTER, .wrap = true) {
                            cui_text(ui, p->name, .font = CUI_FONT_MEDIUM, .size = 12);
                            if (is_active) {
                                cui_badge(ui, "Active", .tone = CUI_TONE_ACCENT, .size = CUI_SIZE_SM);
                            }
                            if (b && b->is_fastest) {
                                cui_badge(ui, "Fastest", .icon = CUI_ICON_ZAP,
                                          .tone = CUI_TONE_SUCCESS, .size = CUI_SIZE_SM);
                            }
                        }
                        cui_text(ui, p->tagline, .size = 11, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
                    }

                    /* Col 1: Primary / Secondary */
                    cui_table_cell(ui);
                    if (p->is_dhcp) {
                        cui_text(ui, "Automatic (DHCP)", .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED);
                    } else {
                        char ips[96];
                        snprintf(ips, sizeof ips, "%s / %s", p->primary_v4, p->secondary_v4);
                        cui_text(ui, ips, .font = CUI_FONT_MONO, .size = 11.5f, .selectable = true);
                    }

                    /* Col 2: Latency */
                    cui_table_cell(ui);
                    if (p->is_dhcp) {
                        cui_text(ui, "—", .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED);
                    } else if (page->status.bench_busy) {
                        cui_row(ui, .gap = 6, .align = CUI_ALIGN_CENTER) {
                            cui_spinner(ui, 12);
                            cui_text(ui, "Testing…", .size = 11, .color = CUI_COLOR_TEXT_MUTED);
                        }
                    } else if (b && b->tested) {
                        if (b->reachable) {
                            char lbuf[32];
                            snprintf(lbuf, sizeof lbuf, "%.1f ms", b->latency_ms);
                            cui_tone ltone = (b->latency_ms < 35.0) ? CUI_TONE_SUCCESS
                                           : (b->latency_ms < 85.0) ? CUI_TONE_INFO
                                                                    : CUI_TONE_WARNING;
                            cui_badge(ui, lbuf, .tone = ltone, .dot = true, .size = CUI_SIZE_SM);
                        } else {
                            cui_badge(ui, "Timeout", .tone = CUI_TONE_DANGER, .size = CUI_SIZE_SM);
                        }
                    } else {
                        cui_text(ui, "Not tested", .size = 11, .color = CUI_COLOR_TEXT_MUTED);
                    }

                    /* Col 3: Action */
                    cui_table_cell(ui);
                    cui_push_id(ui, p->id);
                    bool can_apply = (sel != NULL && page->status.is_admin);
                    if (cui_button(ui, "Apply", .icon = CUI_ICON_CHECK,
                                   .variant = (b && b->is_fastest) ? CUI_BUTTON_PRIMARY : CUI_BUTTON_SECONDARY,
                                   .size = CUI_SIZE_SM,
                                   .disabled = !can_apply,
                                   .tooltip = !page->status.is_admin
                                       ? "Requires Administrator privileges"
                                       : (sel ? "Apply this DNS preset to the selected adapter" : "Select an adapter first"))) {
                        network_service_apply_dns(page->service, sel->friendly_name,
                                                  p->is_dhcp, p->primary_v4, p->secondary_v4, p->name);
                    }
                    cui_pop_id(ui);
                }
            }
        }

        /* Section 3: Custom DNS */
        cui_card(ui, .width = CUI_FILL, .pad = 14, .gap = 10) {
            cui_text(ui, "Custom IPv4 DNS", .font = CUI_FONT_MEDIUM, .size = 13);
            cui_row(ui, .width = CUI_FILL, .gap = 10, .align = CUI_ALIGN_END, .wrap = true) {
                cui_box(ui, .width = CUI_FILL, .min_width = 180.0f) {
                    cui_input(ui, "net-custom-dns-pri",
                              page->custom_dns_primary, sizeof page->custom_dns_primary,
                              .label = "Primary DNS (IPv4)",
                              .placeholder = "e.g. 1.1.1.1",
                              .size = CUI_SIZE_SM, .width = CUI_FILL);
                }
                cui_box(ui, .width = CUI_FILL, .min_width = 180.0f) {
                    cui_input(ui, "net-custom-dns-sec",
                              page->custom_dns_secondary, sizeof page->custom_dns_secondary,
                              .label = "Secondary DNS (optional)",
                              .placeholder = "e.g. 1.0.0.1",
                              .size = CUI_SIZE_SM, .width = CUI_FILL);
                }
                bool can_apply = (sel != NULL && page->status.is_admin);
                if (cui_button(ui, "Apply Custom DNS", .icon = CUI_ICON_CHECK,
                               .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM,
                               .disabled = !can_apply,
                               .tooltip = !page->status.is_admin
                                   ? "Requires Administrator privileges"
                                   : "Apply custom IPv4 DNS servers to the selected adapter")) {
                    if (!network_validate_ipv4(page->custom_dns_primary)) {
                        snprintf(page->custom_dns_error, sizeof page->custom_dns_error,
                                 "Primary DNS must be a valid IPv4 address (e.g. 1.1.1.1).");
                    } else if (page->custom_dns_secondary[0] &&
                               !network_validate_ipv4(page->custom_dns_secondary)) {
                        snprintf(page->custom_dns_error, sizeof page->custom_dns_error,
                                 "Secondary DNS must be empty or a valid IPv4 address.");
                    } else {
                        page->custom_dns_error[0] = '\0';
                        network_service_apply_dns(page->service, sel->friendly_name,
                                                  false, page->custom_dns_primary,
                                                  page->custom_dns_secondary, "Custom DNS");
                    }
                }
            }
            if (page->custom_dns_error[0]) {
                cui_alert(ui, page->custom_dns_error, .tone = CUI_TONE_DANGER);
            }
        }
    }
}

/* ---------------- Tab 1: Hosts File ---------------- */

static void draw_hosts_tab(network_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    (void)narrow;
    size_t enabled_cnt = 0;
    size_t entry_cnt = network_hosts_count_entries(&page->hosts_working, &enabled_cnt);
    size_t disabled_cnt = entry_cnt - enabled_cnt;

    /* Summary bar */
    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
        char buf[64];
        snprintf(buf, sizeof buf, "%zu Active", enabled_cnt);
        cui_badge(ui, buf, .tone = CUI_TONE_SUCCESS, .dot = true, .size = CUI_SIZE_SM);
        snprintf(buf, sizeof buf, "%zu Disabled", disabled_cnt);
        cui_badge(ui, buf, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
        if (page->hosts_dirty) {
            cui_badge(ui, "Unsaved Changes", .icon = CUI_ICON_TRIANGLE_ALERT,
                      .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
        }
        if (page->status.hosts_backup_exists) {
            cui_badge(ui, "Backup Available", .icon = CUI_ICON_CHECK,
                      .tone = CUI_TONE_TEAL, .size = CUI_SIZE_SM);
        }
        cui_spacer(ui);
        if (cui_viewport_size(ui).x >= 1040.0f) {
            cui_muted(ui, "Comments, blank lines, and ordering are preserved on save");
        }
    }

    draw_admin_notice(page, ui, chrome,
                      "Saving or restoring C:\\Windows\\System32\\drivers\\etc\\hosts requires Administrator privileges.");

    /* Preset blocklists strip */
    cui_row(ui, .width = CUI_FILL, .pad_x = 12, .pad_y = 8, .gap = 10, .radius = 8,
            .bg = CUI_COLOR_SURFACE_MUTED, .border = 1, .border_color = CUI_COLOR_BORDER_SUBTLE,
            .align = CUI_ALIGN_CENTER, .wrap = true) {
        cui_icon(ui, CUI_ICON_SHIELD, 15, CUI_COLOR_ACCENT);
        cui_text(ui, "Preset Blocklists:", .font = CUI_FONT_MEDIUM, .size = 12);

        size_t pcount = 0;
        const network_hosts_preset *presets = network_hosts_presets(&pcount);
        for (size_t i = 0; i < pcount; ++i) {
            const network_hosts_preset *pr = &presets[i];
            bool has = network_hosts_has_preset(&page->hosts_working, pr->id);
            cui_push_id(ui, pr->id);
            char lbl[96];
            if (has) {
                snprintf(lbl, sizeof lbl, "Remove %s", pr->name);
                if (cui_button(ui, lbl, .icon = CUI_ICON_TRASH_2,
                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                               .tooltip = "Remove all # WinKit-Preset entries for this blocklist")) {
                    size_t removed = network_hosts_remove_preset(&page->hosts_working, pr->id);
                    if (removed > 0) {
                        page->hosts_dirty = true;
                        if (chrome) {
                            char msg[160];
                            snprintf(msg, sizeof msg,
                                     "Removed %zu preset host entries. Click Save Changes to apply.", removed);
                            app_chrome_notify(chrome, ui, msg, CUI_TONE_INFO);
                        }
                    }
                }
            } else {
                snprintf(lbl, sizeof lbl, "%s (%zu)", pr->name, pr->domain_count);
                if (cui_button(ui, lbl, .icon = CUI_ICON_PLUS,
                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                               .tooltip = pr->description)) {
                    size_t added = network_hosts_apply_preset(&page->hosts_working, pr->id);
                    if (added > 0) {
                        page->hosts_dirty = true;
                        if (chrome) {
                            char msg[160];
                            snprintf(msg, sizeof msg,
                                     "Added %zu blocklist entries. Click Save Changes to write hosts file.", added);
                            app_chrome_notify(chrome, ui, msg, CUI_TONE_INFO);
                        }
                    }
                }
            }
            cui_pop_id(ui);
        }

        cui_spacer(ui);
        if (page->hosts_dirty) {
            if (cui_button(ui, "Discard", .icon = CUI_ICON_UNDO_2,
                           .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM)) {
                network_hosts_doc_copy(&page->hosts_working, &page->hosts);
                page->hosts_dirty = false;
            }
        }
        if (page->status.hosts_backup_exists) {
            if (!page->status.is_admin) {
                cui_button(ui, "Restore Backup", .icon = CUI_ICON_ROTATE_CCW,
                           .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                           .disabled = true, .tooltip = "Requires Administrator privileges");
            } else if (cui_confirm_button(ui, "Restore Backup",
                                          .confirm_label = "Confirm Restore",
                                          .icon = CUI_ICON_ROTATE_CCW,
                                          .variant = CUI_BUTTON_SECONDARY,
                                          .size = CUI_SIZE_SM)) {
                page->hosts_dirty = false;
                network_service_restore_hosts_backup(page->service);
            }
        }
    }

    /* Filter bar */
    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
        cui_box(ui, .width = CUI_FILL, .min_width = 160.0f) {
            draw_search_input(page, ui, "net-hosts-search",
                              page->hosts_filter, sizeof page->hosts_filter,
                              "Filter by IP, hostname, or comment…");
        }
        static const char *const st_items[] = { "All", "Enabled", "Disabled", "WinKit Presets" };
        cui_segmented(ui, "net-hosts-status", st_items, 4,
                      &page->hosts_status_filter, .size = CUI_SIZE_SM);
    }

    if (page->status.hosts_busy && !page->status.hosts_loaded) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 10,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_spinner(ui, 24);
            cui_secondary(ui, "Loading Windows hosts file…");
        }
        return;
    }

    if (page->status.hosts_error[0] && page->hosts_working.count == 0) {
        cui_alert(ui, "Could not read Windows hosts file",
                  .description = page->status.hosts_error, .tone = CUI_TONE_DANGER);
        return;
    }

    if (!ensure_view_scratch(page, page->hosts_working.count)) return;
    size_t view_count = 0;
    for (size_t i = 0; i < page->hosts_working.count; ++i) {
        const network_hosts_line *ln = &page->hosts_working.lines[i];
        if (ln->kind != NETWORK_HOSTS_LINE_ENTRY) continue;
        if (page->hosts_status_filter == 1 && !ln->enabled) continue;
        if (page->hosts_status_filter == 2 && ln->enabled) continue;
        if (page->hosts_status_filter == 3 && !ln->preset_tag[0]) continue;
        if (!winkit_str_contains_ci(ln->ip, page->hosts_filter) &&
            !winkit_str_contains_ci(ln->hostname, page->hosts_filter) &&
            !winkit_str_contains_ci(ln->comment, page->hosts_filter)) {
            continue;
        }
        page->view_indices[view_count++] = (int)i;
    }

    if (view_count == 0) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            if (entry_cnt == 0) {
                if (cui_empty_state(ui, "No host entries configured",
                                    .icon = CUI_ICON_FILE_TEXT,
                                    .description = "Add a custom IP-to-hostname mapping or apply a curated blocklist above.",
                                    .action = "Add Entry")) {
                    open_add_host_dialog(page);
                }
            } else {
                cui_empty_state(ui, "No matching hosts entries",
                                .icon = CUI_ICON_FILTER,
                                .description = "Clear the search or adjust the status filter.");
            }
        }
        return;
    }

    static const cui_grid_column cols[] = {
        { "State",    98,  CUI_TEXT_LEFT, false, true,  0 },
        { "IP Address", 150, CUI_TEXT_LEFT, false, false, 0 },
        { "Hostname", 260, CUI_TEXT_LEFT, false, false, 0 },
        { "Comment",  220, CUI_TEXT_LEFT, false, false, 2 },
        { "Actions",  96,  CUI_TEXT_END,  false, true,  0 },
    };

    int delete_line_idx = -1;
    int first = 0, last = 0;
    if (cui_data_grid_begin(ui, "net-hosts-grid", cols, 5, (int)view_count, &first, &last,
                            .height = CUI_FILL, .row_height = 42, .striped = true)) {
        for (int r = first; r < last; ++r) {
            int line_idx = page->view_indices[r];
            network_hosts_line *ln = &page->hosts_working.lines[line_idx];
            cui_data_grid_row(ui, r);

            /* Col 0: Enabled toggle */
            cui_data_grid_cell(ui);
            cui_push_id_int(ui, line_idx);
            bool sw = ln->enabled;
            if (cui_switch(ui, "##host-en", &sw)) {
                network_hosts_toggle_entry(&page->hosts_working, (size_t)line_idx, sw);
                page->hosts_dirty = true;
            }
            cui_pop_id(ui);

            /* Col 1: IP */
            cui_data_grid_cell(ui);
            cui_text(ui, ln->ip, .font = CUI_FONT_MONO, .size = 11.5f,
                     .color = ln->enabled ? CUI_COLOR_FOREGROUND : CUI_COLOR_TEXT_MUTED,
                     .nowrap = true, .width = CUI_FILL);

            /* Col 2: Hostname */
            cui_data_grid_cell(ui);
            cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
                cui_text(ui, ln->hostname, .font = CUI_FONT_MONO, .size = 11.5f,
                         .color = ln->enabled ? CUI_COLOR_FOREGROUND : CUI_COLOR_TEXT_MUTED,
                         .nowrap = true, .width = CUI_FILL);
                if (ln->preset_tag[0]) {
                    cui_badge(ui, "Preset", .tone = CUI_TONE_VIOLET, .size = CUI_SIZE_SM);
                }
            }

            /* Col 3: Comment */
            cui_data_grid_cell(ui);
            cui_text(ui, ln->comment[0] ? ln->comment : "—", .size = 11.5f,
                     .color = CUI_COLOR_TEXT_MUTED, .nowrap = true, .width = CUI_FILL);

            /* Col 4: Actions */
            cui_data_grid_cell(ui);
            cui_push_id_int(ui, line_idx);
            if (cui_icon_button(ui, CUI_ICON_COPY, .size = CUI_SIZE_SM,
                                .tooltip = "Copy IP and hostname")) {
                char clip[360];
                snprintf(clip, sizeof clip, "%s %s", ln->ip, ln->hostname);
                copy_with_toast(ui, chrome, clip, "host entry");
            }
            if (cui_icon_button(ui, CUI_ICON_TRASH_2, .size = CUI_SIZE_SM,
                                .tooltip = "Remove entry (saved on Save Changes)")) {
                delete_line_idx = line_idx;
            }
            cui_pop_id(ui);
        }
        cui_data_grid_end(ui);
    }

    if (delete_line_idx >= 0) {
        network_hosts_delete_line(&page->hosts_working, (size_t)delete_line_idx);
        page->hosts_dirty = true;
    }
}

/* ---------------- Tab 2: Active Connections ---------------- */

static cui_tone tcp_state_tone(network_tcp_state st) {
    switch (st) {
    case NETWORK_TCP_STATE_ESTABLISHED: return CUI_TONE_SUCCESS;
    case NETWORK_TCP_STATE_LISTEN:      return CUI_TONE_INFO;
    case NETWORK_TCP_STATE_SYN_SENT:
    case NETWORK_TCP_STATE_SYN_RCVD:    return CUI_TONE_TEAL;
    case NETWORK_TCP_STATE_TIME_WAIT:
    case NETWORK_TCP_STATE_CLOSE_WAIT:
    case NETWORK_TCP_STATE_FIN_WAIT1:
    case NETWORK_TCP_STATE_FIN_WAIT2:   return CUI_TONE_WARNING;
    default:                            return CUI_TONE_NEUTRAL;
    }
}

static void draw_conns_tab(network_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    (void)narrow;
    /* Auto-refresh timer (every 3 seconds while Connections tab is active) */
    if (page->conns_auto_refresh && !page->screenshot_mode && page->service) {
        double now = cui_time(ui);
        if (page->conns_last_refresh <= 0.0) {
            page->conns_last_refresh = now;
        } else if (now - page->conns_last_refresh >= 3.0 && !page->status.conns_busy) {
            page->conns_last_refresh = now;
            network_service_request_scan_conns(page->service);
        }
        cui_request_wakeup(ui, 1.0f);
    }

    size_t listen_cnt = 0, estab_cnt = 0, udp_cnt = 0;
    for (size_t i = 0; i < page->conns.count; ++i) {
        const network_connection *c = &page->conns.items[i];
        if (c->proto == NETWORK_PROTO_UDP || c->proto == NETWORK_PROTO_UDP6) {
            ++udp_cnt;
        } else if (c->state == NETWORK_TCP_STATE_LISTEN) {
            ++listen_cnt;
        } else if (c->state == NETWORK_TCP_STATE_ESTABLISHED) {
            ++estab_cnt;
        }
    }

    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
        char buf[64];
        snprintf(buf, sizeof buf, "%zu Total", page->conns.count);
        cui_badge(ui, buf, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
        snprintf(buf, sizeof buf, "%zu Established", estab_cnt);
        cui_badge(ui, buf, .tone = CUI_TONE_SUCCESS, .dot = true, .size = CUI_SIZE_SM);
        snprintf(buf, sizeof buf, "%zu Listening", listen_cnt);
        cui_badge(ui, buf, .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
        snprintf(buf, sizeof buf, "%zu UDP", udp_cnt);
        cui_badge(ui, buf, .tone = CUI_TONE_VIOLET, .size = CUI_SIZE_SM);
        cui_spacer(ui);
        if (cui_switch(ui, "Auto-Refresh (3s)", &page->conns_auto_refresh)) {
            page->conns_last_refresh = cui_time(ui);
        }
    }

    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
        cui_box(ui, .width = CUI_FILL, .min_width = 160.0f) {
            draw_search_input(page, ui, "net-conns-search",
                              page->conns_filter, sizeof page->conns_filter,
                              "Filter by process, PID, IP address, port, or state…");
        }
        static const char *const modes[] = { "All", "Listening", "Established", "UDP" };
        cui_segmented(ui, "net-conns-mode", modes, 4,
                      &page->conns_mode_filter, .size = CUI_SIZE_SM);
    }

    if (page->status.conns_busy && !page->status.conns_loaded) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 10,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_spinner(ui, 24);
            cui_secondary(ui, "Inspecting active TCP/UDP sockets…");
        }
        return;
    }

    if (!ensure_view_scratch(page, page->conns.count)) return;
    size_t view_count = 0;
    for (size_t i = 0; i < page->conns.count; ++i) {
        const network_connection *c = &page->conns.items[i];
        bool is_udp = (c->proto == NETWORK_PROTO_UDP || c->proto == NETWORK_PROTO_UDP6);
        if (page->conns_mode_filter == 1 && (is_udp || c->state != NETWORK_TCP_STATE_LISTEN)) continue;
        if (page->conns_mode_filter == 2 && (is_udp || c->state != NETWORK_TCP_STATE_ESTABLISHED)) continue;
        if (page->conns_mode_filter == 3 && !is_udp) continue;

        if (page->conns_filter[0]) {
            char pid_str[24];
            snprintf(pid_str, sizeof pid_str, "%u", (unsigned)c->pid);
            if (!winkit_str_contains_ci(c->process_name, page->conns_filter) &&
                !winkit_str_contains_ci(c->image_path, page->conns_filter) &&
                !winkit_str_contains_ci(c->local_endpoint, page->conns_filter) &&
                !winkit_str_contains_ci(c->remote_endpoint, page->conns_filter) &&
                !winkit_str_contains_ci(network_proto_label(c->proto), page->conns_filter) &&
                !winkit_str_contains_ci(network_tcp_state_label(c->state), page->conns_filter) &&
                !winkit_str_contains_ci(pid_str, page->conns_filter)) {
                continue;
            }
        }
        page->view_indices[view_count++] = (int)i;
    }

    if (view_count > 1) {
        g_sort.conns = &page->conns;
        g_sort.col = page->conns_sort.column;
        g_sort.desc = page->conns_sort.descending;
        qsort(page->view_indices, view_count, sizeof(int), cmp_conn_idx);
    }

    if (view_count == 0) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_empty_state(ui, "No matching network connections",
                            .icon = CUI_ICON_ACTIVITY,
                            .description = "Clear the search filter or switch the socket state chip.");
        }
        return;
    }

    static const cui_grid_column cols[] = {
        { "Proto",          68,  CUI_TEXT_LEFT, true,  true,  0 },
        { "Local Address",  175, CUI_TEXT_LEFT, true,  false, 1 },
        { "Remote Address", 175, CUI_TEXT_LEFT, true,  false, 2 },
        { "State",          118, CUI_TEXT_LEFT, true,  false, 1 },
        { "PID",            70,  CUI_TEXT_RIGHT,true,  true,  3 },
        { "Process",        170, CUI_TEXT_LEFT, true,  false, 0 },
        { "Actions",        136, CUI_TEXT_END,  false, true,  0 },
    };

    int first = 0, last = 0;
    if (cui_data_grid_begin(ui, "net-conns-grid", cols, 7, (int)view_count, &first, &last,
                            .height = CUI_FILL, .row_height = 42, .striped = true,
                            .sort = &page->conns_sort)) {
        for (int r = first; r < last; ++r) {
            const network_connection *c = &page->conns.items[page->view_indices[r]];
            bool clicked_row = cui_data_grid_row(ui, r);
            bool row_action = false;
            bool is_udp = (c->proto == NETWORK_PROTO_UDP || c->proto == NETWORK_PROTO_UDP6);

            /* Col 0: Proto */
            cui_data_grid_cell(ui);
            cui_badge(ui, network_proto_label(c->proto),
                      .tone = is_udp ? CUI_TONE_VIOLET : CUI_TONE_TEAL,
                      .size = CUI_SIZE_SM);

            /* Col 1: Local */
            cui_data_grid_cell(ui);
            cui_text(ui, c->local_endpoint, .font = CUI_FONT_MONO, .size = 11,
                     .nowrap = true, .width = CUI_FILL);

            /* Col 2: Remote */
            cui_data_grid_cell(ui);
            cui_text(ui, c->remote_endpoint, .font = CUI_FONT_MONO, .size = 11,
                     .color = strcmp(c->remote_endpoint, "*:*") == 0
                         ? CUI_COLOR_TEXT_MUTED : CUI_COLOR_FOREGROUND,
                     .nowrap = true, .width = CUI_FILL);

            /* Col 3: State */
            cui_data_grid_cell(ui);
            if (is_udp) {
                cui_text(ui, "—", .size = 11, .color = CUI_COLOR_TEXT_MUTED);
            } else {
                cui_badge(ui, network_tcp_state_label(c->state),
                          .tone = tcp_state_tone(c->state), .size = CUI_SIZE_SM);
            }

            /* Col 4: PID */
            cui_data_grid_cell(ui);
            char pid_s[24];
            snprintf(pid_s, sizeof pid_s, "%u", (unsigned)c->pid);
            cui_text(ui, pid_s, .font = CUI_FONT_MONO, .size = 11, .tabular = true,
                     .color = CUI_COLOR_TEXT_SECONDARY);

            /* Col 5: Process */
            cui_data_grid_cell(ui);
            cui_text(ui, c->process_name[0] ? c->process_name : "Unknown",
                     .font = CUI_FONT_MEDIUM, .size = 12, .nowrap = true, .width = CUI_FILL);
            if (c->image_path[0]) {
                cui_tooltip(ui, c->image_path);
            }

            /* Col 6: Actions */
            cui_data_grid_cell(ui);
            cui_push_id(ui, c->id);
            if (cui_icon_button(ui, CUI_ICON_COPY, .size = CUI_SIZE_SM,
                                .tooltip = "Copy connection address")) {
                row_action = true;
                const char *target = strcmp(c->remote_endpoint, "*:*") != 0
                                   ? c->remote_endpoint : c->local_endpoint;
                copy_with_toast(ui, chrome, target, "address");
            }
            if (cui_icon_button(ui, CUI_ICON_FOLDER_OPEN, .size = CUI_SIZE_SM,
                                .disabled = !c->image_path[0],
                                .tooltip = c->image_path[0]
                                    ? "Reveal process executable in Explorer"
                                    : "Process image path unavailable (may require Admin)")) {
                row_action = true;
                network_service_reveal_in_explorer(c->image_path);
            }
            if (cui_icon_button(ui, CUI_ICON_SHIELD, .size = CUI_SIZE_SM,
                                .disabled = (!c->image_path[0] || !page->status.is_admin),
                                .tooltip = !page->status.is_admin
                                    ? "Requires Administrator privileges to block in Firewall"
                                    : (c->image_path[0]
                                        ? "Block app (Inbound + Outbound) in Windows Firewall"
                                        : "Process executable path unavailable"))) {
                row_action = true;
                network_service_add_fw_rule(page->service, "", c->image_path,
                                            NETWORK_FW_ACTION_BLOCK, NETWORK_FW_DIR_MODE_BOTH);
            }
            if (c->is_protected) {
                cui_icon_button(ui, CUI_ICON_LOCK, .size = CUI_SIZE_SM, .disabled = true,
                                .tooltip = "Protected Windows system process");
            } else {
                if (cui_confirm_button(ui, CUI_ICON_X,
                                       .confirm_label = "End",
                                       .variant = CUI_BUTTON_GHOST,
                                       .size = CUI_SIZE_SM)) {
                    row_action = true;
                    network_service_kill_process(page->service, c->pid, c->process_name);
                }
                cui_tooltip(ui, "End process (click twice to confirm)");
            }
            cui_pop_id(ui);

            if (clicked_row && !row_action) {
                open_inspect(page, NETWORK_INSPECT_CONN, c->id);
            }
        }
        cui_data_grid_end(ui);
    }
}

/* ---------------- Tab 3: Ports (Listening & Firewall Rules) ---------------- */

static const char *port_fw_state_label(network_port_fw_state st) {
    switch (st) {
    case NETWORK_PORT_FW_ALLOWED: return "Allowed";
    case NETWORK_PORT_FW_BLOCKED: return "Blocked";
    default:                      return "Default";
    }
}

static cui_tone port_fw_state_tone(network_port_fw_state st) {
    switch (st) {
    case NETWORK_PORT_FW_ALLOWED: return CUI_TONE_SUCCESS;
    case NETWORK_PORT_FW_BLOCKED: return CUI_TONE_DANGER;
    default:                      return CUI_TONE_NEUTRAL;
    }
}

static bool port_spec_is_single_port(const char *spec, uint16_t *port_out) {
    if (!spec || !spec[0]) return false;
    if (strchr(spec, ',') != NULL || strchr(spec, '-') != NULL) return false;
    uint16_t p = network_port_spec_first_port(spec);
    if (p == 0) return false;
    if (port_out) *port_out = p;
    return true;
}

static void draw_ports_tab(network_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    (void)narrow;
    /* Auto-refresh timer (every 3 seconds while Ports tab is active) */
    if (page->ports_auto_refresh && !page->screenshot_mode && page->service) {
        double now = cui_time(ui);
        if (page->ports_last_refresh <= 0.0) {
            page->ports_last_refresh = now;
        } else if (now - page->ports_last_refresh >= 3.0 && !page->status.conns_busy) {
            page->ports_last_refresh = now;
            network_service_request_scan_conns(page->service);
        }
        cui_request_wakeup(ui, 1.0f);
    }

    size_t listening_cnt = 0, exposed_cnt = 0, loopback_cnt = 0;
    for (size_t i = 0; i < page->conns.count; ++i) {
        const network_connection *c = &page->conns.items[i];
        if (!network_conn_is_listening_port(c)) continue;
        ++listening_cnt;
        network_port_scope sc = network_port_classify_addr(c->local_addr);
        if (sc == NETWORK_PORT_SCOPE_ALL) ++exposed_cnt;
        else if (sc == NETWORK_PORT_SCOPE_LOOPBACK) ++loopback_cnt;
    }

    size_t port_rules_cnt = 0, open_rules_cnt = 0, blocked_rules_cnt = 0;
    for (size_t i = 0; i < page->fw_rules.count; ++i) {
        const network_fw_rule *r = &page->fw_rules.items[i];
        if (!network_fw_is_port_rule(r)) continue;
        ++port_rules_cnt;
        if (r->enabled) {
            if (r->action == NETWORK_FW_ACTION_BLOCK) ++blocked_rules_cnt;
            else ++open_rules_cnt;
        }
    }

    /* View switcher + summary badges + auto-refresh */
    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
        char v0[48], v1[48];
        snprintf(v0, sizeof v0, "Listening Ports (%zu)", listening_cnt);
        snprintf(v1, sizeof v1, "Firewall Port Rules (%zu)", port_rules_cnt);
        const char *view_items[] = { v0, v1 };
        cui_segmented(ui, "net-ports-view", view_items, 2,
                      &page->ports_view_mode, .size = CUI_SIZE_SM);

        char buf[64];
        if (exposed_cnt > 0) {
            snprintf(buf, sizeof buf, "%zu Exposed", exposed_cnt);
            cui_badge(ui, buf, .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
        }
        snprintf(buf, sizeof buf, "%zu Localhost", loopback_cnt);
        cui_badge(ui, buf, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
        snprintf(buf, sizeof buf, "%zu Allowed Rules", open_rules_cnt);
        cui_badge(ui, buf, .icon = CUI_ICON_UNLOCK, .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
        if (blocked_rules_cnt > 0) {
            snprintf(buf, sizeof buf, "%zu Blocked", blocked_rules_cnt);
            cui_badge(ui, buf, .icon = CUI_ICON_LOCK, .tone = CUI_TONE_DANGER, .size = CUI_SIZE_SM);
        }
        cui_spacer(ui);
        if (cui_switch(ui, "Auto-Refresh (3s)", &page->ports_auto_refresh)) {
            page->ports_last_refresh = cui_time(ui);
        }
    }

    draw_admin_notice(page, ui, chrome,
                      "Allowing or blocking ports in Windows Firewall requires Administrator privileges. You can still inspect listening ports and existing firewall port rules.");

    /* Search & filter bar */
    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
        cui_box(ui, .width = CUI_FILL, .min_width = 160.0f) {
            draw_search_input(page, ui, "net-ports-search",
                              page->ports_filter, sizeof page->ports_filter,
                              page->ports_view_mode == 0
                                  ? "Filter by port, service (HTTP, SSH, RDP), process, PID, or address…"
                                  : "Filter port rules by port, rule name, protocol, or app…");
        }

        if (page->ports_view_mode == 0) {
            static const char *const lmodes[] = { "All", "TCP", "UDP", "Exposed", "Localhost" };
            cui_segmented(ui, "net-ports-lfilter", lmodes, 5,
                          &page->ports_listen_filter, .size = CUI_SIZE_SM);
        } else {
            static const char *const rmodes[] = { "All", "Allowed", "Blocked", "Inbound", "Outbound", "WinKit" };
            cui_segmented(ui, "net-ports-rfilter", rmodes, 6,
                          &page->ports_rule_filter, .size = CUI_SIZE_SM);
        }
    }

    if (page->ports_view_mode == 0) {
        /* ---------- Sub-view 0: Open / Listening Local Ports ---------- */
        if (page->status.conns_busy && !page->status.conns_loaded) {
            cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 10,
                       .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
                cui_spinner(ui, 24);
                cui_secondary(ui, "Scanning open listening TCP/UDP ports…");
            }
            return;
        }

        if (!ensure_view_scratch(page, page->conns.count)) return;
        size_t view_count = 0;
        for (size_t i = 0; i < page->conns.count; ++i) {
            const network_connection *c = &page->conns.items[i];
            if (!network_conn_is_listening_port(c)) continue;

            bool is_udp = (c->proto == NETWORK_PROTO_UDP || c->proto == NETWORK_PROTO_UDP6);
            network_port_scope sc = network_port_classify_addr(c->local_addr);
            if (page->ports_listen_filter == 1 && is_udp) continue;
            if (page->ports_listen_filter == 2 && !is_udp) continue;
            if (page->ports_listen_filter == 3 && sc != NETWORK_PORT_SCOPE_ALL) continue;
            if (page->ports_listen_filter == 4 && sc != NETWORK_PORT_SCOPE_LOOPBACK) continue;

            if (page->ports_filter[0]) {
                char port_s[16], pid_s[24];
                snprintf(port_s, sizeof port_s, "%u", (unsigned)c->local_port);
                snprintf(pid_s, sizeof pid_s, "%u", (unsigned)c->pid);
                const char *svc_name = network_port_service_name(c->local_port, is_udp);
                network_port_fw_state fw_st = network_port_eval_fw_state(
                    &page->fw_rules, c->local_port, c->proto, c->process_name, c->image_path, NULL);

                if (!winkit_str_contains_ci(port_s, page->ports_filter) &&
                    !winkit_str_contains_ci(svc_name, page->ports_filter) &&
                    !winkit_str_contains_ci(c->process_name, page->ports_filter) &&
                    !winkit_str_contains_ci(c->image_path, page->ports_filter) &&
                    !winkit_str_contains_ci(c->local_endpoint, page->ports_filter) &&
                    !winkit_str_contains_ci(network_proto_label(c->proto), page->ports_filter) &&
                    !winkit_str_contains_ci(network_port_scope_label(sc), page->ports_filter) &&
                    !winkit_str_contains_ci(port_fw_state_label(fw_st), page->ports_filter) &&
                    !winkit_str_contains_ci(pid_s, page->ports_filter)) {
                    continue;
                }
            }
            page->view_indices[view_count++] = (int)i;
        }

        if (view_count > 1) {
            g_sort.conns = &page->conns;
            g_sort.fw = &page->fw_rules;
            g_sort.col = page->ports_listen_sort.column;
            g_sort.desc = page->ports_listen_sort.descending;
            qsort(page->view_indices, view_count, sizeof(int), cmp_port_listen_idx);
        }

        if (view_count == 0) {
            cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                       .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
                if (cui_empty_state(ui, "No matching listening ports",
                                    .icon = CUI_ICON_RADIO,
                                    .description = "Clear the search filter or add a firewall port rule manually.",
                                    .action = "Allow Port")) {
                    open_port_rule_dialog(page, NULL, 0, false);
                }
            }
            return;
        }

        static const cui_grid_column cols[] = {
            { "Port",         124, CUI_TEXT_LEFT,  true,  true,  0 },
            { "Proto",        76,  CUI_TEXT_LEFT,  true,  true,  0 },
            { "Bind Address", 158, CUI_TEXT_LEFT,  true,  false, 2 },
            { "Process",      140, CUI_TEXT_LEFT,  true,  false, 0 },
            { "PID",          64,  CUI_TEXT_RIGHT, true,  true,  3 },
            { "Firewall",     96,  CUI_TEXT_LEFT,  true,  true,  1 },
            { "Actions",      144, CUI_TEXT_END,   false, true,  0 },
        };

        int first = 0, last = 0;
        if (cui_data_grid_begin(ui, "net-ports-listen-grid", cols, 7, (int)view_count, &first, &last,
                                .height = CUI_FILL, .row_height = 44, .striped = true,
                                .sort = &page->ports_listen_sort)) {
            for (int r = first; r < last; ++r) {
                const network_connection *c = &page->conns.items[page->view_indices[r]];
                bool clicked_row = cui_data_grid_row(ui, r);
                bool row_action = false;
                bool is_udp = (c->proto == NETWORK_PROTO_UDP || c->proto == NETWORK_PROTO_UDP6);
                const char *svc_name = network_port_service_name(c->local_port, is_udp);
                network_port_scope sc = network_port_classify_addr(c->local_addr);
                size_t fw_matches = 0;
                network_port_fw_state fw_st = network_port_eval_fw_state(
                    &page->fw_rules, c->local_port, c->proto, c->process_name, c->image_path, &fw_matches);

                /* Col 0: Port + Service */
                cui_data_grid_cell(ui);
                char pbuf[16];
                snprintf(pbuf, sizeof pbuf, "%u", (unsigned)c->local_port);
                cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
                    cui_text(ui, pbuf, .font = CUI_FONT_MONO, .size = 12, .tabular = true);
                    if (svc_name[0]) {
                        cui_text(ui, svc_name, .size = 11, .color = CUI_COLOR_TEXT_MUTED,
                                 .nowrap = true, .width = CUI_FILL);
                    }
                }

                /* Col 1: Proto */
                cui_data_grid_cell(ui);
                cui_badge(ui, network_proto_label(c->proto),
                          .tone = is_udp ? CUI_TONE_VIOLET : CUI_TONE_TEAL,
                          .size = CUI_SIZE_SM);

                /* Col 2: Bind Address + Scope */
                cui_data_grid_cell(ui);
                cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
                    cui_text(ui, c->local_addr, .font = CUI_FONT_MONO, .size = 11,
                             .nowrap = true, .width = CUI_FILL);
                    const char *sc_short = (sc == NETWORK_PORT_SCOPE_ALL) ? "All"
                                         : (sc == NETWORK_PORT_SCOPE_LOOPBACK) ? "Local" : "LAN";
                    cui_tone sc_tone = (sc == NETWORK_PORT_SCOPE_ALL) ? CUI_TONE_WARNING
                                     : (sc == NETWORK_PORT_SCOPE_LOOPBACK) ? CUI_TONE_NEUTRAL : CUI_TONE_INFO;
                    cui_badge(ui, sc_short, .tone = sc_tone, .size = CUI_SIZE_SM);
                }

                /* Col 3: Process */
                cui_data_grid_cell(ui);
                cui_text(ui, c->process_name[0] ? c->process_name : "Unknown",
                         .font = CUI_FONT_MEDIUM, .size = 12, .nowrap = true, .width = CUI_FILL);
                if (c->image_path[0]) {
                    cui_tooltip(ui, c->image_path);
                }

                /* Col 4: PID */
                cui_data_grid_cell(ui);
                char pid_s[24];
                snprintf(pid_s, sizeof pid_s, "%u", (unsigned)c->pid);
                cui_text(ui, pid_s, .font = CUI_FONT_MONO, .size = 11, .tabular = true,
                         .color = CUI_COLOR_TEXT_SECONDARY);

                /* Col 5: Firewall status */
                cui_data_grid_cell(ui);
                cui_badge(ui, port_fw_state_label(fw_st),
                          .tone = port_fw_state_tone(fw_st),
                          .dot = (fw_st != NETWORK_PORT_FW_NONE),
                          .size = CUI_SIZE_SM);
                if (fw_matches > 0) {
                    char tip[96];
                    snprintf(tip, sizeof tip, "%zu matching inbound firewall port rule%s (click row to inspect)",
                             fw_matches, fw_matches == 1 ? "" : "s");
                    cui_tooltip(ui, tip);
                } else {
                    cui_tooltip(ui, "No explicit inbound port rule (uses Windows Firewall default / app rules)");
                }

                /* Col 6: Actions */
                cui_data_grid_cell(ui);
                cui_push_id(ui, c->id);
                network_port_proto_mode pm = is_udp ? NETWORK_PORT_PROTO_UDP : NETWORK_PORT_PROTO_TCP;
                if (cui_icon_button(ui, CUI_ICON_UNLOCK, .size = CUI_SIZE_SM,
                                    .disabled = (!page->status.is_admin || fw_st == NETWORK_PORT_FW_ALLOWED),
                                    .tooltip = !page->status.is_admin
                                        ? "Requires Administrator privileges to allow port in Firewall"
                                        : (fw_st == NETWORK_PORT_FW_ALLOWED
                                            ? "Port is already allowed by an inbound firewall rule"
                                            : "Allow port in Windows Firewall (Inbound Allow)"))) {
                    row_action = true;
                    network_service_add_port_rule(page->service, "", pbuf, pm,
                                                  NETWORK_FW_ACTION_ALLOW, NETWORK_FW_DIR_MODE_IN,
                                                  NETWORK_FW_PROFILE_ALL);
                }
                if (cui_icon_button(ui, CUI_ICON_LOCK, .size = CUI_SIZE_SM,
                                    .disabled = (!page->status.is_admin || fw_st == NETWORK_PORT_FW_BLOCKED),
                                    .tooltip = !page->status.is_admin
                                        ? "Requires Administrator privileges to block port in Firewall"
                                        : (fw_st == NETWORK_PORT_FW_BLOCKED
                                            ? "Port is already blocked by an inbound firewall rule"
                                            : "Block port in Windows Firewall (Inbound Block)"))) {
                    row_action = true;
                    network_service_add_port_rule(page->service, "", pbuf, pm,
                                                  NETWORK_FW_ACTION_BLOCK, NETWORK_FW_DIR_MODE_IN,
                                                  NETWORK_FW_PROFILE_ALL);
                }
                if (cui_icon_button(ui, CUI_ICON_COPY, .size = CUI_SIZE_SM,
                                    .tooltip = "Copy listening endpoint")) {
                    row_action = true;
                    copy_with_toast(ui, chrome, c->local_endpoint, "listening endpoint");
                }
                if (c->is_protected) {
                    cui_icon_button(ui, CUI_ICON_SHIELD, .size = CUI_SIZE_SM, .disabled = true,
                                    .tooltip = "Protected Windows system process");
                } else {
                    if (cui_confirm_button(ui, CUI_ICON_X,
                                           .confirm_label = "End",
                                           .variant = CUI_BUTTON_GHOST,
                                           .size = CUI_SIZE_SM)) {
                        row_action = true;
                        network_service_kill_process(page->service, c->pid, c->process_name);
                    }
                    cui_tooltip(ui, "End process to release port (click twice to confirm)");
                }
                cui_pop_id(ui);

                if (clicked_row && !row_action) {
                    open_inspect(page, NETWORK_INSPECT_PORT, c->id);
                }
            }
            cui_data_grid_end(ui);
        }
    } else {
        /* ---------- Sub-view 1: Windows Firewall Port Rules ---------- */
        if (page->status.fw_error[0] && !page->fw_status.com_available && page->status.fw_loaded) {
            cui_alert(ui, "Windows Firewall COM Interface Unavailable",
                      .description = page->status.fw_error, .tone = CUI_TONE_WARNING);
            return;
        }

        if (page->status.fw_busy && !page->status.fw_loaded) {
            cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 10,
                       .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
                cui_spinner(ui, 24);
                cui_secondary(ui, "Reading Windows Firewall port rules…");
            }
            return;
        }

        if (!ensure_view_scratch(page, page->fw_rules.count)) return;
        size_t view_count = 0;
        for (size_t i = 0; i < page->fw_rules.count; ++i) {
            const network_fw_rule *r = &page->fw_rules.items[i];
            if (!network_fw_is_port_rule(r)) continue;

            if (page->ports_rule_filter == 1 && r->action != NETWORK_FW_ACTION_ALLOW) continue;
            if (page->ports_rule_filter == 2 && r->action != NETWORK_FW_ACTION_BLOCK) continue;
            if (page->ports_rule_filter == 3 && r->direction != NETWORK_FW_DIR_IN) continue;
            if (page->ports_rule_filter == 4 && r->direction != NETWORK_FW_DIR_OUT) continue;
            if (page->ports_rule_filter == 5 && !r->is_winkit_rule) continue;

            if (page->ports_filter[0]) {
                uint16_t sp = 0;
                const char *svc_name = port_spec_is_single_port(r->local_ports, &sp)
                    ? network_port_service_name(sp, r->protocol == 17) : "";
                if (!winkit_str_contains_ci(r->local_ports, page->ports_filter) &&
                    !winkit_str_contains_ci(svc_name, page->ports_filter) &&
                    !winkit_str_contains_ci(r->name, page->ports_filter) &&
                    !winkit_str_contains_ci(r->app_path, page->ports_filter) &&
                    !winkit_str_contains_ci(r->grouping, page->ports_filter) &&
                    !winkit_str_contains_ci(network_fw_protocol_label(r->protocol), page->ports_filter)) {
                    continue;
                }
            }
            page->view_indices[view_count++] = (int)i;
        }

        if (view_count > 1) {
            g_sort.fw = &page->fw_rules;
            g_sort.col = page->ports_rules_sort.column;
            g_sort.desc = page->ports_rules_sort.descending;
            qsort(page->view_indices, view_count, sizeof(int), cmp_port_rule_idx);
        }

        if (view_count == 0) {
            cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                       .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
                if (page->ports_rule_filter == 5) {
                    if (cui_empty_state(ui, "No WinKit port rules yet",
                                        .icon = CUI_ICON_RADIO,
                                        .description = "Allow or block a TCP/UDP port to create tracked [WinKit] firewall port rules.",
                                        .action = "Allow Port")) {
                        open_port_rule_dialog(page, NULL, 0, false);
                    }
                } else {
                    if (cui_empty_state(ui, "No matching firewall port rules",
                                        .icon = CUI_ICON_FILTER,
                                        .description = "Clear the search filter or create a new firewall port rule.",
                                        .action = "Allow Port")) {
                        open_port_rule_dialog(page, NULL, 0, false);
                    }
                }
            }
            return;
        }

        static const cui_grid_column cols[] = {
            { "Port(s)",   120, CUI_TEXT_LEFT, true,  true,  0 },
            { "Proto",     76,  CUI_TEXT_LEFT, true,  true,  0 },
            { "Rule Name", 190, CUI_TEXT_LEFT, true,  false, 0 },
            { "Direction", 98,  CUI_TEXT_LEFT, true,  true,  2 },
            { "Access",    92,  CUI_TEXT_LEFT, true,  true,  1 },
            { "Enabled",   76,  CUI_TEXT_LEFT, true,  true,  0 },
            { "Actions",   124, CUI_TEXT_END,  false, true,  0 },
        };

        int first = 0, last = 0;
        if (cui_data_grid_begin(ui, "net-ports-rules-grid", cols, 7, (int)view_count, &first, &last,
                                .height = CUI_FILL, .row_height = 44, .striped = true,
                                .sort = &page->ports_rules_sort)) {
            for (int row = first; row < last; ++row) {
                const network_fw_rule *r = &page->fw_rules.items[page->view_indices[row]];
                bool clicked_row = cui_data_grid_row(ui, row);
                bool row_action = false;
                uint16_t sp = 0;
                const char *svc_name = port_spec_is_single_port(r->local_ports, &sp)
                    ? network_port_service_name(sp, r->protocol == 17) : "";

                /* Col 0: Port(s) */
                cui_data_grid_cell(ui);
                cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
                    cui_text(ui, r->local_ports, .font = CUI_FONT_MONO, .size = 12,
                             .nowrap = true);
                    if (svc_name[0]) {
                        cui_text(ui, svc_name, .size = 11, .color = CUI_COLOR_TEXT_MUTED,
                                 .nowrap = true, .width = CUI_FILL);
                    }
                }

                /* Col 1: Proto */
                cui_data_grid_cell(ui);
                cui_badge(ui, network_fw_protocol_label(r->protocol),
                          .tone = (r->protocol == 17) ? CUI_TONE_VIOLET
                                : (r->protocol == 6) ? CUI_TONE_TEAL : CUI_TONE_NEUTRAL,
                          .size = CUI_SIZE_SM);

                /* Col 2: Rule Name */
                cui_data_grid_cell(ui);
                cui_column(ui, .width = CUI_FILL, .gap = 1) {
                    cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
                        if (r->is_winkit_rule) {
                            cui_badge(ui, "WinKit", .tone = CUI_TONE_ACCENT, .size = CUI_SIZE_SM);
                        }
                        cui_text(ui, r->name[0] ? r->name : "(Unnamed Rule)",
                                 .font = CUI_FONT_MEDIUM, .size = 12, .nowrap = true, .width = CUI_FILL);
                    }
                    const char *sub = r->app_path[0] ? path_basename(r->app_path)
                                    : (r->grouping[0] ? r->grouping : "Any Program");
                    cui_text(ui, sub, .size = 11, .color = CUI_COLOR_TEXT_MUTED,
                             .nowrap = true, .width = CUI_FILL);
                }

                /* Col 3: Direction */
                cui_data_grid_cell(ui);
                bool is_out = (r->direction == NETWORK_FW_DIR_OUT);
                cui_badge(ui, network_fw_direction_label(r->direction),
                          .icon = is_out ? CUI_ICON_ARROW_UP : CUI_ICON_ARROW_DOWN,
                          .tone = is_out ? CUI_TONE_INFO : CUI_TONE_VIOLET,
                          .size = CUI_SIZE_SM);

                /* Col 4: Access (Allowed / Blocked) */
                cui_data_grid_cell(ui);
                bool is_block = (r->action == NETWORK_FW_ACTION_BLOCK);
                cui_badge(ui, is_block ? "Blocked" : "Allowed",
                          .icon = is_block ? CUI_ICON_LOCK : CUI_ICON_UNLOCK,
                          .tone = is_block ? CUI_TONE_DANGER : CUI_TONE_SUCCESS,
                          .size = CUI_SIZE_SM);

                /* Col 5: Enabled toggle */
                cui_data_grid_cell(ui);
                cui_push_id(ui, r->id);
                bool sw = r->enabled;
                if (cui_switch(ui, "##port-fw-en", &sw, .disabled = !page->status.is_admin)) {
                    row_action = true;
                    const char *key_name = r->raw_name[0] ? r->raw_name : r->name;
                    network_service_toggle_port_rule(page->service, key_name, r->name,
                                                     r->direction, r->protocol,
                                                     r->local_ports, r->app_path, sw);
                }
                if (!page->status.is_admin) {
                    cui_tooltip(ui, "Requires Administrator privileges");
                }
                cui_pop_id(ui);

                /* Col 6: Actions */
                cui_data_grid_cell(ui);
                cui_push_id(ui, r->id);
                bool can_manage = page->status.is_admin && (r->is_winkit_rule || !r->grouping[0]);
                const char *key_name = r->raw_name[0] ? r->raw_name : r->name;
                if (cui_icon_button(ui, is_block ? CUI_ICON_UNLOCK : CUI_ICON_LOCK,
                                    .size = CUI_SIZE_SM,
                                    .disabled = !can_manage,
                                    .tooltip = !page->status.is_admin
                                        ? "Requires Administrator privileges"
                                        : (!can_manage
                                            ? "Built-in grouped Windows rule (use Enabled switch to toggle)"
                                            : (is_block ? "Switch rule to Allow (open port)"
                                                        : "Switch rule to Block (close port)")))) {
                    row_action = true;
                    network_service_set_fw_rule_action(page->service, key_name, r->name,
                                                       r->direction, r->protocol,
                                                       r->local_ports, r->app_path,
                                                       is_block ? NETWORK_FW_ACTION_ALLOW
                                                                : NETWORK_FW_ACTION_BLOCK);
                }
                if (cui_icon_button(ui, CUI_ICON_INFO, .size = CUI_SIZE_SM,
                                    .tooltip = "Inspect rule details")) {
                    row_action = true;
                    open_inspect(page, NETWORK_INSPECT_FW_RULE, r->id);
                }
                if (!can_manage) {
                    cui_icon_button(ui, CUI_ICON_TRASH_2, .size = CUI_SIZE_SM, .disabled = true,
                                    .tooltip = !page->status.is_admin
                                        ? "Requires Administrator privileges"
                                        : "Built-in grouped Windows rule (disable instead of deleting)");
                } else {
                    if (cui_confirm_button(ui, CUI_ICON_TRASH_2,
                                           .confirm_label = "Delete",
                                           .variant = CUI_BUTTON_GHOST,
                                           .size = CUI_SIZE_SM)) {
                        row_action = true;
                        network_service_delete_fw_rule(page->service, key_name);
                    }
                    cui_tooltip(ui, "Delete custom port rule");
                }
                cui_pop_id(ui);

                if (clicked_row && !row_action) {
                    open_inspect(page, NETWORK_INSPECT_FW_RULE, r->id);
                }
            }
            cui_data_grid_end(ui);
        }
    }
}

/* ---------------- Tab 3: Saved Wi-Fi ---------------- */

static void draw_wifi_tab(network_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    (void)narrow;
    if (page->status.wifi_busy && !page->status.wifi_loaded) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 10,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_spinner(ui, 24);
            cui_secondary(ui, "Querying saved Wi-Fi profiles…");
        }
        return;
    }

    if (!page->status.wifi_available) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            const char *desc = page->status.wifi_info[0]
                ? page->status.wifi_info
                : (page->status.wifi_error[0]
                    ? page->status.wifi_error
                    : "No wireless LAN adapters or WLAN AutoConfig service detected on this PC.");
            if (cui_empty_state(ui, "Wi-Fi Profiles Unavailable",
                                .icon = CUI_ICON_WIFI,
                                .description = desc,
                                .action = "Retry Scan")) {
                network_service_request_scan_wifi(page->service);
            }
        }
        return;
    }

    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
        char buf[64];
        snprintf(buf, sizeof buf, "%zu Saved Profile%s", page->wifi.count,
                 page->wifi.count == 1 ? "" : "s");
        cui_badge(ui, buf, .icon = CUI_ICON_WIFI, .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
        snprintf(buf, sizeof buf, "%zu Adapter%s", page->status.wifi_interface_count,
                 page->status.wifi_interface_count == 1 ? "" : "s");
        cui_badge(ui, buf, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
        cui_spacer(ui);
        if (cui_viewport_size(ui).x >= 1040.0f) {
            cui_muted(ui, "Passwords stay hidden until you click Reveal (may require Admin)");
        }
    }

    cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
        cui_box(ui, .width = CUI_FILL, .min_width = 160.0f) {
            draw_search_input(page, ui, "net-wifi-search",
                              page->wifi_filter, sizeof page->wifi_filter,
                              "Filter saved Wi-Fi SSIDs, security, or interface…");
        }
    }

    if (!ensure_view_scratch(page, page->wifi.count)) return;
    size_t view_count = 0;
    for (size_t i = 0; i < page->wifi.count; ++i) {
        const network_wifi_profile *w = &page->wifi.items[i];
        if (!winkit_str_contains_ci(w->ssid, page->wifi_filter) &&
            !winkit_str_contains_ci(w->profile_name, page->wifi_filter) &&
            !winkit_str_contains_ci(w->auth, page->wifi_filter) &&
            !winkit_str_contains_ci(network_wifi_auth_label(w->auth), page->wifi_filter) &&
            !winkit_str_contains_ci(w->interface_desc, page->wifi_filter)) {
            continue;
        }
        page->view_indices[view_count++] = (int)i;
    }

    if (view_count > 1) {
        g_sort.wifi = &page->wifi;
        g_sort.col = page->wifi_sort.column;
        g_sort.desc = page->wifi_sort.descending;
        qsort(page->view_indices, view_count, sizeof(int), cmp_wifi_idx);
    }

    if (view_count == 0) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_empty_state(ui, page->wifi.count == 0 ? "No saved Wi-Fi networks" : "No matching Wi-Fi profiles",
                            .icon = CUI_ICON_WIFI,
                            .description = page->wifi.count == 0
                                ? "Connect to a wireless network in Windows Settings to see saved profiles here."
                                : "Clear the search filter to see all saved Wi-Fi networks.");
        }
        return;
    }

    static const cui_grid_column cols[] = {
        { "Network (SSID)", 220, CUI_TEXT_LEFT, true,  false, 0 },
        { "Security",       175, CUI_TEXT_LEFT, true,  false, 1 },
        { "Connect",        96,  CUI_TEXT_LEFT, true,  true,  2 },
        { "Password",       185, CUI_TEXT_LEFT, false, false, 1 },
        { "Actions",        156, CUI_TEXT_END,  false, true,  0 },
    };

    int first = 0, last = 0;
    if (cui_data_grid_begin(ui, "net-wifi-grid", cols, 5, (int)view_count, &first, &last,
                            .height = CUI_FILL, .row_height = 46, .striped = true,
                            .sort = &page->wifi_sort)) {
        for (int r = first; r < last; ++r) {
            network_wifi_profile *w = &page->wifi.items[page->view_indices[r]];
            bool clicked_row = cui_data_grid_row(ui, r);
            bool row_action = false;

            /* Col 0: SSID */
            cui_data_grid_cell(ui);
            cui_icon(ui, CUI_ICON_WIFI, 15, CUI_COLOR_ACCENT);
            cui_column(ui, .width = CUI_FILL, .gap = 1) {
                cui_text(ui, w->ssid[0] ? w->ssid : w->profile_name,
                         .font = CUI_FONT_MEDIUM, .size = 12, .nowrap = true, .width = CUI_FILL);
                cui_text(ui, w->interface_desc, .size = 11, .color = CUI_COLOR_TEXT_MUTED,
                         .nowrap = true, .width = CUI_FILL);
            }

            /* Col 1: Security */
            cui_data_grid_cell(ui);
            char sec[96];
            if (w->cipher[0] && !winkit_str_eq_ci(w->cipher, "none")) {
                snprintf(sec, sizeof sec, "%s • %s", network_wifi_auth_label(w->auth), w->cipher);
            } else {
                snprintf(sec, sizeof sec, "%s", network_wifi_auth_label(w->auth));
            }
            bool is_open = winkit_str_eq_ci(w->auth, "open");
            cui_badge(ui, sec, .icon = is_open ? CUI_ICON_UNLOCK : CUI_ICON_LOCK,
                      .tone = is_open ? CUI_TONE_WARNING : CUI_TONE_TEAL, .size = CUI_SIZE_SM);

            /* Col 2: Mode */
            cui_data_grid_cell(ui);
            bool is_auto = winkit_str_eq_ci(w->connection_mode, "auto");
            cui_badge(ui, is_auto ? "Auto" : "Manual",
                      .tone = is_auto ? CUI_TONE_SUCCESS : CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);

            /* Col 3: Password */
            cui_data_grid_cell(ui);
            if (!w->has_password) {
                cui_text(ui, "None (Open)", .size = 11, .color = CUI_COLOR_TEXT_MUTED);
            } else if (w->password_revealed && w->key_material[0]) {
                cui_text(ui, w->key_material, .font = CUI_FONT_MONO, .size = 11.5f,
                         .selectable = true, .nowrap = true, .width = CUI_FILL);
            } else {
                cui_text(ui, "••••••••••••", .font = CUI_FONT_MONO, .size = 11.5f,
                         .color = CUI_COLOR_TEXT_MUTED);
            }

            /* Col 4: Actions */
            cui_data_grid_cell(ui);
            cui_push_id(ui, w->id);
            if (w->has_password) {
                if (w->password_revealed) {
                    if (cui_icon_button(ui, CUI_ICON_EYE_OFF, .size = CUI_SIZE_SM,
                                        .tooltip = "Hide password")) {
                        row_action = true;
                        w->password_revealed = false;
                        memset(w->key_material, 0, sizeof w->key_material);
                        network_service_hide_wifi_password(page->service, w->interface_guid, w->profile_name);
                    }
                    if (cui_icon_button(ui, CUI_ICON_COPY, .size = CUI_SIZE_SM,
                                        .tooltip = "Copy Wi-Fi password")) {
                        row_action = true;
                        copy_with_toast(ui, chrome, w->key_material, "Wi-Fi password");
                    }
                } else {
                    if (cui_icon_button(ui, CUI_ICON_EYE, .size = CUI_SIZE_SM,
                                        .tooltip = "Reveal plaintext Wi-Fi password")) {
                        row_action = true;
                        network_service_reveal_wifi_password(page->service, w->interface_guid, w->profile_name);
                    }
                }
            }
            if (cui_icon_button(ui, CUI_ICON_DOWNLOAD, .size = CUI_SIZE_SM,
                                .tooltip = "Export profile XML")) {
                row_action = true;
                export_wifi_xml(w, ui, chrome);
            }
            if (cui_confirm_button(ui, CUI_ICON_TRASH_2,
                                   .confirm_label = "Forget",
                                   .variant = CUI_BUTTON_GHOST,
                                   .size = CUI_SIZE_SM)) {
                row_action = true;
                network_service_forget_wifi(page->service, w->interface_guid, w->profile_name);
            }
            cui_tooltip(ui, "Forget saved Wi-Fi network");
            cui_pop_id(ui);

            if (clicked_row && !row_action) {
                open_inspect(page, NETWORK_INSPECT_WIFI, w->id);
            }
        }
        cui_data_grid_end(ui);
    }
}

/* ---------------- Tab 4: App Firewall ---------------- */

static void draw_fw_profile_badge(cui_ctx *ui, const char *label, bool enabled, bool active) {
    char txt[48];
    snprintf(txt, sizeof txt, "%s: %s%s", label, enabled ? "On" : "Off", active ? " (Active)" : "");
    cui_badge(ui, txt,
              .tone = enabled ? CUI_TONE_SUCCESS : CUI_TONE_DANGER,
              .dot = true, .size = CUI_SIZE_SM);
}

static void draw_firewall_tab(network_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    (void)narrow;

    /* Firewall profile status bar */
    cui_row(ui, .width = CUI_FILL, .pad_x = 12, .pad_y = 8, .gap = 10, .radius = 8,
            .bg = CUI_COLOR_SURFACE_MUTED, .border = 1, .border_color = CUI_COLOR_BORDER_SUBTLE,
            .align = CUI_ALIGN_CENTER, .wrap = true) {
        cui_icon(ui, CUI_ICON_SHIELD, 15, CUI_COLOR_ACCENT);
        cui_text(ui, "Windows Firewall Profiles", .font = CUI_FONT_MEDIUM, .size = 12);
        if (page->fw_status.com_available) {
            draw_fw_profile_badge(ui, "Domain", page->fw_status.domain_enabled,
                                  (page->fw_status.current_profiles & NETWORK_FW_PROFILE_DOMAIN) != 0);
            draw_fw_profile_badge(ui, "Private", page->fw_status.private_enabled,
                                  (page->fw_status.current_profiles & NETWORK_FW_PROFILE_PRIVATE) != 0);
            draw_fw_profile_badge(ui, "Public", page->fw_status.public_enabled,
                                  (page->fw_status.current_profiles & NETWORK_FW_PROFILE_PUBLIC) != 0);
        } else if (page->status.fw_loaded) {
            cui_badge(ui, "COM Policy Unavailable", .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
        }
        cui_spacer(ui);
        size_t wk_cnt = 0, blk_cnt = 0;
        for (size_t i = 0; i < page->fw_rules.count; ++i) {
            if (page->fw_rules.items[i].is_winkit_rule) ++wk_cnt;
            if (page->fw_rules.items[i].action == NETWORK_FW_ACTION_BLOCK) ++blk_cnt;
        }
        char sbuf[48];
        snprintf(sbuf, sizeof sbuf, "%zu Blocked", blk_cnt);
        cui_badge(ui, sbuf, .tone = blk_cnt ? CUI_TONE_DANGER : CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
        if (wk_cnt > 0) {
            snprintf(sbuf, sizeof sbuf, "%zu WinKit", wk_cnt);
            cui_badge(ui, sbuf, .tone = CUI_TONE_ACCENT, .size = CUI_SIZE_SM);
        }
    }

    draw_admin_notice(page, ui, chrome,
                      "Adding, toggling, or deleting Windows Firewall rules requires Administrator privileges.");

    if (page->status.fw_error[0] && !page->fw_status.com_available && page->status.fw_loaded) {
        cui_alert(ui, "Windows Firewall COM Interface Unavailable",
                  .description = page->status.fw_error, .tone = CUI_TONE_WARNING);
        return;
    }

    /* Filter bar */
    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
        cui_box(ui, .width = CUI_FILL, .min_width = 160.0f) {
            draw_search_input(page, ui, "net-fw-search",
                              page->fw_filter, sizeof page->fw_filter,
                              "Filter firewall rules by name, .exe path, or group…");
        }
        static const char *const modes[] = {
            "All", "Blocked", "Allowed", "Outbound", "Inbound", "WinKit Rules"
        };
        cui_segmented(ui, "net-fw-mode", modes, 6,
                      &page->fw_mode_filter, .size = CUI_SIZE_SM);
    }

    if (page->status.fw_busy && !page->status.fw_loaded) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 10,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_spinner(ui, 24);
            cui_secondary(ui, "Reading Windows Firewall rules via INetFwPolicy2…");
        }
        return;
    }

    if (!ensure_view_scratch(page, page->fw_rules.count)) return;
    size_t view_count = 0;
    for (size_t i = 0; i < page->fw_rules.count; ++i) {
        const network_fw_rule *r = &page->fw_rules.items[i];
        if (page->fw_mode_filter == 1 && r->action != NETWORK_FW_ACTION_BLOCK) continue;
        if (page->fw_mode_filter == 2 && r->action != NETWORK_FW_ACTION_ALLOW) continue;
        if (page->fw_mode_filter == 3 && r->direction != NETWORK_FW_DIR_OUT) continue;
        if (page->fw_mode_filter == 4 && r->direction != NETWORK_FW_DIR_IN) continue;
        if (page->fw_mode_filter == 5 && !r->is_winkit_rule) continue;

        if (!winkit_str_contains_ci(r->name, page->fw_filter) &&
            !winkit_str_contains_ci(r->app_path, page->fw_filter) &&
            !winkit_str_contains_ci(r->grouping, page->fw_filter) &&
            !winkit_str_contains_ci(r->local_ports, page->fw_filter) &&
            !winkit_str_contains_ci(r->remote_ports, page->fw_filter)) {
            continue;
        }
        page->view_indices[view_count++] = (int)i;
    }

    if (view_count > 1) {
        g_sort.fw = &page->fw_rules;
        g_sort.col = page->fw_sort.column;
        g_sort.desc = page->fw_sort.descending;
        qsort(page->view_indices, view_count, sizeof(int), cmp_fw_idx);
    }

    if (view_count == 0) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            if (page->fw_mode_filter == 5) {
                if (cui_empty_state(ui, "No WinKit firewall rules yet",
                                    .icon = CUI_ICON_SHIELD,
                                    .description = "Block or allow an application executable to create tracked [WinKit] firewall rules.",
                                    .action = "Block / Allow App")) {
                    open_add_fw_dialog(page, NULL);
                }
            } else {
                cui_empty_state(ui, "No matching firewall rules",
                                .icon = CUI_ICON_FILTER,
                                .description = "Clear the search or adjust the rule filter.");
            }
        }
        return;
    }

    static const cui_grid_column cols[] = {
        { "Rule Name",   240, CUI_TEXT_LEFT, true,  false, 0 },
        { "Application", 185, CUI_TEXT_LEFT, true,  false, 1 },
        { "Direction",   100, CUI_TEXT_LEFT, true,  true,  2 },
        { "Action",      86,  CUI_TEXT_LEFT, true,  true,  1 },
        { "Enabled",     96,  CUI_TEXT_LEFT, true,  true,  0 },
        { "Actions",     98,  CUI_TEXT_END,  false, true,  0 },
    };

    int first = 0, last = 0;
    if (cui_data_grid_begin(ui, "net-fw-grid", cols, 6, (int)view_count, &first, &last,
                            .height = CUI_FILL, .row_height = 44, .striped = true,
                            .sort = &page->fw_sort)) {
        for (int row = first; row < last; ++row) {
            const network_fw_rule *r = &page->fw_rules.items[page->view_indices[row]];
            bool clicked_row = cui_data_grid_row(ui, row);
            bool row_action = false;

            /* Col 0: Name */
            cui_data_grid_cell(ui);
            cui_column(ui, .width = CUI_FILL, .gap = 1) {
                cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
                    if (r->is_winkit_rule) {
                        cui_badge(ui, "WinKit", .tone = CUI_TONE_ACCENT, .size = CUI_SIZE_SM);
                    }
                    cui_text(ui, r->name[0] ? r->name : "(Unnamed Rule)",
                             .font = CUI_FONT_MEDIUM, .size = 12, .nowrap = true, .width = CUI_FILL);
                }
                if (r->grouping[0]) {
                    cui_text(ui, r->grouping, .size = 11, .color = CUI_COLOR_TEXT_MUTED,
                             .nowrap = true, .width = CUI_FILL);
                }
            }

            /* Col 1: Application */
            cui_data_grid_cell(ui);
            cui_text(ui, path_basename(r->app_path),
                     .font = r->app_path[0] ? CUI_FONT_MONO : CUI_FONT_BODY,
                     .size = 11,
                     .color = r->app_path[0] ? CUI_COLOR_FOREGROUND : CUI_COLOR_TEXT_MUTED,
                     .nowrap = true, .width = CUI_FILL);
            if (r->app_path[0]) {
                cui_tooltip(ui, r->app_path);
            }

            /* Col 2: Direction */
            cui_data_grid_cell(ui);
            bool is_out = (r->direction == NETWORK_FW_DIR_OUT);
            cui_badge(ui, network_fw_direction_label(r->direction),
                      .icon = is_out ? CUI_ICON_ARROW_UP : CUI_ICON_ARROW_DOWN,
                      .tone = is_out ? CUI_TONE_INFO : CUI_TONE_VIOLET,
                      .size = CUI_SIZE_SM);

            /* Col 3: Action */
            cui_data_grid_cell(ui);
            bool is_block = (r->action == NETWORK_FW_ACTION_BLOCK);
            cui_badge(ui, network_fw_action_label(r->action),
                      .tone = is_block ? CUI_TONE_DANGER : CUI_TONE_SUCCESS,
                      .size = CUI_SIZE_SM);

            /* Col 4: Enabled toggle */
            cui_data_grid_cell(ui);
            cui_push_id(ui, r->id);
            bool sw = r->enabled;
            if (cui_switch(ui, "##fw-en", &sw, .disabled = !page->status.is_admin)) {
                row_action = true;
                const char *key_name = r->raw_name[0] ? r->raw_name : r->name;
                network_service_toggle_fw_rule(page->service, key_name, r->direction,
                                               r->app_path, sw);
            }
            if (!page->status.is_admin) {
                cui_tooltip(ui, "Requires Administrator privileges");
            }
            cui_pop_id(ui);

            /* Col 5: Actions */
            cui_data_grid_cell(ui);
            cui_push_id(ui, r->id);
            if (cui_icon_button(ui, CUI_ICON_INFO, .size = CUI_SIZE_SM,
                                .tooltip = "Inspect rule details")) {
                row_action = true;
                open_inspect(page, NETWORK_INSPECT_FW_RULE, r->id);
            }
            bool can_del = page->status.is_admin && (r->is_winkit_rule || !r->grouping[0]);
            if (!can_del) {
                cui_icon_button(ui, CUI_ICON_TRASH_2, .size = CUI_SIZE_SM, .disabled = true,
                                .tooltip = !page->status.is_admin
                                    ? "Requires Administrator privileges"
                                    : "Built-in grouped Windows rule (disable instead of deleting)");
            } else {
                if (cui_confirm_button(ui, CUI_ICON_TRASH_2,
                                       .confirm_label = "Delete",
                                       .variant = CUI_BUTTON_GHOST,
                                       .size = CUI_SIZE_SM)) {
                    row_action = true;
                    const char *key_name = r->raw_name[0] ? r->raw_name : r->name;
                    network_service_delete_fw_rule(page->service, key_name);
                }
                cui_tooltip(ui, "Delete custom firewall rule");
            }
            cui_pop_id(ui);

            if (clicked_row && !row_action) {
                open_inspect(page, NETWORK_INSPECT_FW_RULE, r->id);
            }
        }
        cui_data_grid_end(ui);
    }
}

/* ---------------- Slide-over Inspector Sheet ---------------- */

static void draw_inspector_sheet(network_page_state *page, cui_ctx *ui, app_chrome *chrome,
                                 bool narrow) {
    if (!page->inspector_open) return;

    float sheet_w = narrow ? cui_viewport_size(ui).x - 24.0f : 440.0f;
    if (sheet_w < 300.0f) sheet_w = 300.0f;

    if (page->inspect_kind == NETWORK_INSPECT_CONN) {
        const network_connection *c = find_conn_by_id(page, page->inspect_id);
        if (!c) {
            page->inspector_open = false;
            return;
        }
        cui_sheet(ui, c->process_name[0] ? c->process_name : "Connection Details",
                  &page->inspector_open, .side = CUI_SIDE_RIGHT, .size = sheet_w,
                  .description = "Active socket & owning process details") {
            cui_scroll(ui, .id = "net-insp-conn", .width = CUI_FILL, .height = CUI_FILL, .gap = 12) {
                char pid_s[32];
                snprintf(pid_s, sizeof pid_s, "%u", (unsigned)c->pid);
                cui_row(ui, .gap = 6, .wrap = true) {
                    cui_badge(ui, network_proto_label(c->proto), .tone = CUI_TONE_TEAL, .size = CUI_SIZE_SM);
                    if (c->state != NETWORK_TCP_STATE_NONE) {
                        cui_badge(ui, network_tcp_state_label(c->state),
                                  .tone = tcp_state_tone(c->state), .size = CUI_SIZE_SM);
                    }
                    if (c->is_protected) {
                        cui_badge(ui, "Protected System Process", .icon = CUI_ICON_LOCK,
                                  .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
                    }
                }
                cui_separator(ui);
                draw_kv_row(ui, "Local Endpoint", c->local_endpoint, true);
                draw_kv_row(ui, "Remote Endpoint", c->remote_endpoint, true);
                draw_kv_row(ui, "PID", pid_s, true);
                draw_kv_row(ui, "Process Name", c->process_name, false);
                draw_kv_row(ui, "Executable Path", c->image_path, true);

                cui_separator(ui);
                cui_column(ui, .width = CUI_FILL, .gap = 8) {
                    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true) {
                        if (cui_button(ui, "Copy Local", .icon = CUI_ICON_COPY,
                                       .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                            copy_with_toast(ui, chrome, c->local_endpoint, "local endpoint");
                        }
                        if (strcmp(c->remote_endpoint, "*:*") != 0) {
                            if (cui_button(ui, "Copy Remote", .icon = CUI_ICON_COPY,
                                           .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                                copy_with_toast(ui, chrome, c->remote_endpoint, "remote endpoint");
                            }
                        }
                        if (c->image_path[0]) {
                            if (cui_button(ui, "Reveal in Explorer", .icon = CUI_ICON_FOLDER_OPEN,
                                           .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                                network_service_reveal_in_explorer(c->image_path);
                            }
                        }
                    }
                    if (c->image_path[0]) {
                        if (cui_button(ui, "Block App in Firewall (In + Out)", .icon = CUI_ICON_SHIELD,
                                       .variant = CUI_BUTTON_DANGER, .size = CUI_SIZE_SM,
                                       .full_width = true, .disabled = !page->status.is_admin,
                                       .tooltip = !page->status.is_admin
                                           ? "Requires Administrator privileges"
                                           : "Create Inbound & Outbound [WinKit] Block rules for this executable")) {
                            network_service_add_fw_rule(page->service, "", c->image_path,
                                                        NETWORK_FW_ACTION_BLOCK,
                                                        NETWORK_FW_DIR_MODE_BOTH);
                        }
                    }
                    if (!c->is_protected) {
                        if (cui_confirm_button(ui, "End Process",
                                               .confirm_label = "Confirm End Process",
                                               .icon = CUI_ICON_X,
                                               .variant = CUI_BUTTON_SECONDARY,
                                               .size = CUI_SIZE_SM)) {
                            network_service_kill_process(page->service, c->pid, c->process_name);
                            page->inspector_open = false;
                        }
                    }
                }
            }
        }
    } else if (page->inspect_kind == NETWORK_INSPECT_PORT) {
        const network_connection *c = find_conn_by_id(page, page->inspect_id);
        if (!c) {
            page->inspector_open = false;
            return;
        }
        bool is_udp = (c->proto == NETWORK_PROTO_UDP || c->proto == NETWORK_PROTO_UDP6);
        const char *svc_name = network_port_service_name(c->local_port, is_udp);
        network_port_scope sc = network_port_classify_addr(c->local_addr);
        size_t match_cnt = 0;
        network_port_fw_state fw_st = network_port_eval_fw_state(
            &page->fw_rules, c->local_port, c->proto, c->process_name, c->image_path, &match_cnt);

        char title[96];
        if (svc_name[0])
            snprintf(title, sizeof title, "Port %u (%s)", (unsigned)c->local_port, svc_name);
        else
            snprintf(title, sizeof title, "Port %u", (unsigned)c->local_port);

        cui_sheet(ui, title, &page->inspector_open, .side = CUI_SIDE_RIGHT, .size = sheet_w,
                  .description = "Open local listening port & firewall rules") {
            cui_scroll(ui, .id = "net-insp-port", .width = CUI_FILL, .height = CUI_FILL, .gap = 12) {
                char port_s[16], pid_s[32];
                snprintf(port_s, sizeof port_s, "%u", (unsigned)c->local_port);
                snprintf(pid_s, sizeof pid_s, "%u", (unsigned)c->pid);

                cui_row(ui, .gap = 6, .wrap = true) {
                    cui_badge(ui, network_proto_label(c->proto),
                              .tone = is_udp ? CUI_TONE_VIOLET : CUI_TONE_TEAL, .size = CUI_SIZE_SM);
                    cui_badge(ui, network_port_scope_label(sc),
                              .tone = (sc == NETWORK_PORT_SCOPE_ALL) ? CUI_TONE_WARNING
                                    : (sc == NETWORK_PORT_SCOPE_LOOPBACK) ? CUI_TONE_NEUTRAL : CUI_TONE_INFO,
                              .size = CUI_SIZE_SM);
                    cui_badge(ui, port_fw_state_label(fw_st),
                              .tone = port_fw_state_tone(fw_st),
                              .dot = (fw_st != NETWORK_PORT_FW_NONE), .size = CUI_SIZE_SM);
                    if (c->is_protected) {
                        cui_badge(ui, "Protected Process", .icon = CUI_ICON_SHIELD,
                                  .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
                    }
                }

                cui_separator(ui);
                draw_kv_row(ui, "Port Number", port_s, true);
                if (svc_name[0]) {
                    draw_kv_row(ui, "Service", svc_name, false);
                }
                draw_kv_row(ui, "Local Endpoint", c->local_endpoint, true);
                draw_kv_row(ui, "Exposure",
                            sc == NETWORK_PORT_SCOPE_ALL ? "All Interfaces (LAN / network reachable if allowed)"
                            : sc == NETWORK_PORT_SCOPE_LOOPBACK ? "Localhost only (not reachable externally)"
                            : "Specific network interface",
                            false);
                draw_kv_row(ui, "Process Name", c->process_name, false);
                draw_kv_row(ui, "PID", pid_s, true);
                draw_kv_row(ui, "Executable Path", c->image_path, true);

                cui_separator(ui);
                cui_column(ui, .width = CUI_FILL, .gap = 8) {
                    network_port_proto_mode pm = is_udp ? NETWORK_PORT_PROTO_UDP : NETWORK_PORT_PROTO_TCP;
                    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true) {
                        if (cui_button(ui, "Allow Port (Inbound)", .icon = CUI_ICON_UNLOCK,
                                       .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM,
                                       .disabled = !page->status.is_admin,
                                       .tooltip = !page->status.is_admin
                                           ? "Requires Administrator privileges"
                                           : "Create an Inbound Allow rule for this port in Windows Firewall (open port)")) {
                            network_service_add_port_rule(page->service, "", port_s, pm,
                                                          NETWORK_FW_ACTION_ALLOW, NETWORK_FW_DIR_MODE_IN,
                                                          NETWORK_FW_PROFILE_ALL);
                        }
                        if (cui_button(ui, "Block Port (Inbound)", .icon = CUI_ICON_LOCK,
                                       .variant = CUI_BUTTON_DANGER, .size = CUI_SIZE_SM,
                                       .disabled = !page->status.is_admin,
                                       .tooltip = !page->status.is_admin
                                           ? "Requires Administrator privileges"
                                           : "Create an Inbound Block rule for this port in Windows Firewall (close port)")) {
                            network_service_add_port_rule(page->service, "", port_s, pm,
                                                          NETWORK_FW_ACTION_BLOCK, NETWORK_FW_DIR_MODE_IN,
                                                          NETWORK_FW_PROFILE_ALL);
                        }
                    }
                    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true) {
                        if (cui_button(ui, "Custom Rule…", .icon = CUI_ICON_SLIDERS_HORIZONTAL,
                                       .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                            open_port_rule_dialog(page, port_s, is_udp ? 1 : 0, false);
                        }
                        if (cui_button(ui, "Copy Endpoint", .icon = CUI_ICON_COPY,
                                       .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                            copy_with_toast(ui, chrome, c->local_endpoint, "listening endpoint");
                        }
                        if (c->image_path[0]) {
                            if (cui_button(ui, "Reveal App", .icon = CUI_ICON_FOLDER_OPEN,
                                           .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                                network_service_reveal_in_explorer(c->image_path);
                            }
                        }
                    }
                    if (!c->is_protected) {
                        if (cui_confirm_button(ui, "End Process (Release Port)",
                                               .confirm_label = "Confirm End Process",
                                               .icon = CUI_ICON_X,
                                               .variant = CUI_BUTTON_SECONDARY,
                                               .size = CUI_SIZE_SM)) {
                            network_service_kill_process(page->service, c->pid, c->process_name);
                            page->inspector_open = false;
                        }
                    }
                }

                /* Matching Windows Firewall port rules */
                cui_separator(ui);
                cui_text(ui, "Matching Firewall Port Rules", .font = CUI_FONT_MEDIUM, .size = 12);
                size_t shown = 0;
                for (size_t i = 0; i < page->fw_rules.count; ++i) {
                    const network_fw_rule *r = &page->fw_rules.items[i];
                    if (!network_fw_rule_matches_port(r, c->local_port, c->proto,
                                                      c->process_name, c->image_path)) {
                        continue;
                    }
                    ++shown;
                    cui_push_id(ui, r->id);
                    cui_card(ui, .width = CUI_FILL, .pad = 10, .gap = 6, .muted = true) {
                        cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
                            cui_text(ui, r->name[0] ? r->name : "(Unnamed Rule)",
                                     .font = CUI_FONT_MEDIUM, .size = 11.5f,
                                     .nowrap = true, .width = CUI_FILL);
                            bool sw = r->enabled;
                            const char *key_name = r->raw_name[0] ? r->raw_name : r->name;
                            if (cui_switch(ui, "##insp-pr-en", &sw, .disabled = !page->status.is_admin)) {
                                network_service_toggle_port_rule(page->service, key_name, r->name,
                                                                 r->direction, r->protocol,
                                                                 r->local_ports, r->app_path, sw);
                            }
                        }
                        cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER, .wrap = true) {
                            bool is_blk = (r->action == NETWORK_FW_ACTION_BLOCK);
                            cui_badge(ui, is_blk ? "Blocked" : "Allowed",
                                      .tone = is_blk ? CUI_TONE_DANGER : CUI_TONE_SUCCESS,
                                      .size = CUI_SIZE_SM);
                            cui_badge(ui, network_fw_direction_label(r->direction),
                                      .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
                            cui_text(ui, r->local_ports, .font = CUI_FONT_MONO, .size = 10.5f,
                                     .color = CUI_COLOR_TEXT_MUTED);
                            cui_spacer(ui);
                            if (page->status.is_admin && (r->is_winkit_rule || !r->grouping[0])) {
                                const char *key_name = r->raw_name[0] ? r->raw_name : r->name;
                                if (cui_confirm_button(ui, CUI_ICON_TRASH_2,
                                                       .confirm_label = "Delete",
                                                       .variant = CUI_BUTTON_GHOST,
                                                       .size = CUI_SIZE_SM)) {
                                    network_service_delete_fw_rule(page->service, key_name);
                                }
                            }
                        }
                    }
                    cui_pop_id(ui);
                    if (shown >= 12) break;
                }
                if (shown == 0) {
                    cui_muted(ui, "No explicit Windows Firewall port rules target this port.");
                }
            }
        }
    } else if (page->inspect_kind == NETWORK_INSPECT_WIFI) {
        network_wifi_profile *w = NULL;
        for (size_t i = 0; i < page->wifi.count; ++i) {
            if (winkit_str_eq_ci(page->wifi.items[i].id, page->inspect_id)) {
                w = &page->wifi.items[i];
                break;
            }
        }
        if (!w) {
            page->inspector_open = false;
            return;
        }
        cui_sheet(ui, w->ssid[0] ? w->ssid : w->profile_name,
                  &page->inspector_open, .side = CUI_SIDE_RIGHT, .size = sheet_w,
                  .description = "Saved Windows WLAN profile") {
            cui_scroll(ui, .id = "net-insp-wifi", .width = CUI_FILL, .height = CUI_FILL, .gap = 12) {
                draw_kv_row(ui, "SSID", w->ssid, false);
                draw_kv_row(ui, "Profile Name", w->profile_name, false);
                draw_kv_row(ui, "Wireless Adapter", w->interface_desc, false);
                draw_kv_row(ui, "Authentication", network_wifi_auth_label(w->auth), false);
                draw_kv_row(ui, "Encryption", w->cipher[0] ? w->cipher : "—", false);
                draw_kv_row(ui, "Connection Mode", w->connection_mode, false);
                draw_kv_row(ui, "Password",
                            !w->has_password ? "None (Open)"
                            : (w->password_revealed && w->key_material[0]) ? w->key_material
                            : "•••••••••••• (Hidden)",
                            true);

                cui_separator(ui);
                cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true) {
                    if (w->has_password) {
                        if (!w->password_revealed) {
                            if (cui_button(ui, "Reveal Password", .icon = CUI_ICON_EYE,
                                           .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM)) {
                                network_service_reveal_wifi_password(page->service,
                                                                     w->interface_guid,
                                                                     w->profile_name);
                            }
                        } else {
                            if (cui_button(ui, "Copy Password", .icon = CUI_ICON_COPY,
                                           .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM)) {
                                copy_with_toast(ui, chrome, w->key_material, "Wi-Fi password");
                            }
                            if (cui_button(ui, "Hide", .icon = CUI_ICON_EYE_OFF,
                                           .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                                w->password_revealed = false;
                                memset(w->key_material, 0, sizeof w->key_material);
                                network_service_hide_wifi_password(page->service, w->interface_guid, w->profile_name);
                            }
                        }
                    }
                    if (cui_button(ui, "Export XML", .icon = CUI_ICON_DOWNLOAD,
                                   .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                        export_wifi_xml(w, ui, chrome);
                    }
                    if (cui_confirm_button(ui, "Forget Network",
                                           .confirm_label = "Confirm Forget",
                                           .icon = CUI_ICON_TRASH_2,
                                           .variant = CUI_BUTTON_DANGER,
                                           .size = CUI_SIZE_SM)) {
                        network_service_forget_wifi(page->service, w->interface_guid, w->profile_name);
                        page->inspector_open = false;
                    }
                }
            }
        }
    } else if (page->inspect_kind == NETWORK_INSPECT_FW_RULE) {
        const network_fw_rule *r = find_fw_rule_by_id(page, page->inspect_id);
        if (!r) {
            page->inspector_open = false;
            return;
        }
        cui_sheet(ui, r->name[0] ? r->name : "Firewall Rule",
                  &page->inspector_open, .side = CUI_SIDE_RIGHT, .size = sheet_w,
                  .description = "Windows Defender Firewall rule") {
            cui_scroll(ui, .id = "net-insp-fw", .width = CUI_FILL, .height = CUI_FILL, .gap = 12) {
                char prof_str[64];
                network_fw_format_profiles(r->profiles_mask, prof_str, sizeof prof_str);

                cui_row(ui, .gap = 6, .wrap = true) {
                    cui_badge(ui, network_fw_action_label(r->action),
                              .tone = r->action == NETWORK_FW_ACTION_BLOCK ? CUI_TONE_DANGER : CUI_TONE_SUCCESS,
                              .size = CUI_SIZE_SM);
                    cui_badge(ui, network_fw_direction_label(r->direction),
                              .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
                    cui_badge(ui, r->enabled ? "Enabled" : "Disabled",
                              .tone = r->enabled ? CUI_TONE_SUCCESS : CUI_TONE_NEUTRAL,
                              .size = CUI_SIZE_SM);
                    if (r->is_winkit_rule) {
                        cui_badge(ui, "WinKit Rule", .tone = CUI_TONE_ACCENT, .size = CUI_SIZE_SM);
                    }
                }
                cui_separator(ui);
                draw_kv_row(ui, "Rule Name", r->name, false);
                draw_kv_row(ui, "Application", r->app_path[0] ? r->app_path : "Any Program", true);
                draw_kv_row(ui, "Protocol", network_fw_protocol_label(r->protocol), false);
                draw_kv_row(ui, "Local Ports", r->local_ports[0] ? r->local_ports : "Any", true);
                draw_kv_row(ui, "Remote Ports", r->remote_ports[0] ? r->remote_ports : "Any", true);
                draw_kv_row(ui, "Profiles", prof_str, false);
                draw_kv_row(ui, "Grouping", r->grouping, false);
                draw_kv_row(ui, "Description", r->description, false);

                cui_separator(ui);
                cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true) {
                    const char *key_name = r->raw_name[0] ? r->raw_name : r->name;
                    if (cui_button(ui, r->enabled ? "Disable Rule" : "Enable Rule",
                                   .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                                   .disabled = !page->status.is_admin)) {
                        network_service_toggle_port_rule(page->service, key_name, r->name,
                                                         r->direction, r->protocol,
                                                         r->local_ports, r->app_path, !r->enabled);
                    }
                    if (page->status.is_admin && (r->is_winkit_rule || !r->grouping[0])) {
                        bool is_blk = (r->action == NETWORK_FW_ACTION_BLOCK);
                        if (cui_button(ui, is_blk ? "Switch to Allow" : "Switch to Block",
                                       .icon = is_blk ? CUI_ICON_UNLOCK : CUI_ICON_LOCK,
                                       .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                            network_service_set_fw_rule_action(page->service, key_name, r->name,
                                                               r->direction, r->protocol,
                                                               r->local_ports, r->app_path,
                                                               is_blk ? NETWORK_FW_ACTION_ALLOW
                                                                      : NETWORK_FW_ACTION_BLOCK);
                        }
                    }
                    if (r->app_path[0]) {
                        if (cui_button(ui, "Reveal App", .icon = CUI_ICON_FOLDER_OPEN,
                                       .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                            network_service_reveal_in_explorer(r->app_path);
                        }
                    }
                    if (page->status.is_admin && (r->is_winkit_rule || !r->grouping[0])) {
                        if (cui_confirm_button(ui, "Delete Rule",
                                               .confirm_label = "Confirm Delete",
                                               .icon = CUI_ICON_TRASH_2,
                                               .variant = CUI_BUTTON_DANGER,
                                               .size = CUI_SIZE_SM)) {
                            network_service_delete_fw_rule(page->service, key_name);
                            page->inspector_open = false;
                        }
                    }
                }
            }
        }
    } else {
        page->inspector_open = false;
    }
}

/* ---------------- Modal Dialogs ---------------- */

static void draw_add_host_dialog(network_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    if (!page->add_host_open) return;
    float max_h = dialog_body_max_height(ui);

    cui_dialog(ui, "Add Hosts File Entry", &page->add_host_open, .width = 460,
               .description = "Map a hostname to an IPv4 or IPv6 address (remember to Save Changes).") {
        cui_column(ui, .id = "net-add-host-body", .width = CUI_FILL,
                   .max_height = max_h, .scroll_y = true, .gap = 10) {
            cui_row(ui, .width = CUI_FILL, .gap = 6, .wrap = true, .align = CUI_ALIGN_CENTER) {
                cui_text(ui, "Quick IP:", .size = 11, .color = CUI_COLOR_TEXT_MUTED);
                static const char *const quick_ips[] = { "0.0.0.0", "127.0.0.1", "::1" };
                for (size_t i = 0; i < 3; ++i) {
                    if (cui_button(ui, quick_ips[i], .variant = CUI_BUTTON_SECONDARY,
                                   .size = CUI_SIZE_SM)) {
                        snprintf(page->add_host_ip, sizeof page->add_host_ip, "%s", quick_ips[i]);
                    }
                }
            }

            cui_input(ui, "net-add-host-ip", page->add_host_ip, sizeof page->add_host_ip,
                      .label = "IP Address (IPv4 or IPv6)",
                      .placeholder = "e.g. 0.0.0.0 or 127.0.0.1 or ::1",
                      .width = CUI_FILL);

            cui_input(ui, "net-add-host-name", page->add_host_name, sizeof page->add_host_name,
                      .label = "Hostname",
                      .placeholder = "e.g. myapp.local or ads.example.com",
                      .width = CUI_FILL);

            cui_input(ui, "net-add-host-comment", page->add_host_comment, sizeof page->add_host_comment,
                      .label = "Comment (optional)",
                      .placeholder = "Short note saved after #",
                      .width = CUI_FILL);

            if (page->add_host_error[0]) {
                cui_alert(ui, page->add_host_error, .tone = CUI_TONE_DANGER);
            }
        }

        cui_dialog_footer(ui) {
            if (cui_button(ui, "Cancel", .variant = CUI_BUTTON_SECONDARY)) {
                page->add_host_open = false;
            }
            if (cui_button(ui, "Add Entry", .icon = CUI_ICON_PLUS,
                           .variant = CUI_BUTTON_PRIMARY)) {
                if (!network_validate_ip(page->add_host_ip)) {
                    snprintf(page->add_host_error, sizeof page->add_host_error,
                             "Please enter a valid IPv4 or IPv6 address.");
                } else if (!network_validate_hostname(page->add_host_name)) {
                    snprintf(page->add_host_error, sizeof page->add_host_error,
                             "Please enter a valid hostname (letters, digits, hyphens, and dots only).");
                } else {
                    page->add_host_error[0] = '\0';
                    if (network_hosts_add_entry(&page->hosts_working, page->add_host_ip,
                                                page->add_host_name, page->add_host_comment, true)) {
                        page->hosts_dirty = true;
                        page->add_host_open = false;
                        if (chrome) {
                            app_chrome_notify(chrome, ui,
                                              "Added host entry. Click Save Changes to write to disk.",
                                              CUI_TONE_INFO);
                        }
                    } else {
                        snprintf(page->add_host_error, sizeof page->add_host_error,
                                 "Could not add entry to working hosts document.");
                    }
                }
            }
        }
    }
}

static void draw_add_fw_dialog(network_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    if (!page->add_fw_open) return;
    float max_h = dialog_body_max_height(ui);

    cui_dialog(ui, "Block / Allow Application in Firewall", &page->add_fw_open, .width = 500,
               .description = "Creates [WinKit] prefixed rules in Windows Defender Firewall.") {
        cui_column(ui, .id = "net-add-fw-body", .width = CUI_FILL,
                   .max_height = max_h, .scroll_y = true, .gap = 10) {
            cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_END) {
                cui_box(ui, .width = CUI_FILL) {
                    cui_input(ui, "net-add-fw-app", page->add_fw_app, sizeof page->add_fw_app,
                              .label = "Application Executable (.exe)",
                              .placeholder = "C:\\Program Files\\App\\app.exe",
                              .width = CUI_FILL);
                }
                if (cui_button(ui, "Browse…", .icon = CUI_ICON_FOLDER_OPEN,
                               .variant = CUI_BUTTON_SECONDARY)) {
                    char chosen[1024] = { 0 };
                    if (cui_app_file_dialog(NULL, &(cui_file_dialog_opts){
                            .kind = CUI_FILE_OPEN,
                            .title = "Select Application Executable",
                            .filter_name = "Applications",
                            .filter = "exe",
                        }, chosen, sizeof chosen) && chosen[0]) {
                        snprintf(page->add_fw_app, sizeof page->add_fw_app, "%s", chosen);
                    }
                }
            }

            cui_input(ui, "net-add-fw-name", page->add_fw_name, sizeof page->add_fw_name,
                      .label = "Custom Rule Name (optional — auto-prefixed [WinKit])",
                      .placeholder = "Leave blank to auto-name from executable",
                      .width = CUI_FILL);

            cui_column(ui, .width = CUI_FILL, .gap = 5) {
                cui_text(ui, "Action", .font = CUI_FONT_MEDIUM, .size = 12);
                static const char *const act_items[] = { "Block Connection", "Allow Connection" };
                cui_segmented(ui, "net-add-fw-action", act_items, 2,
                              &page->add_fw_action, .full_width = true);
            }

            cui_column(ui, .width = CUI_FILL, .gap = 5) {
                cui_text(ui, "Traffic Direction", .font = CUI_FONT_MEDIUM, .size = 12);
                static const char *const dir_items[] = { "Both (In + Out)", "Outbound Only", "Inbound Only" };
                cui_segmented(ui, "net-add-fw-dir", dir_items, 3,
                              &page->add_fw_dir_mode, .full_width = true);
            }

            if (!page->status.is_admin) {
                cui_alert(ui, "Administrator privileges required",
                          .description = "Restart WinKit as Administrator to add Windows Firewall rules.",
                          .tone = CUI_TONE_WARNING);
            }

            if (page->add_fw_error[0]) {
                cui_alert(ui, page->add_fw_error, .tone = CUI_TONE_DANGER);
            }
        }

        cui_dialog_footer(ui) {
            if (cui_button(ui, "Cancel", .variant = CUI_BUTTON_SECONDARY)) {
                page->add_fw_open = false;
            }
            if (cui_button(ui, page->add_fw_action == 0 ? "Block Application" : "Allow Application",
                           .icon = CUI_ICON_SHIELD,
                           .variant = page->add_fw_action == 0 ? CUI_BUTTON_DANGER : CUI_BUTTON_PRIMARY,
                           .disabled = !page->status.is_admin)) {
                if (!page->add_fw_app[0]) {
                    snprintf(page->add_fw_error, sizeof page->add_fw_error,
                             "Please specify or browse for an application executable path.");
                } else {
                    page->add_fw_error[0] = '\0';
                    network_fw_action act = (page->add_fw_action == 0)
                        ? NETWORK_FW_ACTION_BLOCK : NETWORK_FW_ACTION_ALLOW;
                    network_fw_dir_mode dm = (page->add_fw_dir_mode == 1) ? NETWORK_FW_DIR_MODE_OUT
                                           : (page->add_fw_dir_mode == 2) ? NETWORK_FW_DIR_MODE_IN
                                                                          : NETWORK_FW_DIR_MODE_BOTH;
                    if (network_service_add_fw_rule(page->service, page->add_fw_name,
                                                    page->add_fw_app, act, dm)) {
                        page->add_fw_open = false;
                    } else if (chrome) {
                        app_chrome_notify(chrome, ui, "Could not queue firewall rule action.", CUI_TONE_DANGER);
                    }
                }
            }
        }
    }
}

static void draw_port_rule_dialog(network_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    if (!page->port_rule_dialog_open) return;
    float max_h = dialog_body_max_height(ui);

    bool is_block = (page->port_dialog_action == 1);
    cui_dialog(ui, is_block ? "Block Port in Windows Firewall" : "Allow Port in Windows Firewall",
               &page->port_rule_dialog_open, .width = 510,
               .description = "Allow (open) or block (close) TCP/UDP ports via [WinKit] Windows Defender Firewall rules.") {
        cui_column(ui, .id = "net-port-rule-body", .width = CUI_FILL,
                   .max_height = max_h, .scroll_y = true, .gap = 10) {
            cui_column(ui, .width = CUI_FILL, .gap = 5) {
                cui_text(ui, "Action", .font = CUI_FONT_MEDIUM, .size = 12);
                static const char *const act_items[] = { "Allow Port (Open)", "Block Port (Close)" };
                cui_segmented(ui, "net-port-dlg-act", act_items, 2,
                              &page->port_dialog_action, .full_width = true);
            }

            /* Quick common port presets */
            cui_row(ui, .width = CUI_FILL, .gap = 6, .wrap = true, .align = CUI_ALIGN_CENTER) {
                cui_text(ui, "Common:", .size = 11, .color = CUI_COLOR_TEXT_MUTED);
                static const struct { const char *label; const char *port; int proto; } k_quick[] = {
                    { "80 HTTP",   "80",    0 },
                    { "443 HTTPS", "443",   0 },
                    { "22 SSH",    "22",    0 },
                    { "3000 Dev",  "3000",  0 },
                    { "3389 RDP",  "3389",  0 },
                    { "8080 Alt",  "8080",  0 },
                    { "25565 MC",  "25565", 2 },
                };
                for (size_t i = 0; i < sizeof(k_quick) / sizeof(k_quick[0]); ++i) {
                    if (cui_button(ui, k_quick[i].label, .variant = CUI_BUTTON_SECONDARY,
                                   .size = CUI_SIZE_SM)) {
                        snprintf(page->port_dialog_ports, sizeof page->port_dialog_ports,
                                 "%s", k_quick[i].port);
                        page->port_dialog_proto = k_quick[i].proto;
                        page->port_dialog_error[0] = '\0';
                    }
                }
            }

            char port_hint[96] = "Single port (8080), range (8000-8010), or list (80,443)";
            uint16_t sp = 0;
            if (port_spec_is_single_port(page->port_dialog_ports, &sp)) {
                const char *sn = network_port_service_name(sp, page->port_dialog_proto == 1);
                if (sn[0]) {
                    snprintf(port_hint, sizeof port_hint, "Recognized well-known service: %s", sn);
                }
            }
            cui_input(ui, "net-port-dlg-ports", page->port_dialog_ports, sizeof page->port_dialog_ports,
                      .label = "Port Number, Range, or List",
                      .placeholder = "e.g. 8080, 8000-8010, or 80,443",
                      .hint = port_hint,
                      .width = CUI_FILL);

            cui_column(ui, .width = CUI_FILL, .gap = 5) {
                cui_text(ui, "Protocol", .font = CUI_FONT_MEDIUM, .size = 12);
                static const char *const proto_items[] = { "TCP", "UDP", "TCP + UDP" };
                cui_segmented(ui, "net-port-dlg-proto", proto_items, 3,
                              &page->port_dialog_proto, .full_width = true);
            }

            cui_column(ui, .width = CUI_FILL, .gap = 5) {
                cui_text(ui, "Traffic Direction", .font = CUI_FONT_MEDIUM, .size = 12);
                static const char *const dir_items[] = { "Inbound", "Outbound", "Both (In + Out)" };
                cui_segmented(ui, "net-port-dlg-dir", dir_items, 3,
                              &page->port_dialog_dir, .full_width = true);
            }

            cui_column(ui, .width = CUI_FILL, .gap = 5) {
                cui_text(ui, "Firewall Profiles", .font = CUI_FONT_MEDIUM, .size = 12);
                cui_row(ui, .width = CUI_FILL, .gap = 14, .wrap = true, .align = CUI_ALIGN_CENTER) {
                    cui_checkbox(ui, "Domain", &page->port_dialog_prof_domain);
                    cui_checkbox(ui, "Private", &page->port_dialog_prof_private);
                    cui_checkbox(ui, "Public", &page->port_dialog_prof_public);
                }
            }

            cui_input(ui, "net-port-dlg-name", page->port_dialog_name, sizeof page->port_dialog_name,
                      .label = "Custom Rule Name (optional — auto-prefixed [WinKit])",
                      .placeholder = "Leave blank to auto-name (e.g. [WinKit] Allow Port 8080)",
                      .width = CUI_FILL);

            if (!page->status.is_admin) {
                cui_alert(ui, "Administrator privileges required",
                          .description = "Restart WinKit as Administrator to allow or block Windows Firewall ports.",
                          .tone = CUI_TONE_WARNING);
            }

            if (page->port_dialog_error[0]) {
                cui_alert(ui, page->port_dialog_error, .tone = CUI_TONE_DANGER);
            }
        }

        cui_dialog_footer(ui) {
            if (cui_button(ui, "Cancel", .variant = CUI_BUTTON_SECONDARY)) {
                page->port_rule_dialog_open = false;
            }
            bool blk_now = (page->port_dialog_action == 1);
            if (cui_button(ui, blk_now ? "Block Port" : "Allow Port",
                           .icon = blk_now ? CUI_ICON_LOCK : CUI_ICON_UNLOCK,
                           .variant = blk_now ? CUI_BUTTON_DANGER : CUI_BUTTON_PRIMARY,
                           .disabled = !page->status.is_admin)) {
                char norm[128] = { 0 };
                uint32_t profs = 0;
                if (page->port_dialog_prof_domain)  profs |= NETWORK_FW_PROFILE_DOMAIN;
                if (page->port_dialog_prof_private) profs |= NETWORK_FW_PROFILE_PRIVATE;
                if (page->port_dialog_prof_public)  profs |= NETWORK_FW_PROFILE_PUBLIC;

                if (!network_validate_port_spec(page->port_dialog_ports, norm, sizeof norm)) {
                    snprintf(page->port_dialog_error, sizeof page->port_dialog_error,
                             "Enter valid port numbers (1–65535), e.g. 8080, 8000-8010, or 80,443.");
                } else if (profs == 0) {
                    snprintf(page->port_dialog_error, sizeof page->port_dialog_error,
                             "Select at least one Windows Firewall profile (Domain, Private, or Public).");
                } else {
                    page->port_dialog_error[0] = '\0';
                    network_port_proto_mode pm = (page->port_dialog_proto == 1) ? NETWORK_PORT_PROTO_UDP
                                               : (page->port_dialog_proto == 2) ? NETWORK_PORT_PROTO_BOTH
                                                                                : NETWORK_PORT_PROTO_TCP;
                    network_fw_dir_mode dm = (page->port_dialog_dir == 1) ? NETWORK_FW_DIR_MODE_OUT
                                           : (page->port_dialog_dir == 2) ? NETWORK_FW_DIR_MODE_BOTH
                                                                          : NETWORK_FW_DIR_MODE_IN;
                    network_fw_action act = blk_now ? NETWORK_FW_ACTION_BLOCK : NETWORK_FW_ACTION_ALLOW;
                    if (network_service_add_port_rule(page->service, page->port_dialog_name,
                                                      norm, pm, act, dm, profs)) {
                        page->port_rule_dialog_open = false;
                    } else if (chrome) {
                        app_chrome_notify(chrome, ui, "Could not queue port firewall rule action.", CUI_TONE_DANGER);
                    }
                }
            }
        }
    }
}

/* ---------------- Bottom Activity Bar ---------------- */

static void draw_activity_bar(network_page_state *page, cui_ctx *ui, float pad_x) {
    if (!page->status.action_busy && page->status.queued_actions == 0) return;

    cui_separator(ui);
    cui_row(ui, .width = CUI_FILL, .bg = CUI_COLOR_SURFACE_MUTED,
            .pad_x = pad_x, .pad_y = 7, .gap = 10, .align = CUI_ALIGN_CENTER) {
        cui_spinner(ui, 14);
        char msg[200];
        if (page->status.active_action_label[0]) {
            if (page->status.queued_actions > 0) {
                snprintf(msg, sizeof msg, "%s… (%zu more queued)",
                         page->status.active_action_label, page->status.queued_actions);
            } else {
                snprintf(msg, sizeof msg, "%s…", page->status.active_action_label);
            }
        } else {
            snprintf(msg, sizeof msg, "Applying network configuration…");
        }
        cui_text(ui, msg, .font = CUI_FONT_MEDIUM, .size = 12, .nowrap = true);
        cui_spacer(ui);
        cui_progress(ui, 0.0f, .indeterminate = true, .width = CUI_PX(88), .height = 5);
    }
}

/* ---------------- Main Page Draw ---------------- */

void network_page_draw(network_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    if (!page || !ui) return;
    sync_service_state(page, ui, chrome, true);

    float pad_x = narrow ? 14.0f : 22.0f;
    float vp_w = cui_viewport_size(ui).x;
    bool compact_bar = narrow || vp_w < 1340.0f;
    bool ultra_compact = narrow || vp_w < 920.0f;

    size_t open_port_cnt = 0;
    for (size_t i = 0; i < page->conns.count; ++i) {
        if (network_conn_is_listening_port(&page->conns.items[i])) ++open_port_cnt;
    }

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL) {
        /* Top tab bar + contextual actions */
        cui_row(ui, .width = CUI_FILL, .pad_x = pad_x, .pad_y = 8,
                .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
            char t_dns[32], t_hosts[32], t_conns[32], t_ports[32], t_wifi[32], t_fw[32];

            snprintf(t_dns, sizeof t_dns, compact_bar ? "DNS" : "DNS & Adapters");
            if (page->hosts_dirty)
                snprintf(t_hosts, sizeof t_hosts, "Hosts *");
            else
                snprintf(t_hosts, sizeof t_hosts, compact_bar ? "Hosts" : "Hosts File");

            if (ultra_compact)
                snprintf(t_conns, sizeof t_conns, "Conns");
            else if (page->status.conns_loaded)
                snprintf(t_conns, sizeof t_conns, "Connections (%zu)", page->conns.count);
            else
                snprintf(t_conns, sizeof t_conns, "Connections");

            if (ultra_compact)
                snprintf(t_ports, sizeof t_ports, "Ports");
            else if (page->status.conns_loaded)
                snprintf(t_ports, sizeof t_ports, "Ports (%zu)", open_port_cnt);
            else
                snprintf(t_ports, sizeof t_ports, "Ports");

            if (ultra_compact)
                snprintf(t_wifi, sizeof t_wifi, "Wi-Fi");
            else if (page->status.wifi_loaded && page->status.wifi_available)
                snprintf(t_wifi, sizeof t_wifi, "Wi-Fi (%zu)", page->wifi.count);
            else
                snprintf(t_wifi, sizeof t_wifi, compact_bar ? "Wi-Fi" : "Saved Wi-Fi");

            if (ultra_compact)
                snprintf(t_fw, sizeof t_fw, "Firewall");
            else if (page->status.fw_loaded && page->fw_status.com_available)
                snprintf(t_fw, sizeof t_fw, "Firewall (%zu)", page->fw_rules.count);
            else
                snprintf(t_fw, sizeof t_fw, compact_bar ? "Firewall" : "App Firewall");

            const char *tab_labels[NETWORK_TAB_COUNT] = {
                t_dns, t_hosts, t_conns, t_ports, t_wifi, t_fw
            };
            static const char *const tab_icons[NETWORK_TAB_COUNT] = {
                CUI_ICON_GLOBE, CUI_ICON_FILE_TEXT, CUI_ICON_ACTIVITY,
                CUI_ICON_RADIO, CUI_ICON_WIFI, CUI_ICON_SHIELD
            };

            cui_tabs(ui, "network-tabs", tab_labels, NETWORK_TAB_COUNT, &page->active_tab,
                     .variant = CUI_TABS_PILL, .icons = ultra_compact ? NULL : tab_icons);

            cui_spacer(ui);

            cui_row(ui, .gap = 6, .align = CUI_ALIGN_CENTER) {
                bool active_busy =
                    (page->active_tab == NETWORK_TAB_DNS && page->status.adapters_busy) ||
                    (page->active_tab == NETWORK_TAB_HOSTS && page->status.hosts_busy) ||
                    (page->active_tab == NETWORK_TAB_CONNS && page->status.conns_busy) ||
                    (page->active_tab == NETWORK_TAB_PORTS && (page->status.conns_busy || page->status.fw_busy)) ||
                    (page->active_tab == NETWORK_TAB_WIFI && page->status.wifi_busy) ||
                    (page->active_tab == NETWORK_TAB_FIREWALL && page->status.fw_busy);

                if (page->active_tab == NETWORK_TAB_HOSTS) {
                    if (cui_button(ui, compact_bar ? "Add" : "Add Entry", .icon = CUI_ICON_PLUS,
                                   .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                        open_add_host_dialog(page);
                    }
                    if (cui_button(ui, compact_bar ? "Save" : "Save Changes", .icon = CUI_ICON_SAVE,
                                   .variant = page->hosts_dirty ? CUI_BUTTON_PRIMARY : CUI_BUTTON_SECONDARY,
                                   .size = CUI_SIZE_SM,
                                   .disabled = (!page->hosts_dirty || !page->status.is_admin),
                                   .tooltip = !page->status.is_admin
                                       ? "Requires Administrator privileges"
                                       : (page->hosts_dirty
                                           ? "Write changes to Windows hosts file (auto-creates hosts.winkit.bak first)"
                                           : "No unsaved changes"))) {
                        char *serialized = network_hosts_serialize(&page->hosts_working);
                        if (serialized) {
                            if (network_service_save_hosts(page->service, serialized)) {
                                page->hosts_dirty = false;
                            }
                            free(serialized);
                        }
                    }
                } else if (page->active_tab == NETWORK_TAB_PORTS) {
                    if (cui_button(ui, compact_bar ? "Allow" : "Allow Port",
                                   .icon = CUI_ICON_UNLOCK,
                                   .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM,
                                   .tooltip = "Allow a TCP/UDP port in Windows Firewall (open port)")) {
                        open_port_rule_dialog(page, NULL, 0, false);
                    }
                    if (cui_button(ui, compact_bar ? "Block" : "Block Port",
                                   .icon = CUI_ICON_LOCK,
                                   .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                                   .tooltip = "Block a TCP/UDP port in Windows Firewall (close port)")) {
                        open_port_rule_dialog(page, NULL, 0, true);
                    }
                } else if (page->active_tab == NETWORK_TAB_FIREWALL) {
                    if (cui_button(ui, compact_bar ? "Add Rule" : "Block / Allow App",
                                   .icon = CUI_ICON_PLUS,
                                   .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM,
                                   .tooltip = "Create a [WinKit] firewall rule for an executable")) {
                        open_add_fw_dialog(page, NULL);
                    }
                }

                if (compact_bar) {
                    if (cui_icon_button(ui, CUI_ICON_REFRESH_CW, .size = CUI_SIZE_SM,
                                        .loading = active_busy,
                                        .tooltip = "Refresh current tab")) {
                        if (page->active_tab == NETWORK_TAB_DNS)
                            network_service_request_scan_adapters(page->service);
                        else if (page->active_tab == NETWORK_TAB_HOSTS)
                            network_service_request_scan_hosts(page->service);
                        else if (page->active_tab == NETWORK_TAB_CONNS)
                            network_service_request_scan_conns(page->service);
                        else if (page->active_tab == NETWORK_TAB_PORTS) {
                            network_service_request_scan_conns(page->service);
                            network_service_request_scan_firewall(page->service);
                        } else if (page->active_tab == NETWORK_TAB_WIFI)
                            network_service_request_scan_wifi(page->service);
                        else
                            network_service_request_scan_firewall(page->service);
                    }
                } else {
                    if (cui_button(ui, "Refresh", .icon = CUI_ICON_REFRESH_CW,
                                   .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                                   .loading = active_busy,
                                   .tooltip = "Refresh current tab")) {
                        if (page->active_tab == NETWORK_TAB_DNS)
                            network_service_request_scan_adapters(page->service);
                        else if (page->active_tab == NETWORK_TAB_HOSTS)
                            network_service_request_scan_hosts(page->service);
                        else if (page->active_tab == NETWORK_TAB_CONNS)
                            network_service_request_scan_conns(page->service);
                        else if (page->active_tab == NETWORK_TAB_PORTS) {
                            network_service_request_scan_conns(page->service);
                            network_service_request_scan_firewall(page->service);
                        } else if (page->active_tab == NETWORK_TAB_WIFI)
                            network_service_request_scan_wifi(page->service);
                        else
                            network_service_request_scan_firewall(page->service);
                    }
                }

                if (cui_icon_button(ui, CUI_ICON_DOWNLOAD, .size = CUI_SIZE_SM,
                                    .tooltip = "Export JSON snapshot (Ctrl+S)")) {
                    network_page_trigger_export(page, ui, chrome);
                }
            }
        }
        cui_separator(ui);

        /* Active tab body */
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .pad_x = pad_x, .pad_top = 12, .pad_bottom = 12, .gap = 10) {
            switch (page->active_tab) {
            case NETWORK_TAB_DNS:
                draw_dns_tab(page, ui, chrome, narrow);
                break;
            case NETWORK_TAB_HOSTS:
                draw_hosts_tab(page, ui, chrome, narrow);
                break;
            case NETWORK_TAB_CONNS:
                draw_conns_tab(page, ui, chrome, narrow);
                break;
            case NETWORK_TAB_PORTS:
                draw_ports_tab(page, ui, chrome, narrow);
                break;
            case NETWORK_TAB_WIFI:
                draw_wifi_tab(page, ui, chrome, narrow);
                break;
            case NETWORK_TAB_FIREWALL:
                draw_firewall_tab(page, ui, chrome, narrow);
                break;
            default:
                page->active_tab = NETWORK_TAB_DNS;
                draw_dns_tab(page, ui, chrome, narrow);
                break;
            }
        }

        draw_activity_bar(page, ui, pad_x);
    }

    draw_inspector_sheet(page, ui, chrome, narrow);
    draw_add_host_dialog(page, ui, chrome);
    draw_add_fw_dialog(page, ui, chrome);
    draw_port_rule_dialog(page, ui, chrome);
}

/* ---------------- Command Palette Integration ---------------- */

static void cmd_refresh_all(cui_ctx *ui, void *user) {
    (void)ui;
    network_page_state *page = user;
    if (page && page->service) network_service_request_scan_all(page->service);
}

static void cmd_benchmark_dns(cui_ctx *ui, void *user) {
    (void)ui;
    network_page_state *page = user;
    if (page && page->service) {
        page->active_tab = NETWORK_TAB_DNS;
        network_service_request_benchmark_dns(page->service);
    }
}

static void cmd_flush_dns(cui_ctx *ui, void *user) {
    (void)ui;
    network_page_state *page = user;
    if (page && page->service) network_service_flush_dns(page->service);
}

static void cmd_add_host(cui_ctx *ui, void *user) {
    (void)ui;
    network_page_state *page = user;
    if (page) {
        page->active_tab = NETWORK_TAB_HOSTS;
        open_add_host_dialog(page);
    }
}

static void cmd_open_conns(cui_ctx *ui, void *user) {
    (void)ui;
    network_page_state *page = user;
    if (page) {
        page->active_tab = NETWORK_TAB_CONNS;
        if (page->service) network_service_request_scan_conns(page->service);
    }
}

static void cmd_open_ports(cui_ctx *ui, void *user) {
    (void)ui;
    network_page_state *page = user;
    if (page) {
        page->active_tab = NETWORK_TAB_PORTS;
        if (page->service) {
            network_service_request_scan_conns(page->service);
            network_service_request_scan_firewall(page->service);
        }
    }
}

static void cmd_manage_port(cui_ctx *ui, void *user) {
    (void)ui;
    network_page_state *page = user;
    if (page) {
        page->active_tab = NETWORK_TAB_PORTS;
        open_port_rule_dialog(page, NULL, 0, false);
    }
}

static void cmd_open_wifi(cui_ctx *ui, void *user) {
    (void)ui;
    network_page_state *page = user;
    if (page) {
        page->active_tab = NETWORK_TAB_WIFI;
        if (page->service) network_service_request_scan_wifi(page->service);
    }
}

static void cmd_add_fw(cui_ctx *ui, void *user) {
    (void)ui;
    network_page_state *page = user;
    if (page) {
        page->active_tab = NETWORK_TAB_FIREWALL;
        open_add_fw_dialog(page, NULL);
    }
}

static void cmd_export(cui_ctx *ui, void *user) {
    network_page_state *page = user;
    if (page && ui) network_page_trigger_export(page, ui, NULL);
}

void network_page_provide_palette_commands(network_page_state *page, app_palette_builder *builder) {
    if (!page || !builder) return;
    app_palette_add(builder, &(app_palette_command){
        .title = "Network: Refresh All Tabs",
        .icon = CUI_ICON_REFRESH_CW,
        .group = "Network",
        .on_trigger = cmd_refresh_all,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Network: Benchmark DNS Providers",
        .icon = CUI_ICON_ZAP,
        .group = "Network",
        .on_trigger = cmd_benchmark_dns,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Network: Flush Windows DNS Cache",
        .icon = CUI_ICON_ROTATE_CCW,
        .group = "Network",
        .on_trigger = cmd_flush_dns,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Network: Add Hosts File Entry…",
        .icon = CUI_ICON_FILE_TEXT,
        .group = "Network",
        .on_trigger = cmd_add_host,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Network: View Active Connections",
        .icon = CUI_ICON_ACTIVITY,
        .group = "Network",
        .on_trigger = cmd_open_conns,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Network: View Open & Listening Ports",
        .icon = CUI_ICON_RADIO,
        .group = "Network",
        .on_trigger = cmd_open_ports,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Network: Allow / Block Port in Firewall…",
        .icon = CUI_ICON_UNLOCK,
        .group = "Network",
        .on_trigger = cmd_manage_port,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Network: View Saved Wi-Fi Profiles",
        .icon = CUI_ICON_WIFI,
        .group = "Network",
        .on_trigger = cmd_open_wifi,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Network: Block / Allow Application in Firewall…",
        .icon = CUI_ICON_SHIELD,
        .group = "Network",
        .on_trigger = cmd_add_fw,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Network: Export JSON Snapshot…",
        .icon = CUI_ICON_DOWNLOAD,
        .group = "Network",
        .on_trigger = cmd_export,
        .user = page,
    });
}
