#include "disk_page.h"
#include "winkit_common.h"
#include <cui/cui_app.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- Lookup & Selection Helpers ---------------- */

static const disk_drive_info *find_drive_by_index(const disk_inventory *inv, int disk_index) {
    if (!inv || disk_index < 0) return NULL;
    for (size_t i = 0; i < inv->drive_count; ++i) {
        if (inv->drives[i].disk_index == disk_index) return &inv->drives[i];
    }
    return NULL;
}

static const disk_volume_info *find_volume_by_root(const disk_inventory *inv, const char *root) {
    if (!inv || !root || !root[0]) return NULL;
    for (size_t i = 0; i < inv->volume_count; ++i) {
        if (winkit_str_eq_ci(inv->volumes[i].root_path, root)) return &inv->volumes[i];
    }
    return NULL;
}

static void reconcile_wiper_selection(disk_page_state *page) {
    if (!page) return;
    const disk_inventory *inv = &page->inventory;

    /* Ensure selected physical disk is still present and wipeable; otherwise pick first wipeable external/USB or secondary disk */
    const disk_drive_info *cur = find_drive_by_index(inv, page->wipe_selected_disk_index);
    if (!cur || !disk_can_wipe_entire_disk(cur, inv->system_disk_index, NULL, 0)) {
        page->wipe_selected_disk_index = -1;
        /* Prefer USB/External drives first */
        for (size_t i = 0; i < inv->drive_count; ++i) {
            const disk_drive_info *d = &inv->drives[i];
            if ((d->category == DISK_CAT_USB_REMOVABLE || d->category == DISK_CAT_EXTERNAL_DRIVE) &&
                disk_can_wipe_entire_disk(d, inv->system_disk_index, NULL, 0)) {
                page->wipe_selected_disk_index = d->disk_index;
                break;
            }
        }
        if (page->wipe_selected_disk_index < 0) {
            for (size_t i = 0; i < inv->drive_count; ++i) {
                if (disk_can_wipe_entire_disk(&inv->drives[i], inv->system_disk_index, NULL, 0)) {
                    page->wipe_selected_disk_index = inv->drives[i].disk_index;
                    break;
                }
            }
        }
    }

    /* Ensure selected volume for Free Space mode is still mounted */
    if (!find_volume_by_root(inv, page->wipe_selected_volume)) {
        page->wipe_selected_volume[0] = '\0';
        for (size_t i = 0; i < inv->volume_count; ++i) {
            if (disk_can_wipe_free_space(&inv->volumes[i], NULL, 0)) {
                snprintf(page->wipe_selected_volume, sizeof page->wipe_selected_volume,
                         "%s", inv->volumes[i].root_path);
                break;
            }
        }
    }
}

static void select_drive_for_wipe(disk_page_state *page, const disk_drive_info *dk) {
    if (!page || !dk) return;
    page->wipe_scope = DISK_WIPE_SCOPE_ENTIRE_DRIVE;
    page->wipe_selected_disk_index = dk->disk_index;
    /* Smart defaults for optional post-wipe formatting */
    if (dk->category == DISK_CAT_USB_REMOVABLE || dk->category == DISK_CAT_EXTERNAL_DRIVE) {
        page->wipe_format_fs = DISK_FS_EXFAT;
        page->wipe_format_part_style = (dk->size_bytes <= (2ULL * 1024ULL * 1024ULL * 1024ULL * 1024ULL)) ? 1 : 0;
    } else {
        page->wipe_format_fs = DISK_FS_NTFS;
        page->wipe_format_part_style = 0; /* GPT */
    }
    page->active_tab = DISK_TAB_WIPER;
}

static void open_fix_capacity_dialog(disk_page_state *page, const disk_drive_info *dk) {
    if (!page || !dk) return;
    page->fix_disk_index = dk->disk_index;
    bool is_ext_or_usb = (dk->category == DISK_CAT_USB_REMOVABLE || dk->category == DISK_CAT_EXTERNAL_DRIVE);
    page->fix_fs = is_ext_or_usb ? DISK_FS_EXFAT : DISK_FS_NTFS;
    /* MBR for <= 2 TB USB/external (best compatibility with TVs/consoles/PCs); GPT for > 2 TB or internal */
    page->fix_part_style = (is_ext_or_usb && disk_part_style_supports_capacity(false, dk->size_bytes)) ? 1 : 0;
    snprintf(page->fix_label, sizeof page->fix_label, "%s",
             dk->category == DISK_CAT_USB_REMOVABLE ? "USB_DRIVE" : "");
    page->fix_ack_checked = false;
    page->fix_error[0] = '\0';
    page->fix_dialog_open = true;
}

static bool disk_op_busy(const disk_page_state *page) {
    return page && (page->status.wipe_active || page->status.fix_active);
}

static void sync_virus_selection_buf(disk_page_state *page) {
    if (!page) return;
    if (page->virus_report.count > page->virus_selected_cap) {
        size_t ncap = page->virus_report.count;
        bool *next = realloc(page->virus_selected, ncap * sizeof(bool));
        if (!next) return;
        page->virus_selected = next;
        page->virus_selected_cap = ncap;
    }
    for (size_t i = 0; i < page->virus_report.count && i < page->virus_selected_cap; ++i) {
        page->virus_selected[i] = page->virus_report.items[i].selected;
    }
}

static void open_virus_cleaner_dialog(disk_page_state *page, const disk_drive_info *dk) {
    if (!page || !dk || dk->volume_count == 0) return;
    page->virus_disk_index = dk->disk_index;
    snprintf(page->virus_volume_root, sizeof page->virus_volume_root, "%s", dk->volumes[0].root_path);
    page->virus_scan_loaded = false;
    page->has_virus_clean_msg = false;
    page->virus_clean_msg[0] = '\0';
    page->has_defender_result = false;
    memset(&page->defender_result, 0, sizeof page->defender_result);
    disk_virus_report_clear(&page->virus_report);
    page->virus_dialog_open = true;

    if (page->service && !page->screenshot_mode) {
        char verr[192] = { 0 };
        if (!disk_service_request_virus_scan(page->service, page->virus_volume_root, verr, sizeof verr)) {
            snprintf(page->virus_report.error, sizeof page->virus_report.error, "%s", verr);
            page->virus_scan_loaded = true;
        }
    }
}

static void select_volume_for_free_space_wipe(disk_page_state *page, const char *root_path) {
    if (!page || !root_path || !root_path[0]) return;
    page->wipe_scope = DISK_WIPE_SCOPE_FREE_SPACE;
    snprintf(page->wipe_selected_volume, sizeof page->wipe_selected_volume, "%s", root_path);
    page->active_tab = DISK_TAB_WIPER;
}

static cui_tone category_tone(disk_category cat) {
    switch (cat) {
    case DISK_CAT_EXTERNAL_DRIVE: return CUI_TONE_INFO;
    case DISK_CAT_USB_REMOVABLE:  return CUI_TONE_ACCENT;
    case DISK_CAT_VIRTUAL:        return CUI_TONE_NEUTRAL;
    case DISK_CAT_INTERNAL:
    default:                      return CUI_TONE_NEUTRAL;
    }
}

static const char *category_icon(disk_category cat) {
    switch (cat) {
    case DISK_CAT_EXTERNAL_DRIVE: return CUI_ICON_SERVER;
    case DISK_CAT_USB_REMOVABLE:  return CUI_ICON_ARCHIVE;
    case DISK_CAT_VIRTUAL:        return CUI_ICON_LAYERS;
    case DISK_CAT_INTERNAL:
    default:                      return CUI_ICON_DATABASE;
    }
}

static cui_tone usage_tone(float used_pct) {
    if (used_pct >= 90.0f) return CUI_TONE_DANGER;
    if (used_pct >= 78.0f) return CUI_TONE_WARNING;
    return CUI_TONE_ACCENT;
}

static bool drive_matches_filter(const disk_drive_info *d, const char *query, int cat_filter) {
    if (!d) return false;
    if (cat_filter > 0 && (int)d->category != (cat_filter - 1)) return false;
    if (!query || !query[0]) return true;

    char disk_num[32];
    snprintf(disk_num, sizeof disk_num, "Disk %d", d->disk_index);
    if (winkit_str_contains_ci(d->model, query) ||
        winkit_str_contains_ci(d->vendor, query) ||
        winkit_str_contains_ci(d->bus_type, query) ||
        winkit_str_contains_ci(d->media_type, query) ||
        winkit_str_contains_ci(d->serial, query) ||
        winkit_str_contains_ci(d->device_path, query) ||
        winkit_str_contains_ci(d->drive_letters, query) ||
        winkit_str_contains_ci(disk_category_label(d->category), query) ||
        winkit_str_contains_ci(disk_part_style_label(d->part_style), query) ||
        winkit_str_contains_ci(disk_num, query)) {
        return true;
    }
    for (size_t i = 0; i < d->volume_count; ++i) {
        if (winkit_str_contains_ci(d->volumes[i].root_path, query) ||
            winkit_str_contains_ci(d->volumes[i].label, query) ||
            winkit_str_contains_ci(d->volumes[i].filesystem, query)) {
            return true;
        }
    }
    return false;
}

static void draw_kv_row(cui_ctx *ui, const char *label, const char *value, bool mono) {
    cui_row(ui, .width = CUI_FILL, .gap = 10, .align = CUI_ALIGN_START) {
        cui_text(ui, label, .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED, .width = CUI_PX(116));
        cui_text(ui, (value && value[0]) ? value : "—",
                 .font = mono ? CUI_FONT_MONO : CUI_FONT_BODY,
                 .size = mono ? 11.0f : 12.0f,
                 .color = (value && value[0]) ? CUI_COLOR_FOREGROUND : CUI_COLOR_TEXT_MUTED,
                 .selectable = true,
                 .width = CUI_FILL);
    }
}

/* ---------------- Service Sync ---------------- */

static void sync_service_state(disk_page_state *page, cui_ctx *ui, app_chrome *chrome,
                               bool active_view) {
    if (!page || !page->service) return;

    if (active_view && !page->initial_scan_started) {
        page->initial_scan_started = true;
        if (page->screenshot_mode) {
            disk_service_scan_sync(page->service);
        } else {
            disk_service_request_scan(page->service);
        }
    }

    disk_service_get_status(page->service, &page->status);

    if (page->status.generation != page->synced_generation) {
        page->synced_generation = page->status.generation;
        disk_service_copy_inventory(page->service, &page->inventory);
        reconcile_wiper_selection(page);
    }

    if (page->status.virus_generation != page->synced_virus_gen) {
        page->synced_virus_gen = page->status.virus_generation;
        disk_service_copy_virus_report(page->service, &page->virus_report);
        sync_virus_selection_buf(page);
        page->virus_scan_loaded = true;
    }

    if (page->status.defender_generation != page->synced_defender_gen) {
        page->synced_defender_gen = page->status.defender_generation;
        page->has_defender_result = disk_service_copy_defender_result(page->service, &page->defender_result);
    }

    disk_service_event ev;
    while (disk_service_pop_event(page->service, &ev)) {
        if (ev.is_virus_clean) {
            page->has_virus_clean_msg = true;
            page->virus_clean_ok = ev.succeeded;
            snprintf(page->virus_clean_msg, sizeof page->virus_clean_msg, "%s",
                     ev.summary[0] ? ev.summary : ev.error);
            if (chrome && ui) {
                app_chrome_notify(chrome, ui,
                                  ev.summary[0] ? ev.summary : (ev.error[0] ? ev.error : "USB clean finished."),
                                  ev.succeeded ? CUI_TONE_SUCCESS : CUI_TONE_WARNING);
            }
        } else if (ev.is_wipe || ev.is_fix) {
            page->has_last_result = true;
            page->last_result_is_fix = ev.is_fix;
            page->last_result_ok = ev.succeeded;
            page->last_result_cancelled = ev.cancelled;
            snprintf(page->last_result_summary, sizeof page->last_result_summary, "%s", ev.summary);
            snprintf(page->last_result_error, sizeof page->last_result_error, "%s", ev.error);
            if (chrome && ui) {
                if (ev.succeeded) {
                    app_chrome_notify(chrome, ui, ev.summary,
                                      ev.error[0] ? CUI_TONE_WARNING : CUI_TONE_SUCCESS);
                } else if (ev.cancelled) {
                    app_chrome_notify(chrome, ui, ev.summary, CUI_TONE_WARNING);
                } else {
                    char msg[280];
                    snprintf(msg, sizeof msg, "%s failed: %s",
                             ev.is_fix ? "Fix capacity" : "Wipe",
                             ev.error[0] ? ev.error : "See log for details.");
                    app_chrome_notify(chrome, ui, msg, CUI_TONE_DANGER);
                }
            }
        }
    }

    if (ui && disk_service_is_busy(page->service)) {
        cui_request_wakeup(ui, 0.08f);
    }
}

/* ---------------- Lifecycle ---------------- */

void disk_page_init(disk_page_state *page, bool screenshot_mode) {
    if (!page) return;
    memset(page, 0, sizeof *page);
    page->screenshot_mode = screenshot_mode;
    page->inspector_disk_index = -1;
    page->fix_disk_index = -1;
    page->virus_disk_index = -1;
    page->wipe_selected_disk_index = -1;
    page->wipe_scope = DISK_WIPE_SCOPE_ENTIRE_DRIVE;
    page->wipe_method = DISK_WIPE_RANDOM_1PASS;
    page->wipe_verify = true;
    page->wipe_format_after = false;
    page->wipe_format_fs = DISK_FS_EXFAT;
    page->wipe_format_part_style = 0;
    snprintf(page->wipe_format_label, sizeof page->wipe_format_label, "WIPED");
    page->wipe_scrub_filenames = true;

    disk_inventory_init(&page->inventory);
    disk_virus_report_init(&page->virus_report);
    page->service = disk_service_create();
    if (page->service) {
        disk_service_get_status(page->service, &page->status);
    }
}

void disk_page_set_navigator(disk_page_state *page,
                             void (*fn)(cui_ctx *ui, const char *slug, void *user),
                             void *user) {
    if (!page) return;
    page->on_navigate = fn;
    page->on_navigate_user = user;
}

void disk_page_shutdown(disk_page_state *page) {
    if (!page) return;
    if (page->service) {
        disk_service_destroy(page->service);
        page->service = NULL;
    }
    free(page->virus_selected);
    page->virus_selected = NULL;
    page->virus_selected_cap = 0;
    disk_virus_report_free(&page->virus_report);
    disk_inventory_free(&page->inventory);
}

void disk_page_tick_background(disk_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    sync_service_state(page, ui, chrome, false);
}

void disk_page_focus_search(disk_page_state *page) {
    if (page) {
        page->active_tab = DISK_TAB_DRIVES;
        page->focus_search_pending = true;
    }
}

const char *disk_page_sidebar_badge(disk_page_state *page) {
    if (!page) return NULL;
    if (page->status.fix_active) {
        snprintf(page->badge_buf, sizeof page->badge_buf, "Fix");
        return page->badge_buf;
    }
    if (page->status.wipe_active) {
        int pct = (int)(page->status.overall_progress * 100.0f + 0.5f);
        if (pct < 0) pct = 0;
        if (pct > 100) pct = 100;
        snprintf(page->badge_buf, sizeof page->badge_buf, "%d%%", pct);
        return page->badge_buf;
    }
    return NULL;
}

/* ---------------- Active Wipe / Fix Progress Bar ---------------- */

static void draw_active_wipe_banner(disk_page_state *page, cui_ctx *ui, float pad_x) {
    if (!page->status.wipe_active && !page->status.fix_active) return;

    bool is_fix = page->status.fix_active;
    cui_color border_col = is_fix ? CUI_COLOR_INFO
        : (page->status.wipe_scope == DISK_WIPE_SCOPE_ENTIRE_DRIVE ? CUI_COLOR_DANGER : CUI_COLOR_WARNING);
    cui_tone bar_tone = is_fix ? CUI_TONE_INFO
        : (page->status.wipe_scope == DISK_WIPE_SCOPE_ENTIRE_DRIVE ? CUI_TONE_DANGER : CUI_TONE_WARNING);

    char done_s[32], total_s[32], spd_s[32], eta_s[32];
    winkit_format_bytes(page->status.overall_bytes_done, WINKIT_BYTES_DEFAULT, done_s, sizeof done_s);
    winkit_format_bytes(page->status.overall_bytes_total, WINKIT_BYTES_DEFAULT, total_s, sizeof total_s);
    disk_format_speed(page->status.speed_bps, spd_s, sizeof spd_s);
    disk_format_eta(page->status.eta_seconds, eta_s, sizeof eta_s);

    cui_box(ui, .width = CUI_FILL, .pad_x = pad_x, .pad_top = 10) {
        cui_card(ui, .pad = 12, .gap = 8, .border_color = border_col) {
            cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
                cui_spinner(ui, 15);
                char title[240];
                snprintf(title, sizeof title, "%s %s",
                         is_fix ? "Restoring Full Capacity —" : "Wiping",
                         page->status.wipe_target_label[0] ? page->status.wipe_target_label : "Drive");
                cui_text(ui, title, .font = CUI_FONT_MEDIUM, .size = 13);
                if (page->status.wipe_phase[0]) {
                    cui_badge(ui, page->status.wipe_phase, .tone = bar_tone, .size = CUI_SIZE_SM);
                }
                cui_spacer(ui);
                if (!is_fix) {
                    if (cui_button(ui, page->status.wipe_cancelling ? "Cancelling…" : "Cancel Wipe",
                                   .icon = CUI_ICON_X, .variant = CUI_BUTTON_DANGER,
                                   .size = CUI_SIZE_SM, .disabled = page->status.wipe_cancelling)) {
                        disk_service_cancel_wipe(page->service);
                    }
                }
            }

            bool indet = is_fix || (page->status.overall_bytes_total == 0);
            cui_progress(ui, page->status.overall_progress,
                         .indeterminate = indet,
                         .tone = bar_tone,
                         .height = 7.0f, .width = CUI_FILL);

            cui_row(ui, .width = CUI_FILL, .gap = 12, .align = CUI_ALIGN_CENTER, .wrap = true) {
                char meta[192];
                if (!indet) {
                    snprintf(meta, sizeof meta, "%.1f%% · %s / %s · Speed: %s · ETA: %s",
                             (double)(page->status.overall_progress * 100.0f),
                             done_s, total_s, spd_s, eta_s);
                } else {
                    snprintf(meta, sizeof meta, "%s",
                             page->status.wipe_phase[0] ? page->status.wipe_phase : "Working on drive…");
                }
                cui_text(ui, meta, .size = 11.5f, .color = CUI_COLOR_TEXT_SECONDARY, .tabular = true);
            }
        }
    }
}

/* ---------------- Tab 0: Drives & Storage ---------------- */

static void draw_drives_summary(disk_page_state *page, cui_ctx *ui, bool narrow) {
    const disk_inventory *inv = &page->inventory;
    size_t internal_cnt = 0, external_cnt = 0, usb_cnt = 0, virtual_cnt = 0;
    uint64_t total_bytes = 0, ext_bytes = 0;

    for (size_t i = 0; i < inv->drive_count; ++i) {
        const disk_drive_info *d = &inv->drives[i];
        total_bytes += d->size_bytes;
        switch (d->category) {
        case DISK_CAT_INTERNAL:       internal_cnt++; break;
        case DISK_CAT_EXTERNAL_DRIVE: external_cnt++; ext_bytes += d->size_bytes; break;
        case DISK_CAT_USB_REMOVABLE:  usb_cnt++; ext_bytes += d->size_bytes; break;
        case DISK_CAT_VIRTUAL:        virtual_cnt++; break;
        default: break;
        }
    }
    size_t ext_total_cnt = external_cnt + usb_cnt;
    char total_sz[32], ext_sz[32];
    winkit_format_bytes(total_bytes, WINKIT_BYTES_DECIMAL_DISK, total_sz, sizeof total_sz);
    winkit_format_bytes(ext_bytes, WINKIT_BYTES_DECIMAL_DISK, ext_sz, sizeof ext_sz);

    if (narrow) {
        cui_card(ui, .pad = 10, .gap = 6) {
            cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER, .wrap = true) {
                char b1[48], b2[48], b3[48];
                snprintf(b1, sizeof b1, "%zu Drive%s", inv->drive_count, inv->drive_count == 1 ? "" : "s");
                cui_badge(ui, b1, .icon = CUI_ICON_DATABASE, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                snprintf(b2, sizeof b2, "%zu External / USB", ext_total_cnt);
                cui_badge(ui, b2, .tone = ext_total_cnt > 0 ? CUI_TONE_ACCENT : CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                snprintf(b3, sizeof b3, "%s total", total_sz);
                cui_badge(ui, b3, .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
            }
        }
        return;
    }

    cui_box(ui, .dir = CUI_GRID, .columns = 3, .min_column_width = 190.0f, .gap = 10) {
        /* Card 1: All Connected Disks */
        cui_card(ui, .pad = 10, .gap = 4) {
            cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
                cui_icon(ui, CUI_ICON_DATABASE, 15, CUI_COLOR_ACCENT);
                cui_text(ui, "Physical Drives", .font = CUI_FONT_MEDIUM, .size = 13, .nowrap = true);
                cui_spacer(ui);
                if (page->status.scan_busy) cui_spinner(ui, 13);
            }
            char val[32];
            snprintf(val, sizeof val, "%zu", inv->drive_count);
            cui_text(ui, page->status.scan_loaded ? val : "Scanning…",
                     .font = CUI_FONT_DISPLAY, .size = 20, .tabular = true, .nowrap = true);
            char meta[96];
            snprintf(meta, sizeof meta, "%zu Internal · %zu External · %zu USB%s",
                     internal_cnt, external_cnt, usb_cnt,
                     virtual_cnt > 0 ? " + Virtual" : "");
            cui_text(ui, meta, .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
        }

        /* Card 2: External & USB Drives */
        cui_card(ui, .pad = 10, .gap = 4) {
            cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
                cui_icon(ui, CUI_ICON_ARCHIVE, 15, ext_total_cnt > 0 ? CUI_COLOR_INFO : CUI_COLOR_TEXT_MUTED);
                cui_text(ui, "External & USB", .font = CUI_FONT_MEDIUM, .size = 13, .nowrap = true);
            }
            char val[48];
            snprintf(val, sizeof val, "%zu Connected", ext_total_cnt);
            cui_text(ui, page->status.scan_loaded ? val : "—",
                     .font = CUI_FONT_DISPLAY, .size = 20, .tabular = true, .nowrap = true);
            char meta[96];
            if (ext_total_cnt > 0) {
                snprintf(meta, sizeof meta, "%s external capacity", ext_sz);
            } else {
                snprintf(meta, sizeof meta, "Plug in a USB or external disk & Refresh.");
            }
            cui_text(ui, meta, .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
        }

        /* Card 3: Total Capacity & Volumes */
        cui_card(ui, .pad = 10, .gap = 4) {
            cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
                cui_icon(ui, CUI_ICON_SERVER, 15, CUI_COLOR_TEXT_SECONDARY);
                cui_text(ui, "Total Capacity", .font = CUI_FONT_MEDIUM, .size = 13, .nowrap = true);
            }
            cui_text(ui, page->status.scan_loaded ? total_sz : "—",
                     .font = CUI_FONT_DISPLAY, .size = 20, .tabular = true, .nowrap = true);
            char meta[96];
            snprintf(meta, sizeof meta, "%zu mounted volume%s detected",
                     inv->volume_count, inv->volume_count == 1 ? "" : "s");
            cui_text(ui, meta, .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
        }
    }
}

static void draw_drive_card(disk_page_state *page, cui_ctx *ui, app_chrome *chrome,
                            const disk_drive_info *d, bool narrow) {
    char cap_s[32];
    winkit_format_bytes(d->size_bytes, WINKIT_BYTES_DECIMAL_DISK, cap_s, sizeof cap_s);
    char wipe_guard_reason[192] = { 0 };
    bool can_full_wipe = disk_can_wipe_entire_disk(d, page->inventory.system_disk_index,
                                                   wipe_guard_reason, sizeof wipe_guard_reason);
    bool busy = disk_op_busy(page);
    uint64_t missing_bytes = 0;
    bool cap_issue = disk_has_capacity_issue(d, &missing_bytes);
    bool show_fix_btn = can_full_wipe &&
        (d->category == DISK_CAT_USB_REMOVABLE || d->category == DISK_CAT_EXTERNAL_DRIVE || cap_issue);

    cui_push_id_int(ui, d->disk_index);
    cui_card(ui, .pad = 14, .gap = 10) {
        /* Top row: Icon, Model, Badges, Capacity */
        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
            cui_icon(ui, category_icon(d->category), 17,
                     d->is_system_disk ? CUI_COLOR_SUCCESS
                     : (d->category == DISK_CAT_USB_REMOVABLE || d->category == DISK_CAT_EXTERNAL_DRIVE)
                         ? CUI_COLOR_ACCENT : CUI_COLOR_TEXT_SECONDARY);

            char title[200];
            snprintf(title, sizeof title, "Disk %d — %s", d->disk_index, d->model);
            cui_text(ui, title, .font = CUI_FONT_MEDIUM, .size = 13.5f);

            cui_badge(ui, disk_category_label(d->category),
                      .tone = category_tone(d->category), .size = CUI_SIZE_SM);

            char bus_media[64];
            if (d->bus_type[0] && d->media_type[0] && !winkit_str_contains_ci(d->media_type, d->bus_type)) {
                snprintf(bus_media, sizeof bus_media, "%s · %s", d->bus_type, d->media_type);
            } else {
                snprintf(bus_media, sizeof bus_media, "%s", d->media_type[0] ? d->media_type : d->bus_type);
            }
            cui_badge(ui, bus_media, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);

            if (d->is_system_disk) {
                cui_badge(ui, "System Disk", .icon = CUI_ICON_SHIELD,
                          .tone = CUI_TONE_SUCCESS, .size = CUI_SIZE_SM);
            }
            if (d->is_read_only) {
                cui_badge(ui, "Read-Only", .icon = CUI_ICON_LOCK,
                          .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
            }
            if (d->is_offline) {
                cui_badge(ui, "Offline", .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
            }
            if (d->part_style == DISK_PART_RAW || (d->volume_count == 0 && d->partition_count == 0 && d->size_bytes > 0)) {
                cui_badge(ui, "Unallocated / RAW", .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
            } else if (cap_issue) {
                cui_badge(ui, missing_bytes > (32ULL * 1024ULL * 1024ULL) ? "Reduced Capacity" : "Split Partitions",
                          .icon = CUI_ICON_TRIANGLE_ALERT,
                          .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
            }

            cui_spacer(ui);
            cui_text(ui, cap_s, .font = CUI_FONT_MEDIUM, .size = 14, .tabular = true, .nowrap = true);
        }

        /* Technical metadata line */
        {
            char meta[256];
            char sn_part[128] = "";
            char part_part[64] = "";
            if (d->serial[0]) snprintf(sn_part, sizeof sn_part, " · S/N: %s", d->serial);
            if (d->part_style != DISK_PART_UNKNOWN) {
                snprintf(part_part, sizeof part_part, " · %s", disk_part_style_label(d->part_style));
            }
            snprintf(meta, sizeof meta, "%s%s · %u B/sector%s%s",
                     d->device_path, part_part, (unsigned)d->sector_size, sn_part,
                     d->trim_enabled ? " · TRIM" : "");
            cui_text(ui, meta, .font = CUI_FONT_MONO, .size = 11,
                     .color = CUI_COLOR_TEXT_MUTED);
        }

        /* Mounted volumes belonging to this physical disk */
        if (d->volume_count > 0) {
            cui_column(ui, .width = CUI_FILL, .gap = 6, .pad = 10, .radius = 8,
                       .bg = CUI_COLOR_SURFACE_MUTED) {
                for (size_t vi = 0; vi < d->volume_count; ++vi) {
                    const disk_volume_info *v = &d->volumes[vi];
                    char used_s[32], tot_s[32], free_s[32], stats[128];
                    winkit_format_bytes(v->used_bytes, WINKIT_BYTES_DEFAULT, used_s, sizeof used_s);
                    winkit_format_bytes(v->total_bytes, WINKIT_BYTES_DEFAULT, tot_s, sizeof tot_s);
                    winkit_format_bytes(v->free_bytes, WINKIT_BYTES_DEFAULT, free_s, sizeof free_s);
                    snprintf(stats, sizeof stats, "%s / %s (%s free)", used_s, tot_s, free_s);

                    cui_push_id_int(ui, (int)vi);
                    cui_column(ui, .width = CUI_FILL, .gap = 4) {
                        cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER, .wrap = narrow) {
                            cui_badge(ui, v->root_path,
                                      .tone = v->is_system_volume ? CUI_TONE_ACCENT : CUI_TONE_NEUTRAL,
                                      .size = CUI_SIZE_SM);
                            cui_text(ui, v->label[0] ? v->label : "Local Volume",
                                     .font = CUI_FONT_MEDIUM, .size = 12, .nowrap = true);
                            if (v->filesystem[0]) {
                                cui_text(ui, v->filesystem, .font = CUI_FONT_MONO, .size = 10.5f,
                                         .color = CUI_COLOR_TEXT_MUTED);
                            }
                            cui_spacer(ui);
                            cui_text(ui, stats, .size = 11.5f, .color = CUI_COLOR_TEXT_SECONDARY,
                                     .tabular = true, .nowrap = true);
                            if (cui_icon_button(ui, CUI_ICON_FOLDER_OPEN, .size = CUI_SIZE_SM,
                                                .tooltip = "Open volume in File Explorer")) {
                                if (!disk_open_in_explorer(v->root_path) && chrome) {
                                    app_chrome_notify(chrome, ui, "Could not open volume in Explorer.", CUI_TONE_WARNING);
                                }
                            }
                            if (cui_icon_button(ui, CUI_ICON_SPARKLES, .size = CUI_SIZE_SM,
                                                .disabled = busy || v->is_read_only,
                                                .tooltip = "Shred deleted free space on this volume")) {
                                select_volume_for_free_space_wipe(page, v->root_path);
                            }
                        }
                        cui_progress(ui, v->used_percent / 100.0f,
                                     .tone = usage_tone(v->used_percent),
                                     .height = 5.0f, .width = CUI_FILL);
                    }
                    cui_pop_id(ui);
                }
            }
        } else {
            cui_box(ui, .width = CUI_FILL, .pad_x = 10, .pad_y = 6, .radius = 8,
                    .bg = CUI_COLOR_SURFACE_MUTED) {
                cui_text(ui, "No mounted drive letters (unallocated, RAW, or hidden partitions only).",
                         .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED);
            }
        }

        /* Capacity recovery hint when drive shows less than full physical space or split partitions */
        if (cap_issue && can_full_wipe) {
            uint64_t mounted_bytes = 0;
            for (size_t vi = 0; vi < d->volume_count; ++vi) mounted_bytes += d->volumes[vi].total_bytes;
            char hint[240];
            if (missing_bytes > (32ULL * 1024ULL * 1024ULL)) {
                char mnt_s[32], miss_s[32];
                winkit_format_bytes(mounted_bytes, WINKIT_BYTES_DEFAULT, mnt_s, sizeof mnt_s);
                winkit_format_bytes(missing_bytes, WINKIT_BYTES_DEFAULT, miss_s, sizeof miss_s);
                snprintf(hint, sizeof hint,
                         "Only %s of %s is usable in Windows (%s hidden or unallocated). Click Fix Capacity to reset partitions and restore full space.",
                         mounted_bytes > 0 ? mnt_s : "0 B", cap_s, miss_s);
            } else {
                snprintf(hint, sizeof hint,
                         "This drive is split into multiple partitions. Click Fix Capacity to combine into a single full-capacity partition.");
            }
            cui_row(ui, .width = CUI_FILL, .pad_x = 10, .pad_y = 6, .gap = 8, .radius = 8,
                    .bg = CUI_COLOR_SURFACE_MUTED, .align = CUI_ALIGN_CENTER) {
                cui_icon(ui, CUI_ICON_TRIANGLE_ALERT, 14, CUI_COLOR_WARNING);
                cui_text(ui, hint, .size = 11.5f, .color = CUI_COLOR_TEXT_SECONDARY, .width = CUI_FILL);
            }
        }

        /* Action footer row */
        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
            if (cui_button(ui, "Inspect", .icon = CUI_ICON_INFO,
                           .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM)) {
                page->inspector_disk_index = d->disk_index;
                page->inspector_open = true;
            }
            if (d->can_eject) {
                if (cui_button(ui, "Safely Eject", .icon = CUI_ICON_LOG_OUT,
                               .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                               .disabled = busy,
                               .tooltip = "Safely eject this external / USB drive")) {
                    char ej_err[256] = { 0 };
                    if (disk_service_eject_disk(page->service, d->disk_index, d->pnp_instance_id,
                                                ej_err, sizeof ej_err)) {
                        if (chrome) {
                            char ok_msg[192];
                            snprintf(ok_msg, sizeof ok_msg, "Safe to remove Disk %d (%s).", d->disk_index, d->model);
                            app_chrome_notify(chrome, ui, ok_msg, CUI_TONE_SUCCESS);
                        }
                    } else if (chrome) {
                        app_chrome_notify(chrome, ui, ej_err[0] ? ej_err : "Could not eject drive.", CUI_TONE_WARNING);
                    }
                }
            }

            cui_spacer(ui);

            if (!d->is_system_disk && d->volume_count > 0 &&
                (d->category == DISK_CAT_USB_REMOVABLE || d->category == DISK_CAT_EXTERNAL_DRIVE)) {
                if (cui_button(ui, "Clean Viruses…", .icon = CUI_ICON_SHIELD,
                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                               .disabled = busy,
                               .tooltip = "Scan for USB shortcut/autorun viruses, unhide hidden files, or run Microsoft Defender")) {
                    open_virus_cleaner_dialog(page, d);
                }
            }

            if (show_fix_btn) {
                if (cui_button(ui, cap_issue ? "Fix Capacity…" : "Fix / Format…",
                               .icon = CUI_ICON_ROTATE_CCW,
                               .variant = cap_issue ? CUI_BUTTON_PRIMARY : CUI_BUTTON_SECONDARY,
                               .size = CUI_SIZE_SM,
                               .disabled = busy,
                               .tooltip = "Remove all partitions, restore full physical capacity, and quick-format this drive")) {
                    open_fix_capacity_dialog(page, d);
                }
            }

            if (d->volume_count > 0) {
                if (cui_button(ui, "Wipe Free Space", .icon = CUI_ICON_SPARKLES,
                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                               .disabled = busy,
                               .tooltip = "Overwrite deleted files in free space without losing existing data")) {
                    select_volume_for_free_space_wipe(page, d->volumes[0].root_path);
                }
            }

            if (cui_button(ui, "Wipe Drive…", .icon = CUI_ICON_TRASH_2,
                           .variant = can_full_wipe ? CUI_BUTTON_DANGER : CUI_BUTTON_SECONDARY,
                           .size = CUI_SIZE_SM,
                           .disabled = !can_full_wipe || busy,
                           .tooltip = can_full_wipe
                               ? "Permanently overwrite all sectors on this drive (irreversible)"
                               : wipe_guard_reason)) {
                select_drive_for_wipe(page, d);
            }
        }
    }
    cui_pop_id(ui);
}

static void draw_drives_tab(disk_page_state *page, cui_ctx *ui, app_chrome *chrome,
                            bool narrow, float pad_x) {
    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
               .pad_x = pad_x, .pad_top = 12, .pad_bottom = 12, .gap = 10) {
        if (page->has_last_result && page->last_result_is_fix) {
            cui_tone t = page->last_result_ok ? CUI_TONE_SUCCESS : CUI_TONE_DANGER;
            const char *title = page->last_result_ok ? "Full Capacity Restored" : "Fix Capacity Failed";
            const char *desc = page->last_result_summary[0]
                ? page->last_result_summary : page->last_result_error;
            if (!cui_alert(ui, title, .description = desc, .tone = t, .dismissible = true)) {
                page->has_last_result = false;
            }
        }

        draw_drives_summary(page, ui, narrow);

        /* Search + Category filter toolbar */
        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
            cui_box(ui, .width = CUI_FILL, .min_width = 180.0f) {
                cui_search(ui, "disk-search", page->filter, sizeof page->filter,
                           .placeholder = "Search drives, USB, letters, serials…",
                           .size = CUI_SIZE_SM, .width = CUI_FILL);
                if (page->focus_search_pending) {
                    page->focus_search_pending = false;
                    cui_set_focus(ui, cui_make_id(ui, "disk-search"));
                }
            }
            static const char *const cat_labels[] = {
                "All", "Internal", "External", "USB / Removable", "Virtual"
            };
            if (narrow) {
                cui_select(ui, "disk-cat-sel", cat_labels, 5, &page->category_filter,
                           .width = CUI_PX(165));
            } else {
                cui_segmented(ui, "disk-cat-seg", cat_labels, 5, &page->category_filter,
                              .size = CUI_SIZE_SM);
            }
        }

        /* Drive cards list */
        cui_scroll(ui, .id = "disk-drives-scroll", .width = CUI_FILL, .height = CUI_FILL, .gap = 10) {
            if (!page->status.scan_loaded && page->status.scan_busy) {
                cui_column(ui, .width = CUI_FILL, .height = CUI_PX(220),
                           .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER, .gap = 10) {
                    cui_spinner(ui, 24);
                    cui_muted(ui, "Scanning internal, external, and USB drives…");
                }
            } else {
                size_t shown = 0;
                for (size_t i = 0; i < page->inventory.drive_count; ++i) {
                    const disk_drive_info *d = &page->inventory.drives[i];
                    if (!drive_matches_filter(d, page->filter, page->category_filter)) continue;
                    draw_drive_card(page, ui, chrome, d, narrow);
                    shown++;
                }
                if (shown == 0) {
                    const char *empty_title = (page->filter[0] || page->category_filter > 0)
                        ? "No matching drives" : "No physical drives detected";
                    const char *empty_desc = (page->category_filter == 2 || page->category_filter == 3)
                        ? "No external hard drives or USB devices detected. Plug in a drive and click Refresh."
                        : "Clear the filter or click Refresh to re-scan connected storage.";
                    cui_empty_state(ui, empty_title, .icon = CUI_ICON_DATABASE, .description = empty_desc);
                }
            }
        }
    }
}

/* ---------------- Drive Inspector Slide-Over Sheet ---------------- */

static void draw_inspector_sheet(disk_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    if (!page->inspector_open) return;
    const disk_drive_info *d = find_drive_by_index(&page->inventory, page->inspector_disk_index);
    char title[192];
    if (d) snprintf(title, sizeof title, "Disk %d — %s", d->disk_index, d->model);
    else snprintf(title, sizeof title, "Drive Details");

    float sheet_w = narrow ? 310.0f : 440.0f;
    cui_sheet(ui, title, &page->inspector_open, .side = CUI_SIDE_RIGHT, .size = sheet_w) {
        cui_id_scope(ui, "disk-inspector") {
            if (!d) {
                cui_empty_state(ui, "Drive disconnected",
                                .icon = CUI_ICON_DATABASE,
                                .description = "This drive is no longer present. Click Refresh to update.");
            } else {
                cui_scroll(ui, .id = "disk-insp-scroll", .width = CUI_FILL, .height = CUI_FILL, .gap = 12) {
                    cui_row(ui, .width = CUI_FILL, .gap = 6, .wrap = true) {
                        cui_badge(ui, disk_category_label(d->category),
                                  .tone = category_tone(d->category), .size = CUI_SIZE_SM);
                        cui_badge(ui, d->media_type, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                        if (d->is_system_disk) {
                            cui_badge(ui, "System Protected", .icon = CUI_ICON_SHIELD,
                                      .tone = CUI_TONE_SUCCESS, .size = CUI_SIZE_SM);
                        }
                        if (d->is_read_only) {
                            cui_badge(ui, "Read-Only", .icon = CUI_ICON_LOCK,
                                      .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
                        }
                    }

                    cui_card(ui, .pad = 12, .gap = 6) {
                        cui_text(ui, "Hardware & Geometry", .font = CUI_FONT_MEDIUM, .size = 12.5f);
                        cui_separator(ui);
                        char cap_dec[32], cap_bin[32], cap_line[96], sec_s[32], part_s[32];
                        winkit_format_bytes(d->size_bytes, WINKIT_BYTES_DECIMAL_DISK, cap_dec, sizeof cap_dec);
                        winkit_format_bytes(d->size_bytes, WINKIT_BYTES_DEFAULT, cap_bin, sizeof cap_bin);
                        snprintf(cap_line, sizeof cap_line, "%s (%s)", cap_dec, cap_bin);
                        snprintf(sec_s, sizeof sec_s, "%u bytes", (unsigned)d->sector_size);
                        snprintf(part_s, sizeof part_s, "%u", (unsigned)d->partition_count);

                        draw_kv_row(ui, "Device Path", d->device_path, true);
                        draw_kv_row(ui, "Model", d->model, false);
                        if (d->vendor[0]) draw_kv_row(ui, "Vendor", d->vendor, false);
                        draw_kv_row(ui, "Serial Number", d->serial, true);
                        draw_kv_row(ui, "Firmware", d->firmware, true);
                        draw_kv_row(ui, "Interface / Bus", d->bus_type, false);
                        draw_kv_row(ui, "Media Type", d->media_type, false);
                        draw_kv_row(ui, "Removable", d->is_removable ? "Yes (Removable Media)" : "No (Fixed Media)", false);
                        draw_kv_row(ui, "Capacity", cap_line, true);
                        draw_kv_row(ui, "Sector Size", sec_s, true);
                        draw_kv_row(ui, "Partition Style", disk_part_style_label(d->part_style), false);
                        if (d->partition_count > 0) draw_kv_row(ui, "Partitions", part_s, true);
                        draw_kv_row(ui, "TRIM Support", d->trim_enabled ? "Supported" : "No / Unknown", false);
                        draw_kv_row(ui, "Write Protection", d->is_read_only ? "Read-Only" : "Writable", false);
                        if (d->pnp_instance_id[0]) draw_kv_row(ui, "PnP Device ID", d->pnp_instance_id, true);
                    }

                    cui_card(ui, .pad = 12, .gap = 8) {
                        cui_text(ui, "Mounted Volumes", .font = CUI_FONT_MEDIUM, .size = 12.5f);
                        cui_separator(ui);
                        if (d->volume_count == 0) {
                            cui_muted(ui, "No mounted volumes on this physical drive.");
                        } else {
                            for (size_t i = 0; i < d->volume_count; ++i) {
                                const disk_volume_info *v = &d->volumes[i];
                                char used_s[32], tot_s[32], free_s[32], line[96];
                                winkit_format_bytes(v->used_bytes, WINKIT_BYTES_DEFAULT, used_s, sizeof used_s);
                                winkit_format_bytes(v->total_bytes, WINKIT_BYTES_DEFAULT, tot_s, sizeof tot_s);
                                winkit_format_bytes(v->free_bytes, WINKIT_BYTES_DEFAULT, free_s, sizeof free_s);
                                snprintf(line, sizeof line, "%s / %s · %s free", used_s, tot_s, free_s);

                                cui_push_id_int(ui, (int)i);
                                cui_column(ui, .width = CUI_FILL, .gap = 4) {
                                    cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
                                        cui_badge(ui, v->root_path,
                                                  .tone = v->is_system_volume ? CUI_TONE_ACCENT : CUI_TONE_NEUTRAL,
                                                  .size = CUI_SIZE_SM);
                                        cui_text(ui, v->label[0] ? v->label : "Local Volume",
                                                 .font = CUI_FONT_MEDIUM, .size = 12, .width = CUI_FILL);
                                        if (v->filesystem[0]) {
                                            cui_text(ui, v->filesystem, .font = CUI_FONT_MONO, .size = 11,
                                                     .color = CUI_COLOR_TEXT_MUTED);
                                        }
                                    }
                                    cui_progress(ui, v->used_percent / 100.0f,
                                                 .tone = usage_tone(v->used_percent),
                                                 .height = 5.0f, .width = CUI_FILL);
                                    cui_text(ui, line, .size = 11, .color = CUI_COLOR_TEXT_MUTED, .tabular = true);
                                }
                                cui_pop_id(ui);
                            }
                        }
                    }

                    char guard_reason[192] = { 0 };
                    bool can_wipe = disk_can_wipe_entire_disk(d, page->inventory.system_disk_index,
                                                              guard_reason, sizeof guard_reason);
                    if (!can_wipe && guard_reason[0]) {
                        cui_alert(ui, "Full-Disk Wipe Locked",
                                  .description = guard_reason, .tone = CUI_TONE_INFO);
                    }

                    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true) {
                        bool busy = disk_op_busy(page);
                        if (d->volume_count > 0) {
                            if (cui_button(ui, "Open Explorer", .icon = CUI_ICON_FOLDER_OPEN,
                                           .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                                disk_open_in_explorer(d->volumes[0].root_path);
                            }
                            if (!d->is_system_disk) {
                                if (cui_button(ui, "Clean Viruses…", .icon = CUI_ICON_SHIELD,
                                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                                               .disabled = busy,
                                               .tooltip = "Scan for USB shortcut/autorun viruses, restore hidden files, or run Microsoft Defender")) {
                                    open_virus_cleaner_dialog(page, d);
                                    page->inspector_open = false;
                                }
                            }
                            if (cui_button(ui, "Wipe Free Space", .icon = CUI_ICON_SPARKLES,
                                           .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                                           .disabled = busy)) {
                                select_volume_for_free_space_wipe(page, d->volumes[0].root_path);
                                page->inspector_open = false;
                            }
                        }
                        if (can_wipe) {
                            if (cui_button(ui, "Fix Capacity…", .icon = CUI_ICON_ROTATE_CCW,
                                           .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM,
                                           .disabled = busy,
                                           .tooltip = "Remove all partitions, restore full capacity, and quick-format")) {
                                open_fix_capacity_dialog(page, d);
                                page->inspector_open = false;
                            }
                            if (cui_button(ui, "Open in Drive Wiper", .icon = CUI_ICON_TRASH_2,
                                           .variant = CUI_BUTTON_DANGER, .size = CUI_SIZE_SM,
                                           .disabled = busy)) {
                                select_drive_for_wipe(page, d);
                                page->inspector_open = false;
                            }
                        }
                        if (d->can_eject) {
                            if (cui_button(ui, "Safely Eject", .icon = CUI_ICON_LOG_OUT,
                                           .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                                           .disabled = busy)) {
                                char ej_err[256] = { 0 };
                                if (disk_service_eject_disk(page->service, d->disk_index, d->pnp_instance_id,
                                                            ej_err, sizeof ej_err)) {
                                    page->inspector_open = false;
                                    if (chrome) app_chrome_notify(chrome, ui, "Drive safely ejected.", CUI_TONE_SUCCESS);
                                } else if (chrome) {
                                    app_chrome_notify(chrome, ui, ej_err[0] ? ej_err : "Could not eject drive.", CUI_TONE_WARNING);
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}

/* ---------------- Fix & Restore Full Capacity Modal Dialog ---------------- */

static void draw_fix_capacity_dialog(disk_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    if (!page->fix_dialog_open) return;

    const disk_drive_info *dk = find_drive_by_index(&page->inventory, page->fix_disk_index);
    char guard_reason[192] = { 0 };
    bool eligible = dk && disk_can_wipe_entire_disk(dk, page->inventory.system_disk_index,
                                                    guard_reason, sizeof guard_reason);

    cui_dialog(ui, "Fix Drive & Restore Full Capacity", &page->fix_dialog_open,
               .width = 500, .persistent = true) {
        cui_column(ui, .width = CUI_FILL, .gap = 12) {
            if (!eligible) {
                cui_alert(ui, "Drive unavailable",
                          .description = guard_reason[0] ? guard_reason : "The selected drive is no longer eligible.",
                          .tone = CUI_TONE_WARNING);
                cui_dialog_footer(ui) {
                    if (cui_button(ui, "Close", .variant = CUI_BUTTON_SECONDARY)) {
                        page->fix_dialog_open = false;
                    }
                }
            } else {
                cui_alert(ui, "Reset Partitions & Restore Full Size",
                          .description = "Clears split, hidden, Linux/EFI, or bootable ISO partitions and stale MBR/GPT headers, then creates one clean partition spanning 100% of the drive's capacity. All existing files on this drive will be erased.",
                          .tone = CUI_TONE_WARNING, .icon = CUI_ICON_TRIANGLE_ALERT);

                if (!page->status.is_admin) {
                    cui_card(ui, .pad = 10, .gap = 8) {
                        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
                            cui_icon(ui, CUI_ICON_SHIELD, 16, CUI_COLOR_WARNING);
                            cui_text(ui, "Administrator privileges are required to reset partitions and format.",
                                     .size = 12, .width = CUI_FILL);
                            if (cui_button(ui, "Restart as Administrator", .icon = CUI_ICON_SHIELD,
                                           .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM)) {
                                if (chrome) app_chrome_relaunch_as_admin(chrome, ui, "disk-tools");
                            }
                        }
                    }
                }

                /* Target drive summary */
                cui_card(ui, .pad = 12, .gap = 5, .muted = true) {
                    char disk_lbl[192], full_s[32], mnt_s[64];
                    snprintf(disk_lbl, sizeof disk_lbl, "Disk %d — %s", dk->disk_index, dk->model);
                    winkit_format_bytes(dk->size_bytes, WINKIT_BYTES_DECIMAL_DISK, full_s, sizeof full_s);

                    uint64_t mounted_bytes = 0;
                    for (size_t i = 0; i < dk->volume_count; ++i) mounted_bytes += dk->volumes[i].total_bytes;
                    if (mounted_bytes > 0) {
                        char ms[32];
                        winkit_format_bytes(mounted_bytes, WINKIT_BYTES_DEFAULT, ms, sizeof ms);
                        snprintf(mnt_s, sizeof mnt_s, "%s (%s)", ms, dk->drive_letters);
                    } else {
                        snprintf(mnt_s, sizeof mnt_s, "0 B (RAW / Unmounted)");
                    }

                    draw_kv_row(ui, "Target Drive", disk_lbl, false);
                    draw_kv_row(ui, "Device Path", dk->device_path, true);
                    draw_kv_row(ui, "Type / Bus", disk_category_label(dk->category), false);
                    draw_kv_row(ui, "Currently Usable", mnt_s, true);
                    draw_kv_row(ui, "Full Capacity", full_s, true);
                    if (dk->serial[0]) draw_kv_row(ui, "Serial Number", dk->serial, true);
                }

                /* Format options */
                cui_column(ui, .width = CUI_FILL, .gap = 8) {
                    static const char *const fs_labels[DISK_FS_COUNT] = {
                        "exFAT (Best for USB & External)",
                        "NTFS (Windows Native)",
                        "FAT32 (Universal, <= 32 GB)",
                    };
                    static const char *const part_labels[2] = {
                        "GPT (Modern, > 2 TB)",
                        "MBR (Universal USB, <= 2 TB)",
                    };
                    cui_row(ui, .width = CUI_FILL, .gap = 10, .wrap = true, .align = CUI_ALIGN_CENTER) {
                        cui_column(ui, .width = CUI_FILL, .min_width = 180.0f, .gap = 4) {
                            cui_text(ui, "Filesystem", .size = 11.5f, .color = CUI_COLOR_TEXT_SECONDARY);
                            cui_select(ui, "fix-fmt-fs", fs_labels, DISK_FS_COUNT,
                                       &page->fix_fs, .width = CUI_FILL);
                        }
                        cui_column(ui, .width = CUI_FILL, .min_width = 180.0f, .gap = 4) {
                            cui_text(ui, "Partition Table", .size = 11.5f, .color = CUI_COLOR_TEXT_SECONDARY);
                            cui_select(ui, "fix-fmt-part", part_labels, 2,
                                       &page->fix_part_style, .width = CUI_FILL);
                        }
                    }

                    bool label_ok = disk_is_valid_volume_label(page->fix_label, (disk_format_fs)page->fix_fs);
                    bool fs_ok = disk_fs_supports_capacity((disk_format_fs)page->fix_fs, dk->size_bytes);
                    bool part_ok = disk_part_style_supports_capacity(page->fix_part_style == 0, dk->size_bytes);

                    cui_input(ui, "fix-fmt-label", page->fix_label, sizeof page->fix_label,
                              .label = "Volume Label (optional)",
                              .placeholder = "USB_DRIVE",
                              .error = !label_ok
                                  ? "Use letters, numbers, spaces, - or _ only (max 11 chars for exFAT/FAT32, 32 for NTFS)."
                                  : NULL,
                              .width = CUI_FILL);

                    if (!fs_ok) {
                        cui_text(ui, "FAT32 is limited to drives <= 32 GB on Windows. Switch to exFAT or NTFS.",
                                 .size = 11.5f, .color = CUI_COLOR_DANGER);
                    }
                    if (!part_ok) {
                        cui_text(ui, "MBR is limited to 2 TB. Select GPT to restore full capacity on this drive.",
                                 .size = 11.5f, .color = CUI_COLOR_DANGER);
                    }

                    char ack_lbl[192];
                    snprintf(ack_lbl, sizeof ack_lbl,
                             "I understand all partitions and files on Disk %d will be erased and formatted.",
                             dk->disk_index);
                    cui_checkbox(ui, ack_lbl, &page->fix_ack_checked);

                    if (page->fix_error[0]) {
                        cui_alert(ui, "Could not start capacity restore",
                                  .description = page->fix_error, .tone = CUI_TONE_DANGER);
                    }

                    bool ready = page->status.is_admin && !disk_op_busy(page) &&
                                 page->fix_ack_checked && label_ok && fs_ok && part_ok;
                    cui_dialog_footer(ui) {
                        if (cui_button(ui, "Cancel", .variant = CUI_BUTTON_GHOST)) {
                            page->fix_dialog_open = false;
                        }
                        if (cui_button(ui, "Fix & Restore Full Capacity",
                                       .icon = CUI_ICON_ROTATE_CCW,
                                       .variant = CUI_BUTTON_DANGER,
                                       .disabled = !ready)) {
                            disk_fix_request req;
                            memset(&req, 0, sizeof req);
                            req.disk_index = dk->disk_index;
                            snprintf(req.expected_model, sizeof req.expected_model, "%s", dk->model);
                            snprintf(req.expected_serial, sizeof req.expected_serial, "%s", dk->serial);
                            req.expected_size_bytes = dk->size_bytes;
                            req.format_fs = (disk_format_fs)page->fix_fs;
                            req.format_use_gpt = (page->fix_part_style == 0);
                            snprintf(req.format_label, sizeof req.format_label, "%s", page->fix_label);

                            char ferr[256] = { 0 };
                            if (disk_service_start_fix_capacity(page->service, &req, ferr, sizeof ferr)) {
                                page->has_last_result = false;
                                page->fix_dialog_open = false;
                                if (chrome) {
                                    app_chrome_notify(chrome, ui, "Resetting partitions and restoring full capacity…",
                                                      CUI_TONE_INFO);
                                }
                            } else {
                                snprintf(page->fix_error, sizeof page->fix_error, "%s",
                                         ferr[0] ? ferr : "Could not start capacity fix.");
                            }
                        }
                    }
                }
            }
        }
    }
}

/* ---------------- USB Virus Cleaner Modal Dialog ---------------- */

static void draw_virus_cleaner_dialog(disk_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    if (!page->virus_dialog_open) return;

    const disk_drive_info *dk = find_drive_by_index(&page->inventory, page->virus_disk_index);
    bool scan_busy = page->status.virus_scan_busy;
    bool clean_busy = page->status.virus_clean_busy;
    bool def_busy = page->status.defender_busy;

    char title[192];
    if (dk) snprintf(title, sizeof title, "USB Virus Cleaner — Disk %d (%s)", dk->disk_index, dk->model);
    else snprintf(title, sizeof title, "USB Virus Cleaner");

    cui_dialog(ui, title, &page->virus_dialog_open, .width = 600) {
        cui_column(ui, .width = CUI_FILL, .gap = 10) {
            cui_alert(ui, "Clean Common USB Viruses & Restore Hidden Files",
                      .description = "Detects autorun.inf worms, malicious .lnk shortcut viruses, fake folder-clone executables, double-extension disguises, and root script droppers. Hidden user files and folders are only unhidden (never deleted).",
                      .tone = CUI_TONE_INFO, .icon = CUI_ICON_SHIELD);

            /* Volume selector + Rescan + Microsoft Defender Scan */
            cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
                if (dk && dk->volume_count > 1) {
                    const char *vol_labels[DISK_MAX_VOLUMES_PER_DISK];
                    char vol_bufs[DISK_MAX_VOLUMES_PER_DISK][64];
                    int cur_v = 0;
                    for (size_t i = 0; i < dk->volume_count; ++i) {
                        snprintf(vol_bufs[i], sizeof vol_bufs[i], "%s (%s)",
                                 dk->volumes[i].root_path,
                                 dk->volumes[i].label[0] ? dk->volumes[i].label : "Volume");
                        vol_labels[i] = vol_bufs[i];
                        if (winkit_str_eq_ci(dk->volumes[i].root_path, page->virus_volume_root)) cur_v = (int)i;
                    }
                    if (cui_select(ui, "virus-vol-sel", vol_labels, (int)dk->volume_count, &cur_v,
                                   .width = CUI_PX(210))) {
                        if (cur_v >= 0 && (size_t)cur_v < dk->volume_count) {
                            snprintf(page->virus_volume_root, sizeof page->virus_volume_root,
                                     "%s", dk->volumes[cur_v].root_path);
                            page->virus_scan_loaded = false;
                            page->has_virus_clean_msg = false;
                            if (page->service) {
                                disk_service_request_virus_scan(page->service, page->virus_volume_root, NULL, 0);
                            }
                        }
                    }
                } else {
                    cui_badge(ui, page->virus_volume_root[0] ? page->virus_volume_root : "—",
                              .tone = CUI_TONE_ACCENT, .size = CUI_SIZE_SM);
                    if (dk && dk->volume_count > 0 && dk->volumes[0].label[0]) {
                        cui_text(ui, dk->volumes[0].label, .font = CUI_FONT_MEDIUM, .size = 12.5f);
                    }
                }

                cui_spacer(ui);

                if (cui_button(ui, "Rescan", .icon = CUI_ICON_REFRESH_CW,
                               .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                               .loading = scan_busy, .disabled = clean_busy)) {
                    if (page->service && page->virus_volume_root[0]) {
                        page->has_virus_clean_msg = false;
                        disk_service_request_virus_scan(page->service, page->virus_volume_root, NULL, 0);
                    }
                }

                if (page->status.defender_available) {
                    if (def_busy) {
                        if (cui_button(ui, "Stop Defender", .icon = CUI_ICON_X,
                                       .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                            disk_service_cancel_defender_scan(page->service);
                        }
                    } else {
                        if (cui_button(ui, "Defender Scan", .icon = CUI_ICON_SHIELD,
                                       .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                                       .disabled = clean_busy || !page->virus_volume_root[0],
                                       .tooltip = "Run Microsoft Defender Antivirus deep scan (MpCmdRun.exe) on this drive")) {
                            char derr[160] = { 0 };
                            if (page->service &&
                                !disk_service_start_defender_scan(page->service, page->virus_volume_root,
                                                                  derr, sizeof derr) && chrome) {
                                app_chrome_notify(chrome, ui, derr[0] ? derr : "Could not start Defender scan.",
                                                  CUI_TONE_WARNING);
                            }
                        }
                    }
                }
            }

            /* Defender live status / result */
            if (def_busy) {
                cui_row(ui, .width = CUI_FILL, .pad = 10, .gap = 8, .radius = 8,
                        .bg = CUI_COLOR_SURFACE_MUTED, .align = CUI_ALIGN_CENTER) {
                    cui_spinner(ui, 14);
                    char dmsg[128];
                    snprintf(dmsg, sizeof dmsg, "Microsoft Defender is scanning %s…", page->virus_volume_root);
                    cui_text(ui, dmsg, .size = 12, .width = CUI_FILL);
                }
            } else if (page->has_defender_result) {
                cui_tone dt = !page->defender_result.succeeded ? CUI_TONE_WARNING
                            : (page->defender_result.threats_found ? CUI_TONE_WARNING : CUI_TONE_SUCCESS);
                cui_alert(ui, page->defender_result.threats_found
                              ? "Microsoft Defender Found Threats"
                              : (page->defender_result.succeeded ? "Microsoft Defender Clean" : "Microsoft Defender Notice"),
                          .description = page->defender_result.summary,
                          .tone = dt);
            }

            /* Last clean summary */
            if (page->has_virus_clean_msg) {
                cui_alert(ui, page->virus_clean_ok ? "Cleaning Complete" : "Clean Notice",
                          .description = page->virus_clean_msg,
                          .tone = page->virus_clean_ok ? CUI_TONE_SUCCESS : CUI_TONE_WARNING);
            }

            /* Scan error or findings list */
            if (scan_busy && !page->virus_scan_loaded) {
                cui_column(ui, .width = CUI_FILL, .height = CUI_PX(160),
                           .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER, .gap = 8) {
                    cui_spinner(ui, 22);
                    cui_muted(ui, "Scanning drive for USB shortcut worms, autorun malware, and hidden files…");
                }
            } else if (page->virus_report.error[0]) {
                cui_alert(ui, "Could not scan drive",
                          .description = page->virus_report.error, .tone = CUI_TONE_DANGER);
            } else if (page->virus_report.count == 0) {
                char ok_desc[192];
                snprintf(ok_desc, sizeof ok_desc,
                         "Checked %zu item%s on %s. No autorun worms, malicious shortcuts, fake executables, or hidden user files were detected.",
                         page->virus_report.scanned_entries,
                         page->virus_report.scanned_entries == 1 ? "" : "s",
                         page->virus_volume_root);
                cui_alert(ui, "No Common USB Viruses Detected",
                          .description = ok_desc, .tone = CUI_TONE_SUCCESS, .icon = CUI_ICON_CIRCLE_CHECK);
            } else {
                /* Findings header + Select All / None */
                size_t sel_threats = 0, sel_unhide = 0;
                for (size_t i = 0; i < page->virus_report.count && i < page->virus_selected_cap; ++i) {
                    if (!page->virus_selected[i]) continue;
                    if (page->virus_report.items[i].action == DISK_THREAT_ACTION_DELETE) sel_threats++;
                    else sel_unhide++;
                }

                cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER, .wrap = true) {
                    if (page->virus_report.threat_count > 0) {
                        char tb[48];
                        snprintf(tb, sizeof tb, "%zu Threat%s",
                                 page->virus_report.threat_count,
                                 page->virus_report.threat_count == 1 ? "" : "s");
                        cui_badge(ui, tb, .tone = CUI_TONE_DANGER, .size = CUI_SIZE_SM);
                    }
                    if (page->virus_report.unhide_count > 0) {
                        char ub[48];
                        snprintf(ub, sizeof ub, "%zu Hidden Item%s to Restore",
                                 page->virus_report.unhide_count,
                                 page->virus_report.unhide_count == 1 ? "" : "s");
                        cui_badge(ui, ub, .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
                    }
                    cui_spacer(ui);
                    if (cui_button(ui, "All", .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                                   .disabled = clean_busy)) {
                        for (size_t i = 0; i < page->virus_report.count && i < page->virus_selected_cap; ++i) {
                            page->virus_selected[i] = true;
                        }
                    }
                    if (cui_button(ui, "None", .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                                   .disabled = clean_busy)) {
                        for (size_t i = 0; i < page->virus_report.count && i < page->virus_selected_cap; ++i) {
                            page->virus_selected[i] = false;
                        }
                    }
                }

                cui_scroll(ui, .id = "virus-findings-scroll", .width = CUI_FILL, .height = CUI_PX(230), .gap = 6) {
                    for (size_t i = 0; i < page->virus_report.count && i < page->virus_selected_cap; ++i) {
                        const disk_virus_finding *item = &page->virus_report.items[i];
                        bool is_del = (item->action == DISK_THREAT_ACTION_DELETE);
                        cui_push_id_int(ui, (int)i);
                        cui_column(ui, .width = CUI_FILL, .pad_x = 10, .pad_y = 8, .gap = 4,
                                   .radius = 8, .bg = CUI_COLOR_SURFACE_MUTED) {
                            cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
                                cui_checkbox(ui, "##vchk", &page->virus_selected[i], .disabled = clean_busy);
                                cui_badge(ui, is_del ? "Delete Threat" : (item->is_dir ? "Unhide Folder" : "Unhide File"),
                                          .tone = is_del ? CUI_TONE_DANGER : CUI_TONE_INFO,
                                          .size = CUI_SIZE_SM);
                                cui_text(ui, item->rel_path, .font = CUI_FONT_MONO, .size = 12);
                                cui_spacer(ui);
                                cui_text(ui, disk_threat_kind_label(item->kind),
                                         .size = 11, .color = CUI_COLOR_TEXT_MUTED);
                            }
                            cui_text(ui, item->reason, .size = 11.5f, .color = CUI_COLOR_TEXT_SECONDARY);
                        }
                        cui_pop_id(ui);
                    }
                }

                (void)sel_threats;
                (void)sel_unhide;
            }

            /* Footer actions */
            {
                size_t sel_total = 0;
                size_t sel_deletes = 0;
                for (size_t i = 0; i < page->virus_report.count && i < page->virus_selected_cap; ++i) {
                    if (page->virus_selected[i]) {
                        sel_total++;
                        if (page->virus_report.items[i].action == DISK_THREAT_ACTION_DELETE) sel_deletes++;
                    }
                }
                char btn_lbl[64];
                if (sel_deletes > 0 && sel_total > sel_deletes) {
                    snprintf(btn_lbl, sizeof btn_lbl, "Clean & Unhide (%zu)", sel_total);
                } else if (sel_deletes > 0) {
                    snprintf(btn_lbl, sizeof btn_lbl, "Remove Threats (%zu)", sel_deletes);
                } else if (sel_total > 0) {
                    snprintf(btn_lbl, sizeof btn_lbl, "Restore Hidden (%zu)", sel_total);
                } else {
                    snprintf(btn_lbl, sizeof btn_lbl, "Clean Selected");
                }

                cui_dialog_footer(ui) {
                    if (cui_button(ui, "Close", .variant = CUI_BUTTON_GHOST)) {
                        page->virus_dialog_open = false;
                    }
                    if (page->virus_report.count > 0) {
                        if (cui_button(ui, btn_lbl,
                                       .icon = sel_deletes > 0 ? CUI_ICON_TRASH_2 : CUI_ICON_EYE,
                                       .variant = sel_deletes > 0 ? CUI_BUTTON_DANGER : CUI_BUTTON_PRIMARY,
                                       .loading = clean_busy,
                                       .disabled = sel_total == 0 || scan_busy || clean_busy || disk_op_busy(page))) {
                            char cerr[160] = { 0 };
                            if (page->service &&
                                !disk_service_start_virus_clean(page->service, &page->virus_report,
                                                                page->virus_selected, page->virus_report.count,
                                                                cerr, sizeof cerr) && chrome) {
                                app_chrome_notify(chrome, ui, cerr[0] ? cerr : "Could not start cleaning.",
                                                  CUI_TONE_DANGER);
                            }
                        }
                    }
                }
            }
        }
    }
}

/* ---------------- Tab 1: Irreversible Drive Wiper ---------------- */

static void open_wipe_confirm_dialog(disk_page_state *page) {
    if (!page) return;
    page->confirm_ack_checked = false;
    page->confirm_typed[0] = '\0';
    page->confirm_error[0] = '\0';
    page->confirm_open = true;
}

static void draw_wipe_confirm_dialog(disk_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    if (!page->confirm_open) return;

    bool entire = (page->wipe_scope == DISK_WIPE_SCOPE_ENTIRE_DRIVE);
    const disk_drive_info *dk = entire ? find_drive_by_index(&page->inventory, page->wipe_selected_disk_index) : NULL;
    const disk_volume_info *vol = !entire ? find_volume_by_root(&page->inventory, page->wipe_selected_volume) : NULL;
    const disk_wipe_method_def *mdef = disk_wipe_method_get((disk_wipe_method)page->wipe_method);

    cui_dialog(ui, entire ? "Confirm Permanent Drive Wipe" : "Confirm Free Space Wipe",
               &page->confirm_open, .width = 500, .persistent = true) {
        cui_column(ui, .width = CUI_FILL, .gap = 12) {
            if (entire && (!dk || !disk_can_wipe_entire_disk(dk, page->inventory.system_disk_index, NULL, 0))) {
                cui_alert(ui, "Target drive unavailable",
                          .description = "The selected drive is no longer eligible for wiping.",
                          .tone = CUI_TONE_WARNING);
                cui_dialog_footer(ui) {
                    if (cui_button(ui, "Close", .variant = CUI_BUTTON_SECONDARY)) {
                        page->confirm_open = false;
                    }
                }
            } else if (!entire && !vol) {
                cui_alert(ui, "Target volume unavailable",
                          .description = "The selected volume is no longer mounted.",
                          .tone = CUI_TONE_WARNING);
                cui_dialog_footer(ui) {
                    if (cui_button(ui, "Close", .variant = CUI_BUTTON_SECONDARY)) {
                        page->confirm_open = false;
                    }
                }
            } else {
                if (entire) {
                    cui_alert(ui, "Irreversible Data Destruction",
                              .description = "Every sector, partition, and file on this drive will be permanently overwritten. Data CANNOT be recovered by any recovery tool.",
                              .tone = CUI_TONE_DANGER, .icon = CUI_ICON_TRIANGLE_ALERT);
                } else {
                    cui_alert(ui, "Permanent Deleted-Data Shredding",
                              .description = "Existing files on this volume are kept intact, while all unallocated free space is overwritten so previously deleted files CANNOT be restored.",
                              .tone = CUI_TONE_WARNING, .icon = CUI_ICON_TRIANGLE_ALERT);
                }

                /* Target summary card */
                cui_card(ui, .pad = 12, .gap = 5, .muted = true) {
                    if (entire && dk) {
                        char cap_s[32], disk_lbl[192];
                        winkit_format_bytes(dk->size_bytes, WINKIT_BYTES_DECIMAL_DISK, cap_s, sizeof cap_s);
                        snprintf(disk_lbl, sizeof disk_lbl, "Disk %d — %s", dk->disk_index, dk->model);
                        draw_kv_row(ui, "Target Drive", disk_lbl, false);
                        draw_kv_row(ui, "Device Path", dk->device_path, true);
                        draw_kv_row(ui, "Category / Bus", disk_category_label(dk->category), false);
                        draw_kv_row(ui, "Capacity", cap_s, true);
                        draw_kv_row(ui, "Volumes Affected", dk->drive_letters[0] ? dk->drive_letters : "None (RAW / Unallocated)", true);
                        if (dk->serial[0]) draw_kv_row(ui, "Serial Number", dk->serial, true);
                    } else if (vol) {
                        char free_s[32], tot_s[32], cap_line[96];
                        winkit_format_bytes(vol->free_bytes, WINKIT_BYTES_DEFAULT, free_s, sizeof free_s);
                        winkit_format_bytes(vol->total_bytes, WINKIT_BYTES_DEFAULT, tot_s, sizeof tot_s);
                        snprintf(cap_line, sizeof cap_line, "%s free of %s", free_s, tot_s);
                        draw_kv_row(ui, "Target Volume", vol->root_path, true);
                        draw_kv_row(ui, "Volume Label", vol->label[0] ? vol->label : "Local Volume", false);
                        draw_kv_row(ui, "Filesystem", vol->filesystem, true);
                        draw_kv_row(ui, "Space to Shred", cap_line, true);
                    }
                    cui_separator(ui);
                    draw_kv_row(ui, "Wipe Method", mdef ? mdef->name : "—", false);
                    if (entire) {
                        draw_kv_row(ui, "Verification", page->wipe_verify ? "Spot-check sectors after wipe" : "Off", false);
                        if (page->wipe_format_after) {
                            char fmt_info[96];
                            snprintf(fmt_info, sizeof fmt_info, "%s (%s)%s%s",
                                     disk_format_fs_arg((disk_format_fs)page->wipe_format_fs),
                                     page->wipe_format_part_style == 0 ? "GPT" : "MBR",
                                     page->wipe_format_label[0] ? " · Label: " : "",
                                     page->wipe_format_label);
                            draw_kv_row(ui, "After Wipe", fmt_info, false);
                        } else {
                            draw_kv_row(ui, "After Wipe", "Leave blank / unallocated (RAW)", false);
                        }
                    } else {
                        draw_kv_row(ui, "Filename Scrub", page->wipe_scrub_filenames ? "Enabled (MFT / directory entries)" : "Off", false);
                    }
                }

                cui_checkbox(ui,
                             entire
                                 ? "I understand ALL data on this drive will be permanently destroyed and cannot be restored."
                                 : "I understand deleted data in free space will be permanently overwritten and cannot be restored.",
                             &page->confirm_ack_checked);

                bool phrase_ok = true;
                if (entire && dk) {
                    char expected[32], prompt[96];
                    disk_wipe_expected_confirm_phrase(dk->disk_index, expected, sizeof expected);
                    snprintf(prompt, sizeof prompt, "Type %s to confirm permanent erasure", expected);
                    phrase_ok = disk_wipe_confirm_matches(dk->disk_index, page->confirm_typed);
                    cui_input(ui, "wipe-confirm-phrase", page->confirm_typed, sizeof page->confirm_typed,
                              .label = prompt,
                              .placeholder = expected,
                              .error = (page->confirm_typed[0] && !phrase_ok)
                                  ? "Phrase does not match." : NULL,
                              .width = CUI_FILL);
                }

                if (page->confirm_error[0]) {
                    cui_alert(ui, "Could not start wipe",
                              .description = page->confirm_error, .tone = CUI_TONE_DANGER);
                }

                bool ready = page->confirm_ack_checked && phrase_ok;
                cui_dialog_footer(ui) {
                    if (cui_button(ui, "Cancel", .variant = CUI_BUTTON_GHOST)) {
                        page->confirm_open = false;
                    }
                    if (cui_button(ui, entire ? "Start Permanent Wipe" : "Start Free Space Wipe",
                                   .icon = CUI_ICON_TRASH_2,
                                   .variant = CUI_BUTTON_DANGER,
                                   .disabled = !ready)) {
                        disk_wipe_request req;
                        memset(&req, 0, sizeof req);
                        req.scope = (disk_wipe_scope)page->wipe_scope;
                        req.method = (disk_wipe_method)page->wipe_method;
                        if (entire && dk) {
                            req.disk_index = dk->disk_index;
                            snprintf(req.expected_model, sizeof req.expected_model, "%s", dk->model);
                            snprintf(req.expected_serial, sizeof req.expected_serial, "%s", dk->serial);
                            req.expected_size_bytes = dk->size_bytes;
                            req.verify_after_wipe = page->wipe_verify;
                            req.format_after_wipe = page->wipe_format_after;
                            req.format_fs = (disk_format_fs)page->wipe_format_fs;
                            req.format_use_gpt = (page->wipe_format_part_style == 0);
                            snprintf(req.format_label, sizeof req.format_label, "%s", page->wipe_format_label);
                        } else if (vol) {
                            req.disk_index = vol->disk_index;
                            snprintf(req.volume_root, sizeof req.volume_root, "%s", vol->root_path);
                            req.scrub_filenames = page->wipe_scrub_filenames;
                        }

                        char start_err[256] = { 0 };
                        if (disk_service_start_wipe(page->service, &req, start_err, sizeof start_err)) {
                            page->has_last_result = false;
                            page->confirm_open = false;
                            if (chrome) {
                                app_chrome_notify(chrome, ui,
                                                  entire ? "Permanent drive wipe started." : "Free-space wipe started.",
                                                  CUI_TONE_INFO);
                            }
                        } else {
                            snprintf(page->confirm_error, sizeof page->confirm_error, "%s",
                                     start_err[0] ? start_err : "Could not start wipe.");
                        }
                    }
                }
            }
        }
    }
}

static void draw_wiper_tab(disk_page_state *page, cui_ctx *ui, app_chrome *chrome,
                           bool narrow, float pad_x) {
    cui_scroll(ui, .id = "disk-wiper-scroll", .width = CUI_FILL, .height = CUI_FILL) {
        cui_column(ui, .width = CUI_FILL, .pad_x = pad_x, .pad_top = 12, .pad_bottom = 20, .gap = 14) {
            /* Last result banner if present */
            if (page->has_last_result && !page->last_result_is_fix) {
                cui_tone t = page->last_result_ok
                    ? (page->last_result_error[0] ? CUI_TONE_WARNING : CUI_TONE_SUCCESS)
                    : (page->last_result_cancelled ? CUI_TONE_WARNING : CUI_TONE_DANGER);
                const char *title = page->last_result_ok ? "Wipe Completed"
                                  : (page->last_result_cancelled ? "Wipe Cancelled" : "Wipe Failed");
                const char *desc = page->last_result_summary[0]
                    ? page->last_result_summary : page->last_result_error;
                if (!cui_alert(ui, title, .description = desc, .tone = t, .dismissible = true)) {
                    page->has_last_result = false;
                }
                if (page->last_result_ok && page->last_result_error[0]) {
                    cui_alert(ui, "Post-Wipe Note", .description = page->last_result_error,
                              .tone = CUI_TONE_WARNING);
                }
            }

            /* Top Safety Advisory */
            cui_alert(ui, "Permanent Data Erasure — Unrecoverable",
                      .description = "Drive Wiper overwrites storage sectors directly so recovery software (Recuva, PhotoRec, forensic carvers) cannot restore erased data. Your Windows System Disk is hard-protected against accidental full-disk erasure.",
                      .tone = page->wipe_scope == DISK_WIPE_SCOPE_ENTIRE_DRIVE ? CUI_TONE_DANGER : CUI_TONE_WARNING,
                      .icon = CUI_ICON_TRIANGLE_ALERT);

            /* Admin elevation bar when Entire Drive mode is selected without admin */
            bool needs_admin = (page->wipe_scope == DISK_WIPE_SCOPE_ENTIRE_DRIVE) && !page->status.is_admin;
            if (needs_admin) {
                cui_card(ui, .pad = 12, .gap = 8) {
                    cui_row(ui, .width = CUI_FILL, .gap = 10, .align = CUI_ALIGN_CENTER, .wrap = true) {
                        cui_icon(ui, CUI_ICON_SHIELD, 17, CUI_COLOR_WARNING);
                        cui_column(ui, .width = CUI_FILL, .min_width = 180.0f, .gap = 2) {
                            cui_text(ui, "Administrator Privileges Required for Entire Drive Wipe",
                                     .font = CUI_FONT_MEDIUM, .size = 13);
                            cui_text(ui, "Windows requires elevation to lock volumes and overwrite raw physical disk sectors. Free Space Only mode works without elevation.",
                                     .size = 11.5f, .color = CUI_COLOR_TEXT_SECONDARY);
                        }
                        if (cui_button(ui, "Restart as Administrator", .icon = CUI_ICON_SHIELD,
                                       .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM)) {
                            if (chrome) app_chrome_relaunch_as_admin(chrome, ui, "disk-tools");
                        }
                    }
                }
            }

            /* Step 1: Wipe Scope */
            cui_column(ui, .width = CUI_FILL, .gap = 8) {
                cui_text(ui, "1. Choose Wipe Mode", .font = CUI_FONT_MEDIUM, .size = 13.5f);
                static const cui_choice scope_choices[DISK_WIPE_SCOPE_COUNT] = {
                    {
                        .title = "Entire Drive",
                        .description = "Destroys every sector, partition, MBR/GPT, and file from byte 0 to end. Unrecoverable; for external HDDs, USB drives, and secondary disks (Admin).",
                        .icon = CUI_ICON_TRASH_2,
                        .badge = "Irreversible",
                    },
                    {
                        .title = "Free Space Only",
                        .description = "Keeps existing files intact while overwriting unallocated space and deleted filenames so deleted files cannot be restored. Safe for C: drive.",
                        .icon = CUI_ICON_SPARKLES,
                        .badge = "Keeps Files",
                    },
                };
                if (!disk_op_busy(page)) {
                    cui_radio_cards(ui, "wipe-scope-cards", scope_choices, DISK_WIPE_SCOPE_COUNT,
                                    &page->wipe_scope, .columns = narrow ? 1 : 2);
                } else {
                    cui_text(ui, scope_choices[page->wipe_scope].title,
                             .font = CUI_FONT_MEDIUM, .size = 12.5f, .color = CUI_COLOR_TEXT_SECONDARY);
                }
            }

            /* Step 2: Select Target Drive or Volume */
            bool target_ready = false;
            bool target_is_ssd = false;
            uint64_t target_size_bytes = 0;
            char target_summary[224] = "";

            cui_column(ui, .width = CUI_FILL, .gap = 8) {
                if (page->wipe_scope == DISK_WIPE_SCOPE_ENTIRE_DRIVE) {
                    cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                        cui_text(ui, "2. Select Physical Drive to Erase", .font = CUI_FONT_MEDIUM, .size = 13.5f);
                        cui_spacer(ui);
                        if (cui_button(ui, "Rescan Drives", .icon = CUI_ICON_REFRESH_CW,
                                       .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                                       .loading = page->status.scan_busy,
                                       .disabled = disk_op_busy(page))) {
                            disk_service_request_scan(page->service);
                        }
                    }

                    size_t wipeable_cnt = 0;
                    size_t protected_cnt = 0;
                    for (size_t i = 0; i < page->inventory.drive_count; ++i) {
                        const disk_drive_info *d = &page->inventory.drives[i];
                        if (!disk_can_wipe_entire_disk(d, page->inventory.system_disk_index, NULL, 0)) {
                            protected_cnt++;
                            continue;
                        }
                        wipeable_cnt++;
                        bool is_sel = (d->disk_index == page->wipe_selected_disk_index);
                        if (is_sel) {
                            target_ready = true;
                            target_is_ssd = d->is_ssd;
                            target_size_bytes = d->size_bytes;
                            char sz[32];
                            winkit_format_bytes(d->size_bytes, WINKIT_BYTES_DECIMAL_DISK, sz, sizeof sz);
                            snprintf(target_summary, sizeof target_summary,
                                     "Disk %d — %s (%s, %s)",
                                     d->disk_index, d->model, sz, disk_category_short_label(d->category));
                        }

                        char cap_s[32];
                        winkit_format_bytes(d->size_bytes, WINKIT_BYTES_DECIMAL_DISK, cap_s, sizeof cap_s);
                        cui_push_id_int(ui, d->disk_index);
                        bool clicked = cui_card_begin(ui, &(cui_card_opts){
                            .pad = 12, .gap = 4, .width = CUI_FILL,
                            .hoverable = !disk_op_busy(page),
                            .selected = is_sel,
                        });
                        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
                            cui_icon(ui, is_sel ? CUI_ICON_CIRCLE_CHECK : category_icon(d->category), 16,
                                     is_sel ? CUI_COLOR_ACCENT : CUI_COLOR_TEXT_SECONDARY);
                            char lbl[200];
                            snprintf(lbl, sizeof lbl, "Disk %d — %s", d->disk_index, d->model);
                            cui_text(ui, lbl, .font = CUI_FONT_MEDIUM, .size = 13);
                            cui_badge(ui, disk_category_label(d->category),
                                      .tone = category_tone(d->category), .size = CUI_SIZE_SM);
                            cui_badge(ui, d->media_type, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                            if (d->drive_letters[0]) {
                                cui_badge(ui, d->drive_letters, .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
                            } else {
                                cui_badge(ui, "No Letters / RAW", .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                            }
                            cui_spacer(ui);
                            cui_text(ui, cap_s, .font = CUI_FONT_MEDIUM, .size = 13.5f, .tabular = true);
                        }
                        {
                            char sub[220];
                            snprintf(sub, sizeof sub, "%s · %s%s%s",
                                     d->device_path, d->bus_type,
                                     d->serial[0] ? " · S/N: " : "", d->serial);
                            cui_text(ui, sub, .font = CUI_FONT_MONO, .size = 11, .color = CUI_COLOR_TEXT_MUTED);
                        }
                        cui_card_end(ui);
                        cui_pop_id(ui);

                        if (clicked && !disk_op_busy(page)) {
                            select_drive_for_wipe(page, d);
                        }
                    }

                    if (wipeable_cnt == 0) {
                        cui_card(ui, .pad = 16, .gap = 6, .muted = true) {
                            cui_empty_state(ui, "No External, USB, or Secondary Drives Ready",
                                            .icon = CUI_ICON_ARCHIVE,
                                            .description = "Plug in a USB flash drive, SD card, or external hard disk and click Rescan Drives — or switch to Free Space Only mode to shred deleted files on your system drive.");
                        }
                    }

                    if (protected_cnt > 0) {
                        char pnote[256] = "Protected from full wipe: ";
                        size_t pos = strlen(pnote);
                        size_t added = 0;
                        for (size_t i = 0; i < page->inventory.drive_count; ++i) {
                            const disk_drive_info *d = &page->inventory.drives[i];
                            if (disk_can_wipe_entire_disk(d, page->inventory.system_disk_index, NULL, 0)) continue;
                            const char *why = d->is_system_disk ? "System OS"
                                            : (d->hosts_winkit ? "Hosts WinKit"
                                            : (d->has_pagefile ? "Pagefile"
                                            : (d->is_read_only ? "Read-Only" : "Protected")));
                            int n = snprintf(pnote + pos, sizeof pnote - pos, "%sDisk %d (%s%s%s)",
                                             added > 0 ? ", " : "",
                                             d->disk_index, why,
                                             d->drive_letters[0] ? " · " : "",
                                             d->drive_letters);
                            if (n > 0 && pos + (size_t)n < sizeof pnote) {
                                pos += (size_t)n;
                                added++;
                            }
                        }
                        cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
                            cui_icon(ui, CUI_ICON_SHIELD, 13, CUI_COLOR_SUCCESS);
                            cui_text(ui, pnote, .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED);
                        }
                    }
                } else {
                    /* Free Space Only target selection */
                    cui_text(ui, "2. Select Volume for Free Space Shredding", .font = CUI_FONT_MEDIUM, .size = 13.5f);

                    size_t avail_vols = 0;
                    for (size_t i = 0; i < page->inventory.volume_count; ++i) {
                        const disk_volume_info *v = &page->inventory.volumes[i];
                        char vreason[128] = { 0 };
                        bool can_v = disk_can_wipe_free_space(v, vreason, sizeof vreason);
                        bool is_sel = winkit_str_eq_ci(v->root_path, page->wipe_selected_volume);
                        const disk_drive_info *parent = find_drive_by_index(&page->inventory, v->disk_index);
                        if (is_sel && can_v) {
                            target_ready = true;
                            target_is_ssd = parent ? parent->is_ssd : false;
                            target_size_bytes = v->free_bytes;
                            char fs[32];
                            winkit_format_bytes(v->free_bytes, WINKIT_BYTES_DEFAULT, fs, sizeof fs);
                            snprintf(target_summary, sizeof target_summary,
                                     "%s (%s) — %s free space",
                                     v->root_path, v->label[0] ? v->label : "Local Volume", fs);
                        }
                        if (can_v) avail_vols++;

                        char free_s[32], tot_s[32];
                        winkit_format_bytes(v->free_bytes, WINKIT_BYTES_DEFAULT, free_s, sizeof free_s);
                        winkit_format_bytes(v->total_bytes, WINKIT_BYTES_DEFAULT, tot_s, sizeof tot_s);

                        cui_push_id_int(ui, (int)i);
                        bool clicked = cui_card_begin(ui, &(cui_card_opts){
                            .pad = 12, .gap = 5, .width = CUI_FILL,
                            .hoverable = can_v && !disk_op_busy(page),
                            .selected = is_sel && can_v,
                        });
                        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
                            cui_icon(ui, (is_sel && can_v) ? CUI_ICON_CIRCLE_CHECK : CUI_ICON_DATABASE, 15,
                                     (is_sel && can_v) ? CUI_COLOR_ACCENT : CUI_COLOR_TEXT_SECONDARY);
                            cui_badge(ui, v->root_path,
                                      .tone = v->is_system_volume ? CUI_TONE_ACCENT : CUI_TONE_NEUTRAL,
                                      .size = CUI_SIZE_SM);
                            cui_text(ui, v->label[0] ? v->label : "Local Volume",
                                     .font = CUI_FONT_MEDIUM, .size = 13);
                            if (v->filesystem[0]) {
                                cui_badge(ui, v->filesystem, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                            }
                            if (parent) {
                                cui_badge(ui, disk_category_short_label(parent->category),
                                          .tone = category_tone(parent->category), .size = CUI_SIZE_SM);
                            }
                            if (!can_v) {
                                cui_badge(ui, "Unavailable", .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
                            }
                            cui_spacer(ui);
                            char fmeta[64];
                            snprintf(fmeta, sizeof fmeta, "%s free of %s", free_s, tot_s);
                            cui_text(ui, fmeta, .font = CUI_FONT_MEDIUM, .size = 12, .tabular = true);
                        }
                        cui_progress(ui, v->used_percent / 100.0f,
                                     .tone = usage_tone(v->used_percent), .height = 5.0f, .width = CUI_FILL);
                        if (!can_v && vreason[0]) {
                            cui_text(ui, vreason, .size = 11, .color = CUI_COLOR_WARNING);
                        } else if (parent) {
                            char psub[192];
                            snprintf(psub, sizeof psub, "Disk %d · %s (%s)",
                                     parent->disk_index, parent->model, parent->media_type);
                            cui_text(ui, psub, .size = 11, .color = CUI_COLOR_TEXT_MUTED);
                        }
                        cui_card_end(ui);
                        cui_pop_id(ui);

                        if (clicked && can_v && !disk_op_busy(page)) {
                            snprintf(page->wipe_selected_volume, sizeof page->wipe_selected_volume,
                                     "%s", v->root_path);
                        }
                    }

                    if (avail_vols == 0) {
                        cui_empty_state(ui, "No writable volumes with free space available",
                                        .icon = CUI_ICON_DATABASE);
                    }
                }
            }

            /* Step 3: Wipe Method & Options */
            cui_column(ui, .width = CUI_FILL, .gap = 8) {
                cui_text(ui, "3. Select Overwrite Standard", .font = CUI_FONT_MEDIUM, .size = 13.5f);

                cui_choice method_choices[DISK_WIPE_METHOD_COUNT];
                for (int m = 0; m < DISK_WIPE_METHOD_COUNT; ++m) {
                    const disk_wipe_method_def *md = disk_wipe_method_get((disk_wipe_method)m);
                    method_choices[m] = (cui_choice){
                        .title = md->name,
                        .description = md->short_desc,
                        .icon = (m == DISK_WIPE_RANDOM_1PASS) ? CUI_ICON_SHUFFLE
                              : (m == DISK_WIPE_ZERO_1PASS) ? CUI_ICON_ZAP : CUI_ICON_SHIELD,
                        .badge = md->badge,
                    };
                }
                if (!disk_op_busy(page)) {
                    cui_radio_cards(ui, "wipe-method-cards", method_choices, DISK_WIPE_METHOD_COUNT,
                                    &page->wipe_method, .columns = narrow ? 1 : 2);
                }

                const disk_wipe_method_def *cur_m = disk_wipe_method_get((disk_wipe_method)page->wipe_method);
                if (cur_m && cur_m->recommends_hdd_only && target_is_ssd) {
                    cui_alert(ui, "SSD / Flash Wear Advisory",
                              .description = "The selected drive uses solid-state / flash memory. A 1-pass Cryptographic Random or Zero Fill pass already prevents recovery while avoiding extra flash wear from 3-pass or 7-pass HDD standards.",
                              .tone = CUI_TONE_INFO);
                }

                /* Extra Options Card */
                cui_card(ui, .pad = 12, .gap = 10) {
                    cui_text(ui, "Options", .font = CUI_FONT_MEDIUM, .size = 12.5f);
                    cui_separator(ui);
                    if (page->wipe_scope == DISK_WIPE_SCOPE_ENTIRE_DRIVE) {
                        cui_switch(ui, "Verify wiped sectors after completion",
                                   &page->wipe_verify,
                                   .description = "Reads back sampled sectors across the start, middle, and end of the disk to verify overwrite persistence",
                                   .disabled = disk_op_busy(page));

                        cui_switch(ui, "Create clean partition & quick-format after wipe",
                                   &page->wipe_format_after,
                                   .description = page->wipe_format_after
                                       ? "Initializes and formats the wiped drive so it is immediately ready to reuse"
                                       : "Off: leaves the drive completely blank / unallocated (RAW) after overwriting",
                                   .disabled = disk_op_busy(page));

                        if (page->wipe_format_after) {
                            cui_column(ui, .width = CUI_FILL, .pad = 10, .gap = 8, .radius = 8,
                                       .bg = CUI_COLOR_SURFACE_MUTED) {
                                static const char *const fs_labels[DISK_FS_COUNT] = {
                                    "exFAT (Best for USB & External)",
                                    "NTFS (Windows Native)",
                                    "FAT32 (Universal, <= 32 GB)",
                                };
                                static const char *const part_labels[2] = {
                                    "GPT (Modern, > 2 TB)",
                                    "MBR (Legacy / Universal USB)",
                                };
                                cui_row(ui, .width = CUI_FILL, .gap = 10, .wrap = true, .align = CUI_ALIGN_CENTER) {
                                    cui_column(ui, .width = CUI_FILL, .min_width = 180.0f, .gap = 4) {
                                        cui_text(ui, "Filesystem", .size = 11.5f, .color = CUI_COLOR_TEXT_SECONDARY);
                                        cui_select(ui, "wipe-fmt-fs", fs_labels, DISK_FS_COUNT,
                                                   &page->wipe_format_fs, .width = CUI_FILL);
                                    }
                                    cui_column(ui, .width = CUI_FILL, .min_width = 180.0f, .gap = 4) {
                                        cui_text(ui, "Partition Table", .size = 11.5f, .color = CUI_COLOR_TEXT_SECONDARY);
                                        cui_select(ui, "wipe-fmt-part", part_labels, 2,
                                                   &page->wipe_format_part_style, .width = CUI_FILL);
                                    }
                                }

                                bool label_ok = disk_is_valid_volume_label(page->wipe_format_label,
                                                                           (disk_format_fs)page->wipe_format_fs);
                                cui_input(ui, "wipe-fmt-label", page->wipe_format_label,
                                          sizeof page->wipe_format_label,
                                          .label = "Volume Label (optional)",
                                          .placeholder = "WIPED",
                                          .error = !label_ok
                                              ? "Use letters, numbers, spaces, - or _ only (max 11 chars for exFAT/FAT32, 32 for NTFS)."
                                              : NULL,
                                          .width = CUI_FILL);

                                if (target_ready && !disk_fs_supports_capacity((disk_format_fs)page->wipe_format_fs,
                                                                               target_size_bytes)) {
                                    cui_text(ui, "FAT32 is limited to drives <= 32 GB on Windows. Switch to exFAT or NTFS.",
                                             .size = 11.5f, .color = CUI_COLOR_DANGER);
                                }
                                if (target_ready && !disk_part_style_supports_capacity(page->wipe_format_part_style == 0,
                                                                                       target_size_bytes)) {
                                    cui_text(ui, "MBR is limited to 2 TB. Select GPT to format the full drive.",
                                             .size = 11.5f, .color = CUI_COLOR_DANGER);
                                }
                            }
                        }
                    } else {
                        cui_switch(ui, "Scrub deleted filenames (MFT / directory entries)",
                                   &page->wipe_scrub_filenames,
                                   .description = "Allocates and deletes randomized directory entries to overwrite leftover filenames from previously deleted files",
                                   .disabled = disk_op_busy(page));
                    }
                }
            }

            /* Step 4: Execute Bar */
            {
                bool fmt_ok = true;
                if (page->wipe_scope == DISK_WIPE_SCOPE_ENTIRE_DRIVE && page->wipe_format_after) {
                    fmt_ok = disk_is_valid_volume_label(page->wipe_format_label, (disk_format_fs)page->wipe_format_fs) &&
                             (!target_ready || disk_fs_supports_capacity((disk_format_fs)page->wipe_format_fs, target_size_bytes)) &&
                             (!target_ready || disk_part_style_supports_capacity(page->wipe_format_part_style == 0, target_size_bytes));
                }
                bool can_launch = target_ready && !needs_admin && !disk_op_busy(page) && fmt_ok;

                cui_card(ui, .pad = 14, .gap = 8) {
                    cui_row(ui, .width = CUI_FILL, .gap = 10, .align = CUI_ALIGN_CENTER, .wrap = true) {
                        cui_column(ui, .width = CUI_FILL, .min_width = 180.0f, .gap = 2) {
                            cui_text(ui, target_ready ? target_summary : "Select a target drive or volume above",
                                     .font = CUI_FONT_MEDIUM, .size = 13);
                            const disk_wipe_method_def *md = disk_wipe_method_get((disk_wipe_method)page->wipe_method);
                            char sub[192];
                            if (md) {
                                snprintf(sub, sizeof sub, "%s · %d pass%s · Confirmation required before writing",
                                         md->name, md->pass_count, md->pass_count == 1 ? "" : "es");
                            } else {
                                snprintf(sub, sizeof sub, "Confirmation required before writing");
                            }
                            cui_text(ui, sub, .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED);
                        }

                        if (cui_button(ui,
                                       page->wipe_scope == DISK_WIPE_SCOPE_ENTIRE_DRIVE
                                           ? "Permanently Wipe Drive…" : "Wipe Free Space…",
                                       .icon = CUI_ICON_TRASH_2,
                                       .variant = CUI_BUTTON_DANGER,
                                       .disabled = !can_launch)) {
                            open_wipe_confirm_dialog(page);
                        }
                    }
                }
            }
        }
    }
}

/* ---------------- Main Page Draw ---------------- */

void disk_page_draw(disk_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    if (!page || !ui) return;
    sync_service_state(page, ui, chrome, true);

    float pad_x = narrow ? 14.0f : 22.0f;

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL) {
        /* Top tab bar + Disk Management + Refresh */
        cui_row(ui, .width = CUI_FILL, .pad_x = pad_x, .pad_y = 8,
                .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
            char drives_tab_lbl[40];
            if (page->status.scan_loaded) {
                snprintf(drives_tab_lbl, sizeof drives_tab_lbl, "Drives (%zu)", page->inventory.drive_count);
            } else {
                snprintf(drives_tab_lbl, sizeof drives_tab_lbl, "Drives");
            }
            const char *tab_labels[DISK_TAB_COUNT] = { drives_tab_lbl, "Drive Wiper" };
            static const char *const tab_icons[DISK_TAB_COUNT] = {
                CUI_ICON_DATABASE, CUI_ICON_TRASH_2
            };

            cui_box(ui, .width = CUI_FILL, .min_width = narrow ? 180.0f : 260.0f) {
                cui_tabs(ui, "disk-tabs", tab_labels, DISK_TAB_COUNT,
                         &page->active_tab, .variant = CUI_TABS_PILL, .icons = tab_icons);
            }

            cui_row(ui, .gap = 6, .align = CUI_ALIGN_CENTER) {
                if (!narrow) {
                    if (cui_button(ui, "Disk Management", .icon = CUI_ICON_EXTERNAL_LINK,
                                   .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                                   .tooltip = "Open Windows Disk Management (diskmgmt.msc)")) {
                        if (!disk_open_disk_management() && chrome) {
                            app_chrome_notify(chrome, ui, "Could not launch diskmgmt.msc.", CUI_TONE_DANGER);
                        }
                    }
                }
                if (narrow) {
                    if (cui_icon_button(ui, CUI_ICON_REFRESH_CW, .size = CUI_SIZE_SM,
                                        .loading = page->status.scan_busy,
                                        .disabled = disk_op_busy(page),
                                        .tooltip = "Rescan connected hard disks & USB drives")) {
                        disk_service_request_scan(page->service);
                    }
                } else {
                    if (cui_button(ui, "Refresh", .icon = CUI_ICON_REFRESH_CW,
                                   .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                                   .loading = page->status.scan_busy,
                                   .disabled = disk_op_busy(page),
                                   .tooltip = "Rescan all internal, external, and USB drives")) {
                        disk_service_request_scan(page->service);
                    }
                }
            }
        }
        cui_separator(ui);

        /* Persistent active wipe progress bar across both tabs */
        draw_active_wipe_banner(page, ui, pad_x);

        /* Active tab body */
        if (page->active_tab == DISK_TAB_DRIVES) {
            draw_drives_tab(page, ui, chrome, narrow, pad_x);
        } else {
            draw_wiper_tab(page, ui, chrome, narrow, pad_x);
        }
    }

    draw_inspector_sheet(page, ui, chrome, narrow);
    draw_fix_capacity_dialog(page, ui, chrome);
    draw_virus_cleaner_dialog(page, ui, chrome);
    draw_wipe_confirm_dialog(page, ui, chrome);
}

/* ---------------- Command Palette Integration ---------------- */

static void cmd_refresh_disks(cui_ctx *ui, void *user) {
    disk_page_state *page = (disk_page_state *)user;
    if (page) {
        if (page->on_navigate) page->on_navigate(ui, "disk-tools", page->on_navigate_user);
        if (page->service && !disk_op_busy(page)) {
            disk_service_request_scan(page->service);
        }
    }
}

static void cmd_open_wiper(cui_ctx *ui, void *user) {
    disk_page_state *page = (disk_page_state *)user;
    if (page) {
        page->active_tab = DISK_TAB_WIPER;
        if (page->on_navigate) page->on_navigate(ui, "disk-tools", page->on_navigate_user);
    }
}

static void cmd_open_diskmgmt(cui_ctx *ui, void *user) {
    (void)ui;
    (void)user;
    disk_open_disk_management();
}

void disk_page_provide_palette_commands(disk_page_state *page, app_palette_builder *builder) {
    if (!page || !builder) return;
    app_palette_add(builder, &(app_palette_command){
        .title = "Disk Tools: Rescan Disks & USB Drives",
        .icon = CUI_ICON_REFRESH_CW,
        .group = "Disk Tools",
        .on_trigger = cmd_refresh_disks,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Disk Tools: Open Drive Wiper",
        .icon = CUI_ICON_TRASH_2,
        .group = "Disk Tools",
        .on_trigger = cmd_open_wiper,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Disk Tools: Open Windows Disk Management",
        .icon = CUI_ICON_EXTERNAL_LINK,
        .group = "Disk Tools",
        .on_trigger = cmd_open_diskmgmt,
        .user = page,
    });
}
