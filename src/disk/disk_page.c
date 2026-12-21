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

static const disk_smart_info *find_smart_by_disk(const disk_page_state *page, int disk_index) {
    if (!page || disk_index < 0) return NULL;
    for (size_t i = 0; i < page->smart_count && i < DISK_SMART_MAX_CACHED; ++i) {
        if (page->smart_items[i].disk_index == disk_index) return &page->smart_items[i];
    }
    return NULL;
}

static cui_tone smart_status_tone(disk_smart_status st) {
    switch (st) {
    case DISK_SMART_HEALTHY:     return CUI_TONE_SUCCESS;
    case DISK_SMART_CAUTION:     return CUI_TONE_WARNING;
    case DISK_SMART_CRITICAL:    return CUI_TONE_DANGER;
    case DISK_SMART_UNAVAILABLE:
    default:                     return CUI_TONE_NEUTRAL;
    }
}

static const char *smart_status_icon(disk_smart_status st) {
    switch (st) {
    case DISK_SMART_HEALTHY:     return CUI_ICON_CIRCLE_CHECK;
    case DISK_SMART_CAUTION:     return CUI_ICON_TRIANGLE_ALERT;
    case DISK_SMART_CRITICAL:    return CUI_ICON_CIRCLE_ALERT;
    case DISK_SMART_UNAVAILABLE:
    default:                     return CUI_ICON_CIRCLE_HELP;
    }
}

static cui_color temp_c_color(int temp_c) {
    if (temp_c >= 75) return CUI_COLOR_DANGER;
    if (temp_c >= 65) return CUI_COLOR_WARNING;
    if (temp_c >= 55) return CUI_COLOR_WARNING;
    return CUI_COLOR_SUCCESS;
}

static void reconcile_health_selections(disk_page_state *page) {
    if (!page) return;
    const disk_inventory *inv = &page->inventory;

    if (!find_drive_by_index(inv, page->smart_selected_disk_index)) {
        page->smart_selected_disk_index = inv->drive_count > 0 ? inv->drives[0].disk_index : -1;
    }

    const disk_volume_info *bvol = find_volume_by_root(inv, page->bench_selected_volume);
    if (!bvol || bvol->is_read_only) {
        page->bench_selected_volume[0] = '\0';
        for (size_t i = 0; i < inv->volume_count; ++i) {
            if (!inv->volumes[i].is_read_only && inv->volumes[i].total_bytes > 0) {
                snprintf(page->bench_selected_volume, sizeof page->bench_selected_volume,
                         "%s", inv->volumes[i].root_path);
                break;
            }
        }
    }

    const disk_volume_info *uvol = find_volume_by_root(inv, page->usb_test_selected_volume);
    if (!uvol || uvol->is_read_only) {
        page->usb_test_selected_volume[0] = '\0';
        /* Prefer removable / external USB volumes first */
        for (size_t i = 0; i < inv->volume_count; ++i) {
            const disk_volume_info *v = &inv->volumes[i];
            if (v->is_read_only || v->total_bytes == 0 || v->is_system_volume) continue;
            const disk_drive_info *parent = find_drive_by_index(inv, v->disk_index);
            if (parent && (parent->category == DISK_CAT_USB_REMOVABLE ||
                           parent->category == DISK_CAT_EXTERNAL_DRIVE)) {
                snprintf(page->usb_test_selected_volume, sizeof page->usb_test_selected_volume,
                         "%s", v->root_path);
                break;
            }
        }
        if (!page->usb_test_selected_volume[0]) {
            for (size_t i = 0; i < inv->volume_count; ++i) {
                if (!inv->volumes[i].is_read_only && inv->volumes[i].total_bytes > 0) {
                    snprintf(page->usb_test_selected_volume, sizeof page->usb_test_selected_volume,
                             "%s", inv->volumes[i].root_path);
                    break;
                }
            }
        }
    }
}

static void open_health_for_drive(disk_page_state *page, const disk_drive_info *d, int subview) {
    if (!page) return;
    if (d) {
        page->smart_selected_disk_index = d->disk_index;
        if (d->volume_count > 0 && !d->volumes[0].is_read_only) {
            snprintf(page->bench_selected_volume, sizeof page->bench_selected_volume,
                     "%s", d->volumes[0].root_path);
            snprintf(page->usb_test_selected_volume, sizeof page->usb_test_selected_volume,
                     "%s", d->volumes[0].root_path);
        }
    }
    page->health_subview = subview;
    page->active_tab = DISK_TAB_HEALTH;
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
    return page && (page->status.wipe_active || page->status.fix_active ||
                    page->status.bench_active || page->status.usb_test_active);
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
        reconcile_health_selections(page);
    }

    if (page->status.smart_generation != page->synced_smart_gen) {
        page->synced_smart_gen = page->status.smart_generation;
        page->smart_count = disk_service_copy_smart_all(page->service, page->smart_items,
                                                        DISK_SMART_MAX_CACHED);
    }

    if (page->status.bench_generation != page->synced_bench_gen) {
        page->synced_bench_gen = page->status.bench_generation;
        page->has_bench_result = disk_service_copy_bench_result(page->service, &page->bench_result);
    }

    if (page->status.usb_test_generation != page->synced_usb_test_gen) {
        page->synced_usb_test_gen = page->status.usb_test_generation;
        page->has_usb_test_result = disk_service_copy_usb_test_result(page->service, &page->usb_test_result);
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
        if (ev.is_bench) {
            if (chrome && ui) {
                if (ev.succeeded) {
                    app_chrome_notify(chrome, ui,
                                      ev.summary[0] ? ev.summary : "Disk speed benchmark completed.",
                                      CUI_TONE_SUCCESS);
                } else if (ev.cancelled) {
                    app_chrome_notify(chrome, ui,
                                      ev.summary[0] ? ev.summary : "Speed benchmark cancelled.",
                                      CUI_TONE_WARNING);
                } else {
                    app_chrome_notify(chrome, ui,
                                      ev.error[0] ? ev.error : "Disk speed benchmark failed.",
                                      CUI_TONE_DANGER);
                }
            }
        } else if (ev.is_usb_test) {
            if (chrome && ui) {
                if (ev.cancelled) {
                    app_chrome_notify(chrome, ui,
                                      ev.summary[0] ? ev.summary : "USB capacity test cancelled.",
                                      CUI_TONE_WARNING);
                } else if (ev.succeeded && ev.usb_genuine) {
                    app_chrome_notify(chrome, ui,
                                      ev.summary[0] ? ev.summary : "Genuine USB capacity verified.",
                                      CUI_TONE_SUCCESS);
                } else if (ev.succeeded) {
                    app_chrome_notify(chrome, ui,
                                      ev.summary[0] ? ev.summary : "Counterfeit / faulty storage detected!",
                                      CUI_TONE_DANGER);
                } else {
                    app_chrome_notify(chrome, ui,
                                      ev.error[0] ? ev.error : "USB capacity test failed.",
                                      CUI_TONE_DANGER);
                }
            }
        } else if (ev.is_virus_clean) {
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
    page->smart_selected_disk_index = -1;
    page->bench_size_preset = DISK_BENCH_SIZE_128MB;
    page->usb_test_mode = DISK_USB_TEST_QUICK;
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
    if (page->status.bench_active) {
        int pct = (int)(page->status.bench_progress * 100.0f + 0.5f);
        if (pct < 0) pct = 0;
        if (pct > 100) pct = 100;
        snprintf(page->badge_buf, sizeof page->badge_buf, "%d%%", pct);
        return page->badge_buf;
    }
    if (page->status.usb_test_active) {
        int pct = (int)(page->status.usb_test_progress * 100.0f + 0.5f);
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

static void draw_active_test_banner(disk_page_state *page, cui_ctx *ui, float pad_x) {
    if (!page->status.bench_active && !page->status.usb_test_active) return;

    bool is_bench = page->status.bench_active;
    cui_box(ui, .width = CUI_FILL, .pad_x = pad_x, .pad_top = 10) {
        cui_card(ui, .pad = 12, .gap = 8, .border_color = CUI_COLOR_ACCENT) {
            cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
                cui_spinner(ui, 15);
                char title[160];
                if (is_bench) {
                    snprintf(title, sizeof title, "Benchmarking %s",
                             page->status.bench_target[0] ? page->status.bench_target : "Volume");
                } else {
                    snprintf(title, sizeof title, "Testing Capacity on %s (%s)",
                             page->status.usb_test_target[0] ? page->status.usb_test_target : "Volume",
                             page->status.usb_test_mode == DISK_USB_TEST_FULL ? "Full Verify" : "Quick Spot-Check");
                }
                cui_text(ui, title, .font = CUI_FONT_MEDIUM, .size = 13);
                const char *phase = is_bench ? page->status.bench_phase : page->status.usb_test_phase;
                if (phase[0]) {
                    cui_badge(ui, phase, .tone = CUI_TONE_ACCENT, .size = CUI_SIZE_SM);
                }
                cui_spacer(ui);
                if (is_bench) {
                    if (cui_button(ui, page->status.bench_cancelling ? "Cancelling…" : "Cancel Benchmark",
                                   .icon = CUI_ICON_X, .variant = CUI_BUTTON_DANGER,
                                   .size = CUI_SIZE_SM, .disabled = page->status.bench_cancelling)) {
                        disk_service_cancel_benchmark(page->service);
                    }
                } else {
                    if (cui_button(ui, page->status.usb_test_cancelling ? "Cancelling…" : "Cancel Test",
                                   .icon = CUI_ICON_X, .variant = CUI_BUTTON_DANGER,
                                   .size = CUI_SIZE_SM, .disabled = page->status.usb_test_cancelling)) {
                        disk_service_cancel_usb_test(page->service);
                    }
                }
            }

            float prog = is_bench ? page->status.bench_progress : page->status.usb_test_progress;
            cui_progress(ui, prog, .tone = CUI_TONE_ACCENT, .height = 7.0f, .width = CUI_FILL);

            char meta[192];
            if (is_bench) {
                if (page->status.bench_live_mbps > 0.01) {
                    snprintf(meta, sizeof meta, "%.0f%% · Live throughput: %.1f MB/s · Unbuffered direct I/O",
                             (double)(prog * 100.0f), page->status.bench_live_mbps);
                } else {
                    snprintf(meta, sizeof meta, "%.0f%% · Running unbuffered storage benchmark…",
                             (double)(prog * 100.0f));
                }
            } else {
                char done_s[32], tot_s[32], spd_s[32], eta_s[32];
                winkit_format_bytes(page->status.usb_test_bytes_done, WINKIT_BYTES_DEFAULT, done_s, sizeof done_s);
                winkit_format_bytes(page->status.usb_test_bytes_total, WINKIT_BYTES_DEFAULT, tot_s, sizeof tot_s);
                disk_format_speed(page->status.usb_test_speed_bps, spd_s, sizeof spd_s);
                disk_format_eta(page->status.usb_test_eta_seconds, eta_s, sizeof eta_s);
                snprintf(meta, sizeof meta, "%.1f%% · %s / %s · Speed: %s · ETA: %s",
                         (double)(prog * 100.0f), done_s, tot_s, spd_s, eta_s);
            }
            cui_text(ui, meta, .size = 11.5f, .color = CUI_COLOR_TEXT_SECONDARY, .tabular = true);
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
            {
                const disk_smart_info *sm = find_smart_by_disk(page, d->disk_index);
                if (sm && sm->supported) {
                    char sbadge[48];
                    if (sm->status == DISK_SMART_HEALTHY && sm->has_temp) {
                        snprintf(sbadge, sizeof sbadge, "Healthy · %d°C", sm->temp_c);
                    } else if (sm->status == DISK_SMART_HEALTHY && sm->has_wear) {
                        snprintf(sbadge, sizeof sbadge, "Healthy · %u%%", (unsigned)sm->health_remaining);
                    } else {
                        snprintf(sbadge, sizeof sbadge, "S.M.A.R.T. %s", disk_smart_status_label(sm->status));
                    }
                    cui_badge(ui, sbadge, .icon = smart_status_icon(sm->status),
                              .tone = smart_status_tone(sm->status), .size = CUI_SIZE_SM);
                }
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
                        const disk_smart_info *sm = find_smart_by_disk(page, d->disk_index);
                        cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
                            cui_icon(ui, CUI_ICON_ACTIVITY, 14, CUI_COLOR_ACCENT);
                            cui_text(ui, "S.M.A.R.T. Health", .font = CUI_FONT_MEDIUM, .size = 12.5f);
                            if (sm) {
                                cui_badge(ui, disk_smart_status_label(sm->status),
                                          .icon = smart_status_icon(sm->status),
                                          .tone = smart_status_tone(sm->status), .size = CUI_SIZE_SM);
                            }
                            cui_spacer(ui);
                            if (cui_icon_button(ui, CUI_ICON_REFRESH_CW, .size = CUI_SIZE_SM,
                                                .loading = page->status.smart_busy,
                                                .tooltip = "Refresh S.M.A.R.T. health telemetry")) {
                                disk_service_request_smart_scan(page->service);
                            }
                        }
                        cui_separator(ui);
                        if (page->status.smart_busy && !sm) {
                            cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                                cui_spinner(ui, 14);
                                cui_muted(ui, "Reading S.M.A.R.T. / NVMe health telemetry…");
                            }
                        } else if (sm && sm->supported) {
                            cui_text(ui, sm->summary, .size = 11.5f, .color = CUI_COLOR_TEXT_SECONDARY);
                            draw_kv_row(ui, "Protocol", disk_smart_protocol_label(sm->protocol), false);
                            if (sm->has_wear) {
                                char wbuf[64];
                                snprintf(wbuf, sizeof wbuf, "%u%% Remaining (%u%% used)",
                                         (unsigned)sm->health_remaining, (unsigned)sm->wear_percent);
                                draw_kv_row(ui, "SSD Life / Wear", wbuf, true);
                                cui_tone wt = sm->wear_percent >= 95 ? CUI_TONE_DANGER
                                            : (sm->wear_percent >= 80 ? CUI_TONE_WARNING : CUI_TONE_SUCCESS);
                                cui_progress(ui, (float)sm->health_remaining / 100.0f,
                                             .tone = wt, .height = 5.0f, .width = CUI_FILL);
                            }
                            if (sm->has_temp) {
                                char tbuf[32];
                                snprintf(tbuf, sizeof tbuf, "%d °C", sm->temp_c);
                                draw_kv_row(ui, "Temperature", tbuf, true);
                            }
                            if (sm->has_power_on_hours) {
                                char hbuf[64];
                                snprintf(hbuf, sizeof hbuf, "%llu hrs (%llu days)",
                                         (unsigned long long)sm->power_on_hours,
                                         (unsigned long long)(sm->power_on_hours / 24ULL));
                                draw_kv_row(ui, "Power-On Hours", hbuf, true);
                            }
                            if (sm->has_power_cycles) {
                                char cbuf[32];
                                snprintf(cbuf, sizeof cbuf, "%llu", (unsigned long long)sm->power_cycles);
                                draw_kv_row(ui, "Power Cycles", cbuf, true);
                            }
                            if (sm->has_bytes_written) {
                                char tbw[32];
                                winkit_format_bytes(sm->bytes_written, WINKIT_BYTES_DECIMAL_DISK, tbw, sizeof tbw);
                                draw_kv_row(ui, "Total Written", tbw, true);
                            }
                            if (sm->has_bytes_read) {
                                char tbr[32];
                                winkit_format_bytes(sm->bytes_read, WINKIT_BYTES_DECIMAL_DISK, tbr, sizeof tbr);
                                draw_kv_row(ui, "Total Read", tbr, true);
                            }
                            if (sm->has_spare) {
                                char sbuf[48];
                                if (sm->has_spare_threshold) {
                                    snprintf(sbuf, sizeof sbuf, "%u%% (Threshold: %u%%)",
                                             (unsigned)sm->available_spare, (unsigned)sm->spare_threshold);
                                } else {
                                    snprintf(sbuf, sizeof sbuf, "%u%%", (unsigned)sm->available_spare);
                                }
                                draw_kv_row(ui, "Available Spare", sbuf, true);
                            }
                            if (sm->has_media_errors || sm->has_reallocated || sm->has_pending || sm->has_uncorrectable) {
                                char ebuf[128];
                                if (sm->protocol == DISK_SMART_PROTO_NVME) {
                                    snprintf(ebuf, sizeof ebuf, "%llu media · %llu unsafe shutdowns",
                                             (unsigned long long)sm->media_errors,
                                             (unsigned long long)sm->unsafe_shutdowns);
                                } else {
                                    snprintf(ebuf, sizeof ebuf, "%llu reallocated · %llu pending · %llu uncorrectable",
                                             (unsigned long long)sm->reallocated_sectors,
                                             (unsigned long long)sm->pending_sectors,
                                             (unsigned long long)sm->uncorrectable_sectors);
                                }
                                draw_kv_row(ui, "Errors / Sectors", ebuf, true);
                            }
                            if (cui_button(ui, "Full S.M.A.R.T. Report", .icon = CUI_ICON_ACTIVITY,
                                           .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM)) {
                                open_health_for_drive(page, d, DISK_HEALTH_VIEW_SMART);
                                page->inspector_open = false;
                            }
                        } else {
                            cui_muted(ui, (sm && sm->unavailable_reason[0])
                                          ? sm->unavailable_reason
                                          : "S.M.A.R.T. telemetry is unavailable for this drive (non-admin or USB bridge without passthrough).");
                        }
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
                        if (d->volume_count > 0 && !d->volumes[0].is_read_only) {
                            if (cui_button(ui, "Run Speed / USB Test", .icon = CUI_ICON_ZAP,
                                           .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM,
                                           .tooltip = "Benchmark real drive speed or verify genuine USB flash capacity")) {
                                bool prefer_usb = (d->category == DISK_CAT_USB_REMOVABLE ||
                                                   d->category == DISK_CAT_EXTERNAL_DRIVE);
                                open_health_for_drive(page, d, prefer_usb ? DISK_HEALTH_VIEW_USB : DISK_HEALTH_VIEW_BENCH);
                                page->inspector_open = false;
                            }
                        }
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

/* ---------------- Tab 2: Health & Tests (S.M.A.R.T., Speed Benchmark, Fake USB Tester) ---------------- */

static void draw_health_smart_view(disk_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    const disk_inventory *inv = &page->inventory;

    if (!page->status.is_admin) {
        cui_card(ui, .pad = 10, .gap = 8) {
            cui_row(ui, .width = CUI_FILL, .gap = 10, .align = CUI_ALIGN_CENTER, .wrap = true) {
                cui_icon(ui, CUI_ICON_SHIELD, 16, CUI_COLOR_INFO);
                cui_column(ui, .width = CUI_FILL, .min_width = 180.0f, .gap = 2) {
                    cui_text(ui, "Run as Administrator for Complete S.M.A.R.T. Access",
                             .font = CUI_FONT_MEDIUM, .size = 12.5f);
                    cui_text(ui, "NVMe health logs often work in standard mode, while ATA / SATA S.M.A.R.T. attribute tables require Administrator privileges.",
                             .size = 11.5f, .color = CUI_COLOR_TEXT_SECONDARY);
                }
                if (cui_button(ui, "Restart as Administrator", .icon = CUI_ICON_SHIELD,
                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                    if (chrome) app_chrome_relaunch_as_admin(chrome, ui, "disk-tools");
                }
            }
        }
    }

    /* Drive selector + Refresh S.M.A.R.T. */
    cui_card(ui, .pad = 12, .gap = 10) {
        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
            if (inv->drive_count > 0) {
                enum { MAX_SEL = 32 };
                const char *labels[MAX_SEL];
                char label_bufs[MAX_SEL][192];
                int disk_ids[MAX_SEL];
                size_t cnt = inv->drive_count < MAX_SEL ? inv->drive_count : MAX_SEL;
                int sel_idx = 0;

                for (size_t i = 0; i < cnt; ++i) {
                    const disk_drive_info *d = &inv->drives[i];
                    const disk_smart_info *sm = find_smart_by_disk(page, d->disk_index);
                    char cap_s[32];
                    winkit_format_bytes(d->size_bytes, WINKIT_BYTES_DECIMAL_DISK, cap_s, sizeof cap_s);
                    snprintf(label_bufs[i], sizeof label_bufs[i], "Disk %d — %s (%s · %s)%s%s%s",
                             d->disk_index, d->model, d->bus_type, cap_s,
                             sm ? " [" : "",
                             sm ? disk_smart_status_label(sm->status) : "",
                             sm ? "]" : "");
                    labels[i] = label_bufs[i];
                    disk_ids[i] = d->disk_index;
                    if (d->disk_index == page->smart_selected_disk_index) sel_idx = (int)i;
                }

                cui_box(ui, .width = CUI_FILL, .min_width = 220.0f) {
                    if (cui_select(ui, "smart-drive-sel", labels, (int)cnt, &sel_idx,
                                   .label = "Physical Drive", .width = CUI_FILL)) {
                        if (sel_idx >= 0 && (size_t)sel_idx < cnt) {
                            page->smart_selected_disk_index = disk_ids[sel_idx];
                        }
                    }
                }
            } else {
                cui_muted(ui, "No physical drives detected.");
            }

            if (cui_button(ui, "Refresh S.M.A.R.T.", .icon = CUI_ICON_REFRESH_CW,
                           .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                           .loading = page->status.smart_busy,
                           .disabled = page->status.scan_busy)) {
                disk_service_request_smart_scan(page->service);
            }
        }
    }

    const disk_drive_info *dk = find_drive_by_index(inv, page->smart_selected_disk_index);
    const disk_smart_info *sm = dk ? find_smart_by_disk(page, dk->disk_index) : NULL;

    if (!dk) {
        cui_empty_state(ui, "No physical drives detected",
                        .icon = CUI_ICON_DATABASE,
                        .description = "Click Refresh to enumerate connected NVMe, SATA, and USB storage.");
    } else if (page->status.smart_busy && !sm) {
        cui_card(ui, .pad = 24, .gap = 10) {
            cui_column(ui, .width = CUI_FILL, .align = CUI_ALIGN_CENTER, .gap = 8) {
                cui_spinner(ui, 22);
                cui_muted(ui, "Querying NVMe Health Log & ATA S.M.A.R.T. attributes…");
            }
        }
    } else if (!sm || !sm->supported) {
        cui_alert(ui, "S.M.A.R.T. Health Unavailable",
                  .description = (sm && sm->unavailable_reason[0])
                      ? sm->unavailable_reason
                      : "This drive or USB/virtual bridge does not expose native S.M.A.R.T. telemetry.",
                  .tone = CUI_TONE_NEUTRAL, .icon = CUI_ICON_CIRCLE_HELP);

        if (dk->volume_count > 0 && !dk->volumes[0].is_read_only) {
            cui_card(ui, .pad = 12, .gap = 8, .muted = true) {
                cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
                    cui_text(ui, "You can still benchmark speed or test genuine flash capacity on this drive's mounted volume.",
                             .size = 12, .color = CUI_COLOR_TEXT_SECONDARY, .width = CUI_FILL);
                    if (cui_button(ui, "Speed Benchmark##sm-unavail", .icon = CUI_ICON_ZAP,
                                   .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                        open_health_for_drive(page, dk, DISK_HEALTH_VIEW_BENCH);
                    }
                    if (cui_button(ui, "Fake USB Test##sm-unavail", .icon = CUI_ICON_BADGE_CHECK,
                                   .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM)) {
                        open_health_for_drive(page, dk, DISK_HEALTH_VIEW_USB);
                    }
                }
            }
        }
    } else {
        /* Health Verdict Card */
        cui_color border_col = sm->status == DISK_SMART_CRITICAL ? CUI_COLOR_DANGER
                             : (sm->status == DISK_SMART_CAUTION ? CUI_COLOR_WARNING : CUI_COLOR_SUCCESS);
        cui_card(ui, .pad = 14, .gap = 8, .border_color = border_col) {
            cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
                cui_badge(ui, disk_smart_status_label(sm->status),
                          .icon = smart_status_icon(sm->status),
                          .tone = smart_status_tone(sm->status), .solid = true);
                char head[200];
                snprintf(head, sizeof head, "Disk %d — %s", dk->disk_index, dk->model);
                cui_text(ui, head, .font = CUI_FONT_MEDIUM, .size = 14);
                cui_badge(ui, disk_smart_protocol_label(sm->protocol),
                          .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                cui_spacer(ui);
                if (dk->volume_count > 0 && !dk->volumes[0].is_read_only) {
                    if (cui_button(ui, "Benchmark Drive", .icon = CUI_ICON_ZAP,
                                   .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM)) {
                        open_health_for_drive(page, dk, DISK_HEALTH_VIEW_BENCH);
                    }
                }
            }
            cui_text(ui, sm->summary, .size = 12.5f, .color = CUI_COLOR_TEXT_SECONDARY);
            {
                char sub[220];
                snprintf(sub, sizeof sub, "%s · %s · Firmware: %s%s%s",
                         dk->device_path, dk->media_type,
                         dk->firmware[0] ? dk->firmware : "—",
                         dk->serial[0] ? " · S/N: " : "", dk->serial);
                cui_text(ui, sub, .font = CUI_FONT_MONO, .size = 11, .color = CUI_COLOR_TEXT_MUTED);
            }
        }

        /* 4 KPI Metric Cards */
        cui_box(ui, .dir = CUI_GRID, .columns = narrow ? 2 : 4, .min_column_width = 155.0f, .gap = 10) {
            /* 1. Health Remaining / Wear */
            cui_card(ui, .pad = 12, .gap = 5) {
                cui_text(ui, sm->has_wear ? "Health Remaining" : "Drive Status",
                         .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED);
                if (sm->has_wear) {
                    char hv[24], wm[48];
                    snprintf(hv, sizeof hv, "%u%%", (unsigned)sm->health_remaining);
                    snprintf(wm, sizeof wm, "%u%% wear used", (unsigned)sm->wear_percent);
                    cui_text(ui, hv, .font = CUI_FONT_DISPLAY, .size = 22, .tabular = true);
                    cui_tone wt = sm->wear_percent >= 95 ? CUI_TONE_DANGER
                                : (sm->wear_percent >= 80 ? CUI_TONE_WARNING : CUI_TONE_SUCCESS);
                    cui_progress(ui, (float)sm->health_remaining / 100.0f,
                                 .tone = wt, .height = 5.0f, .width = CUI_FILL);
                    cui_text(ui, wm, .size = 11, .color = CUI_COLOR_TEXT_MUTED);
                } else {
                    cui_text(ui, disk_smart_status_label(sm->status),
                             .font = CUI_FONT_DISPLAY, .size = 20,
                             .color = sm->status == DISK_SMART_CRITICAL ? CUI_COLOR_DANGER
                                    : (sm->status == DISK_SMART_CAUTION ? CUI_COLOR_WARNING : CUI_COLOR_SUCCESS));
                    cui_text(ui, sm->predict_failure ? "Failure predicted" : "No wear counter",
                             .size = 11, .color = CUI_COLOR_TEXT_MUTED);
                }
            }

            /* 2. Temperature */
            cui_card(ui, .pad = 12, .gap = 5) {
                cui_text(ui, "Temperature", .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED);
                if (sm->has_temp) {
                    char tv[24];
                    snprintf(tv, sizeof tv, "%d °C", sm->temp_c);
                    cui_text(ui, tv, .font = CUI_FONT_DISPLAY, .size = 22,
                             .color = temp_c_color(sm->temp_c), .tabular = true);
                    const char *tstate = sm->temp_c >= 75 ? "Critical thermal range"
                                       : (sm->temp_c >= 65 ? "High — check airflow"
                                       : (sm->temp_c >= 55 ? "Warm under load" : "Normal operating temp"));
                    cui_text(ui, tstate, .size = 11, .color = CUI_COLOR_TEXT_MUTED);
                } else {
                    cui_text(ui, "—", .font = CUI_FONT_DISPLAY, .size = 22, .color = CUI_COLOR_TEXT_MUTED);
                    cui_text(ui, "Sensor unavailable", .size = 11, .color = CUI_COLOR_TEXT_MUTED);
                }
            }

            /* 3. Total Bytes Written (TBW) */
            cui_card(ui, .pad = 12, .gap = 5) {
                cui_text(ui, "Total Written (TBW)", .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED);
                if (sm->has_bytes_written) {
                    char tbw[32], tbr_line[64];
                    winkit_format_bytes(sm->bytes_written, WINKIT_BYTES_DECIMAL_DISK, tbw, sizeof tbw);
                    cui_text(ui, tbw, .font = CUI_FONT_DISPLAY, .size = 21, .tabular = true, .nowrap = true);
                    if (sm->has_bytes_read) {
                        char tbr[32];
                        winkit_format_bytes(sm->bytes_read, WINKIT_BYTES_DECIMAL_DISK, tbr, sizeof tbr);
                        snprintf(tbr_line, sizeof tbr_line, "Read: %s", tbr);
                    } else {
                        snprintf(tbr_line, sizeof tbr_line, "Host writes counter");
                    }
                    cui_text(ui, tbr_line, .size = 11, .color = CUI_COLOR_TEXT_MUTED);
                } else {
                    cui_text(ui, "—", .font = CUI_FONT_DISPLAY, .size = 22, .color = CUI_COLOR_TEXT_MUTED);
                    cui_text(ui, "Not reported by drive", .size = 11, .color = CUI_COLOR_TEXT_MUTED);
                }
            }

            /* 4. Power-On Hours */
            cui_card(ui, .pad = 12, .gap = 5) {
                cui_text(ui, "Power-On Hours", .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED);
                if (sm->has_power_on_hours) {
                    char hv[32], dsub[64];
                    snprintf(hv, sizeof hv, "%llu h", (unsigned long long)sm->power_on_hours);
                    cui_text(ui, hv, .font = CUI_FONT_DISPLAY, .size = 22, .tabular = true);
                    if (sm->has_power_cycles) {
                        snprintf(dsub, sizeof dsub, "%llu days · %llu cycles",
                                 (unsigned long long)(sm->power_on_hours / 24ULL),
                                 (unsigned long long)sm->power_cycles);
                    } else {
                        snprintf(dsub, sizeof dsub, "%llu days active",
                                 (unsigned long long)(sm->power_on_hours / 24ULL));
                    }
                    cui_text(ui, dsub, .size = 11, .color = CUI_COLOR_TEXT_MUTED);
                } else {
                    cui_text(ui, "—", .font = CUI_FONT_DISPLAY, .size = 22, .color = CUI_COLOR_TEXT_MUTED);
                    cui_text(ui, "Not reported by drive", .size = 11, .color = CUI_COLOR_TEXT_MUTED);
                }
            }
        }

        /* Detailed Telemetry Breakdown */
        cui_card(ui, .pad = 12, .gap = 6) {
            cui_text(ui, sm->protocol == DISK_SMART_PROTO_NVME
                         ? "NVMe Health Log (Page 0x02) Telemetry"
                         : "ATA / SATA S.M.A.R.T. Reliability Summary",
                     .font = CUI_FONT_MEDIUM, .size = 13);
            cui_separator(ui);
            if (sm->protocol == DISK_SMART_PROTO_NVME) {
                char cw_str[128], spare_s[48], wear_s[48], cyc_s[32], uns_s[32], med_s[32], err_s[32];
                disk_smart_format_nvme_warnings(sm->critical_warning, cw_str, sizeof cw_str);
                snprintf(spare_s, sizeof spare_s, "%u%% (Threshold: %u%%)",
                         (unsigned)sm->available_spare, (unsigned)sm->spare_threshold);
                snprintf(wear_s, sizeof wear_s, "%u%% used (%u%% remaining)",
                         (unsigned)sm->wear_percent, (unsigned)sm->health_remaining);
                snprintf(cyc_s, sizeof cyc_s, "%llu", (unsigned long long)sm->power_cycles);
                snprintf(uns_s, sizeof uns_s, "%llu", (unsigned long long)sm->unsafe_shutdowns);
                snprintf(med_s, sizeof med_s, "%llu", (unsigned long long)sm->media_errors);
                snprintf(err_s, sizeof err_s, "%llu", (unsigned long long)sm->error_log_entries);

                draw_kv_row(ui, "Critical Warning", cw_str, true);
                if (sm->has_spare) draw_kv_row(ui, "Available Spare", spare_s, true);
                if (sm->has_wear) draw_kv_row(ui, "Percentage Used", wear_s, true);
                draw_kv_row(ui, "Power Cycles", cyc_s, true);
                draw_kv_row(ui, "Unsafe Shutdowns", uns_s, true);
                draw_kv_row(ui, "Media Errors", med_s, true);
                draw_kv_row(ui, "Error Log Entries", err_s, true);
            } else {
                char r_s[32], p_s[32], u_s[32], c_s[32];
                snprintf(r_s, sizeof r_s, "%llu", (unsigned long long)sm->reallocated_sectors);
                snprintf(p_s, sizeof p_s, "%llu", (unsigned long long)sm->pending_sectors);
                snprintf(u_s, sizeof u_s, "%llu", (unsigned long long)sm->uncorrectable_sectors);
                snprintf(c_s, sizeof c_s, "%llu", (unsigned long long)sm->power_cycles);

                draw_kv_row(ui, "Failure Prediction", sm->predict_failure ? "CRITICAL: Failure Predicted" : "OK (No failure predicted)", false);
                if (sm->has_reallocated) draw_kv_row(ui, "Reallocated (0x05)", r_s, true);
                if (sm->has_pending) draw_kv_row(ui, "Pending (0xC5)", p_s, true);
                if (sm->has_uncorrectable) draw_kv_row(ui, "Uncorrectable (0xC6)", u_s, true);
                if (sm->has_power_cycles) draw_kv_row(ui, "Power Cycles (0x0C)", c_s, true);
            }
        }

        /* Full ATA S.M.A.R.T. Attribute Table */
        if (sm->attr_count > 0) {
            cui_card(ui, .pad = 12, .gap = 8) {
                char tbl_title[64];
                snprintf(tbl_title, sizeof tbl_title, "S.M.A.R.T. Attributes (%zu)", sm->attr_count);
                cui_text(ui, tbl_title, .font = CUI_FONT_MEDIUM, .size = 13);

                const cui_table_column cols[] = {
                    { "ID",        CUI_PX(58),  CUI_TEXT_LEFT,  false },
                    { "Attribute", CUI_FILL,    CUI_TEXT_LEFT,  false },
                    { "Current",   CUI_PX(70),  CUI_TEXT_RIGHT, false },
                    { "Worst",     CUI_PX(64),  CUI_TEXT_RIGHT, false },
                    { "Thresh",    CUI_PX(64),  CUI_TEXT_RIGHT, false },
                    { "Raw Value", CUI_PX(120), CUI_TEXT_RIGHT, false },
                    { "Status",    CUI_PX(84),  CUI_TEXT_LEFT,  false },
                };
                cui_table(ui, "disk-smart-attrs", cols, 7,
                          .height = CUI_PX(280), .striped = true, .compact = true) {
                    for (size_t i = 0; i < sm->attr_count; ++i) {
                        const disk_smart_attr *a = &sm->attrs[i];
                        bool fail = ((a->flags & 0x0001u) != 0) && a->has_threshold &&
                                    a->threshold > 0 && a->current > 0 && a->current <= a->threshold;
                        bool warn = ((a->id == 0x05 || a->id == 0xC5 || a->id == 0xC6) &&
                                     (a->raw_value & 0xFFFFFFFFULL) > 0);
                        cui_table_row(ui, false);
                        cui_table_cell_textf(ui, "0x%02X", (unsigned)a->id);
                        cui_table_cell_text(ui, a->name);
                        cui_table_cell_textf(ui, "%u", (unsigned)a->current);
                        cui_table_cell_textf(ui, "%u", (unsigned)a->worst);
                        if (a->has_threshold) {
                            cui_table_cell_textf(ui, "%u", (unsigned)a->threshold);
                        } else {
                            cui_table_cell_text(ui, "—");
                        }
                        cui_table_cell_textf(ui, "%llu", (unsigned long long)a->raw_value);
                        cui_table_cell(ui);
                        cui_badge(ui, fail ? "Critical" : (warn ? "Caution" : "OK"),
                                  .tone = fail ? CUI_TONE_DANGER : (warn ? CUI_TONE_WARNING : CUI_TONE_SUCCESS),
                                  .size = CUI_SIZE_SM);
                    }
                }
            }
        }
    }
}

static void draw_health_bench_view(disk_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    const disk_inventory *inv = &page->inventory;
    bool busy = disk_op_busy(page);
    bool running = page->status.bench_active;

    cui_alert(ui, "Quick Unbuffered Disk Speed Benchmark",
              .description = "Measures real Sequential Read/Write and Random 4K IOPS using direct unbuffered write-through I/O (FILE_FLAG_NO_BUFFERING | FILE_FLAG_WRITE_THROUGH) to bypass RAM cache. The hidden temporary test file is always deleted automatically.",
              .tone = CUI_TONE_INFO, .icon = CUI_ICON_ZAP);

    /* Benchmark Configuration Card */
    cui_card(ui, .pad = 14, .gap = 12) {
        enum { MAX_VOLS = 32 };
        const char *vol_labels[MAX_VOLS];
        char vol_bufs[MAX_VOLS][128];
        const disk_volume_info *vols[MAX_VOLS];
        size_t vcnt = 0;
        int sel_v = 0;

        for (size_t i = 0; i < inv->volume_count && vcnt < MAX_VOLS; ++i) {
            const disk_volume_info *v = &inv->volumes[i];
            if (v->is_read_only || v->total_bytes == 0) continue;
            char free_s[32];
            winkit_format_bytes(v->free_bytes, WINKIT_BYTES_DEFAULT, free_s, sizeof free_s);
            const disk_drive_info *parent = find_drive_by_index(inv, v->disk_index);
            snprintf(vol_bufs[vcnt], sizeof vol_bufs[vcnt], "%s %s (%s · %s free)%s%s",
                     v->root_path,
                     v->label[0] ? v->label : "Local Volume",
                     v->filesystem[0] ? v->filesystem : "Volume",
                     free_s,
                     parent ? " — " : "",
                     parent ? parent->media_type : "");
            vol_labels[vcnt] = vol_bufs[vcnt];
            vols[vcnt] = v;
            if (winkit_str_eq_ci(v->root_path, page->bench_selected_volume)) sel_v = (int)vcnt;
            vcnt++;
        }

        const disk_volume_info *chosen = (vcnt > 0 && sel_v >= 0 && (size_t)sel_v < vcnt) ? vols[sel_v] : NULL;
        uint64_t test_bytes = disk_bench_preset_bytes(page->bench_size_preset);
        bool enough_space = chosen && chosen->free_bytes >= (test_bytes + 64ULL * 1024ULL * 1024ULL);

        cui_row(ui, .width = CUI_FILL, .gap = 12, .align = CUI_ALIGN_END, .wrap = true) {
            cui_box(ui, .width = CUI_FILL, .min_width = 220.0f) {
                if (vcnt > 0) {
                    if (cui_select(ui, "bench-vol-sel", vol_labels, (int)vcnt, &sel_v,
                                   .label = "Target Volume", .disabled = busy, .width = CUI_FILL)) {
                        if (sel_v >= 0 && (size_t)sel_v < vcnt) {
                            snprintf(page->bench_selected_volume, sizeof page->bench_selected_volume,
                                     "%s", vols[sel_v]->root_path);
                            chosen = vols[sel_v];
                            enough_space = chosen->free_bytes >= (test_bytes + 64ULL * 1024ULL * 1024ULL);
                        }
                    }
                } else {
                    cui_muted(ui, "No writable mounted volumes available.");
                }
            }

            cui_column(ui, .gap = 4) {
                cui_text(ui, "Test File Size", .size = 11.5f, .color = CUI_COLOR_TEXT_SECONDARY);
                static const char *const sz_labels[DISK_BENCH_SIZE_COUNT] = { "64 MB", "128 MB", "256 MB" };
                if (!busy) {
                    cui_segmented(ui, "bench-size-seg", sz_labels, DISK_BENCH_SIZE_COUNT,
                                  &page->bench_size_preset, .size = CUI_SIZE_SM);
                } else {
                    cui_badge(ui, disk_bench_preset_label(page->bench_size_preset),
                              .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                }
            }

            if (running) {
                if (cui_button(ui, page->status.bench_cancelling ? "Cancelling…" : "Cancel Benchmark",
                               .icon = CUI_ICON_X, .variant = CUI_BUTTON_DANGER,
                               .disabled = page->status.bench_cancelling)) {
                    disk_service_cancel_benchmark(page->service);
                }
            } else {
                if (cui_button(ui, "Start Benchmark", .icon = CUI_ICON_PLAY,
                               .variant = CUI_BUTTON_PRIMARY,
                               .disabled = busy || !chosen || !enough_space)) {
                    disk_bench_request req;
                    memset(&req, 0, sizeof req);
                    snprintf(req.volume_root, sizeof req.volume_root, "%s", chosen->root_path);
                    req.test_size_bytes = disk_bench_preset_bytes(page->bench_size_preset);
                    char berr[256] = { 0 };
                    if (disk_service_start_benchmark(page->service, &req, berr, sizeof berr)) {
                        if (chrome) app_chrome_notify(chrome, ui, "Disk speed benchmark started.", CUI_TONE_INFO);
                    } else if (chrome) {
                        app_chrome_notify(chrome, ui, berr[0] ? berr : "Could not start benchmark.", CUI_TONE_DANGER);
                    }
                }
            }
        }

        if (chosen && !enough_space) {
            cui_text(ui, "Selected volume does not have enough free space for this test size (needs test size + 64 MB headroom).",
                     .size = 11.5f, .color = CUI_COLOR_WARNING);
        }
    }

    /* Results Card */
    if (page->has_bench_result) {
        const disk_bench_result *r = &page->bench_result;
        if (r->cancelled) {
            cui_alert(ui, "Benchmark Cancelled",
                      .description = r->summary[0] ? r->summary : "Temporary test file deleted.",
                      .tone = CUI_TONE_WARNING);
        } else if (!r->completed) {
            cui_alert(ui, "Benchmark Failed",
                      .description = r->error[0] ? r->error : "Could not complete disk speed benchmark.",
                      .tone = CUI_TONE_DANGER);
        } else {
            cui_card(ui, .pad = 14, .gap = 12) {
                cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
                    cui_icon(ui, CUI_ICON_CHART_BAR, 16, CUI_COLOR_ACCENT);
                    char hdr[128];
                    snprintf(hdr, sizeof hdr, "Benchmark Results — %s", r->volume_root);
                    cui_text(ui, hdr, .font = CUI_FONT_MEDIUM, .size = 14);
                    if (r->tier_label[0]) {
                        cui_badge(ui, r->tier_label, .tone = CUI_TONE_ACCENT, .size = CUI_SIZE_SM);
                    }
                    cui_badge(ui, r->unbuffered ? "Direct Unbuffered I/O" : "Write-Through I/O",
                              .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                    cui_spacer(ui);
                    char dur[64], sz_s[32];
                    winkit_format_bytes(r->test_size_bytes, WINKIT_BYTES_EXACT_WHOLE, sz_s, sizeof sz_s);
                    snprintf(dur, sizeof dur, "%s · %.1fs", sz_s, r->elapsed_seconds);
                    cui_text(ui, dur, .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED, .tabular = true);
                }

                cui_box(ui, .dir = CUI_GRID, .columns = narrow ? 1 : 2, .min_column_width = 210.0f, .gap = 10) {
                    /* Sequential Read */
                    cui_card(ui, .pad = 12, .gap = 6, .muted = true) {
                        cui_text(ui, "Sequential Read (1 MiB)", .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
                        char val[48];
                        snprintf(val, sizeof val, "%.1f MB/s", r->seq_read_mbps);
                        cui_text(ui, val, .font = CUI_FONT_DISPLAY, .size = 24, .tabular = true);
                        float frac = (float)(r->seq_read_mbps / 5000.0);
                        if (frac > 1.0f) frac = 1.0f;
                        if (frac < 0.03f && r->seq_read_mbps > 0.0) frac = 0.03f;
                        cui_progress(ui, frac, .tone = CUI_TONE_SUCCESS, .height = 6.0f, .width = CUI_FILL);
                    }

                    /* Sequential Write */
                    cui_card(ui, .pad = 12, .gap = 6, .muted = true) {
                        cui_text(ui, "Sequential Write (1 MiB)", .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
                        char val[48];
                        snprintf(val, sizeof val, "%.1f MB/s", r->seq_write_mbps);
                        cui_text(ui, val, .font = CUI_FONT_DISPLAY, .size = 24, .tabular = true);
                        float frac = (float)(r->seq_write_mbps / 5000.0);
                        if (frac > 1.0f) frac = 1.0f;
                        if (frac < 0.03f && r->seq_write_mbps > 0.0) frac = 0.03f;
                        cui_progress(ui, frac, .tone = CUI_TONE_ACCENT, .height = 6.0f, .width = CUI_FILL);
                    }

                    /* Random 4K Read */
                    cui_card(ui, .pad = 12, .gap = 6, .muted = true) {
                        cui_text(ui, "Random 4K Read", .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
                        char val[48], sub[48];
                        snprintf(val, sizeof val, "%.1f MB/s", r->rand4k_read_mbps);
                        snprintf(sub, sizeof sub, "%.0f IOPS", r->rand4k_read_iops);
                        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_END) {
                            cui_text(ui, val, .font = CUI_FONT_DISPLAY, .size = 22, .tabular = true);
                            cui_badge(ui, sub, .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
                        }
                        float frac = (float)(r->rand4k_read_iops / 25000.0);
                        if (frac > 1.0f) frac = 1.0f;
                        if (frac < 0.03f && r->rand4k_read_iops > 0.0) frac = 0.03f;
                        cui_progress(ui, frac, .tone = CUI_TONE_INFO, .height = 6.0f, .width = CUI_FILL);
                    }

                    /* Random 4K Write */
                    cui_card(ui, .pad = 12, .gap = 6, .muted = true) {
                        cui_text(ui, "Random 4K Write", .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
                        char val[48], sub[48];
                        snprintf(val, sizeof val, "%.1f MB/s", r->rand4k_write_mbps);
                        snprintf(sub, sizeof sub, "%.0f IOPS", r->rand4k_write_iops);
                        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_END) {
                            cui_text(ui, val, .font = CUI_FONT_DISPLAY, .size = 22, .tabular = true);
                            cui_badge(ui, sub, .tone = CUI_TONE_ACCENT, .size = CUI_SIZE_SM);
                        }
                        float frac = (float)(r->rand4k_write_iops / 25000.0);
                        if (frac > 1.0f) frac = 1.0f;
                        if (frac < 0.03f && r->rand4k_write_iops > 0.0) frac = 0.03f;
                        cui_progress(ui, frac, .tone = CUI_TONE_ACCENT, .height = 6.0f, .width = CUI_FILL);
                    }
                }
            }
        }
    } else if (!running) {
        cui_card(ui, .pad = 18, .gap = 6, .muted = true) {
            cui_empty_state(ui, "Ready to Benchmark",
                            .icon = CUI_ICON_ZAP,
                            .description = "Select any mounted drive and click Start Benchmark to measure real uncached sequential throughput and 4K random IOPS.");
        }
    }
}

static void draw_health_usb_view(disk_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    const disk_inventory *inv = &page->inventory;
    bool busy = disk_op_busy(page);
    bool running = page->status.usb_test_active;

    cui_alert(ui, "Fake USB & SD Card Capacity Tester (H2testw / ValiDrive Style)",
              .description = "Detects counterfeit USB flash drives, fake SD cards, and failing flash storage by writing uniquely signed blocks (session nonce + exact byte offset + checksum) into an isolated temp folder, flushing to hardware, and verifying every 4 KiB page on uncached readback. Never modifies existing user files.",
              .tone = CUI_TONE_INFO, .icon = CUI_ICON_BADGE_CHECK);

    /* Target Volume & Mode Card */
    cui_card(ui, .pad = 14, .gap = 12) {
        enum { MAX_VOLS = 32 };
        const char *vol_labels[MAX_VOLS];
        char vol_bufs[MAX_VOLS][144];
        const disk_volume_info *vols[MAX_VOLS];
        size_t vcnt = 0;
        int sel_v = 0;

        for (size_t i = 0; i < inv->volume_count && vcnt < MAX_VOLS; ++i) {
            const disk_volume_info *v = &inv->volumes[i];
            if (v->is_read_only || v->total_bytes == 0) continue;
            char free_s[32], tot_s[32];
            winkit_format_bytes(v->free_bytes, WINKIT_BYTES_DEFAULT, free_s, sizeof free_s);
            winkit_format_bytes(v->total_bytes, WINKIT_BYTES_DEFAULT, tot_s, sizeof tot_s);
            const disk_drive_info *parent = find_drive_by_index(inv, v->disk_index);
            const char *tag = v->is_system_volume ? "System Drive"
                            : (parent ? disk_category_short_label(parent->category) : "Drive");
            snprintf(vol_bufs[vcnt], sizeof vol_bufs[vcnt], "%s %s [%s] — %s free of %s",
                     v->root_path,
                     v->label[0] ? v->label : "Volume",
                     tag, free_s, tot_s);
            vol_labels[vcnt] = vol_bufs[vcnt];
            vols[vcnt] = v;
            if (winkit_str_eq_ci(v->root_path, page->usb_test_selected_volume)) sel_v = (int)vcnt;
            vcnt++;
        }

        const disk_volume_info *chosen = (vcnt > 0 && sel_v >= 0 && (size_t)sel_v < vcnt) ? vols[sel_v] : NULL;

        if (vcnt > 0) {
            if (cui_select(ui, "usb-test-vol-sel", vol_labels, (int)vcnt, &sel_v,
                           .label = "Target Volume (Removable / USB Recommended)",
                           .disabled = busy, .width = CUI_FILL)) {
                if (sel_v >= 0 && (size_t)sel_v < vcnt) {
                    snprintf(page->usb_test_selected_volume, sizeof page->usb_test_selected_volume,
                             "%s", vols[sel_v]->root_path);
                    chosen = vols[sel_v];
                }
            }
        } else {
            cui_muted(ui, "No writable mounted volumes detected. Plug in a USB drive and click Refresh.");
        }

        if (chosen && chosen->is_system_volume) {
            cui_alert(ui, "System Drive Selected",
                      .description = "This test is designed primarily for USB flash drives, SD cards, and external drives. Existing files will NOT be touched and 256 MB of free headroom is reserved, but Full Free-Space Verify on a large system SSD can take a long time and add SSD write wear.",
                      .tone = CUI_TONE_WARNING, .icon = CUI_ICON_TRIANGLE_ALERT);
        }

        cui_text(ui, "Test Mode", .font = CUI_FONT_MEDIUM, .size = 12.5f);
        static const cui_choice mode_choices[DISK_USB_TEST_MODE_COUNT] = {
            {
                .title = "Quick Spot-Check",
                .description = "Writes & verifies up to 256 MiB of uniquely tagged 1 MiB blocks with write-through flush and uncached readback. Fast detection of faulty flash, black-hole writes, and small-buffer fakes.",
                .icon = CUI_ICON_ZAP,
                .badge = "Fast",
            },
            {
                .title = "Full Free-Space Verify",
                .description = "Fills all available free space with 64 MiB tagged chunk files (nonce + offset + hash), flushes to flash, then verifies every 4 KiB sector. Definitively exposes wrap-around counterfeit drives.",
                .icon = CUI_ICON_BADGE_CHECK,
                .badge = "Thorough",
            },
        };
        if (!busy) {
            cui_radio_cards(ui, "usb-test-mode-cards", mode_choices, DISK_USB_TEST_MODE_COUNT,
                            &page->usb_test_mode, .columns = narrow ? 1 : 2);
        } else {
            cui_text(ui, mode_choices[page->usb_test_mode].title,
                     .font = CUI_FONT_MEDIUM, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
        }

        cui_row(ui, .width = CUI_FILL, .gap = 10, .align = CUI_ALIGN_CENTER, .wrap = true) {
            if (chosen) {
                char info_line[160], free_s[32];
                winkit_format_bytes(chosen->free_bytes, WINKIT_BYTES_DEFAULT, free_s, sizeof free_s);
                snprintf(info_line, sizeof info_line,
                         "Target: %s (%s free) · Temp folder deleted automatically on finish or cancel.",
                         chosen->root_path, free_s);
                cui_text(ui, info_line, .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED, .width = CUI_FILL);
            } else {
                cui_spacer(ui);
            }

            if (running) {
                if (cui_button(ui, page->status.usb_test_cancelling ? "Cancelling…" : "Cancel Capacity Test",
                               .icon = CUI_ICON_X, .variant = CUI_BUTTON_DANGER,
                               .disabled = page->status.usb_test_cancelling)) {
                    disk_service_cancel_usb_test(page->service);
                }
            } else {
                bool can_run = chosen && chosen->free_bytes > (4ULL * 1024ULL * 1024ULL);
                if (cui_button(ui, "Start Capacity Test", .icon = CUI_ICON_PLAY,
                               .variant = CUI_BUTTON_PRIMARY,
                               .disabled = busy || !can_run)) {
                    disk_usb_test_request req;
                    memset(&req, 0, sizeof req);
                    snprintf(req.volume_root, sizeof req.volume_root, "%s", chosen->root_path);
                    req.mode = (disk_usb_test_mode)page->usb_test_mode;
                    char uerr[256] = { 0 };
                    if (disk_service_start_usb_test(page->service, &req, uerr, sizeof uerr)) {
                        if (chrome) app_chrome_notify(chrome, ui, "USB capacity verification started.", CUI_TONE_INFO);
                    } else if (chrome) {
                        app_chrome_notify(chrome, ui, uerr[0] ? uerr : "Could not start capacity test.", CUI_TONE_DANGER);
                    }
                }
            }
        }
    }

    /* Verification Verdict & Metrics */
    if (page->has_usb_test_result && page->usb_test_result.verdict != DISK_USB_VERDICT_NONE) {
        const disk_usb_test_result *r = &page->usb_test_result;
        bool is_genuine = (r->verdict == DISK_USB_VERDICT_GENUINE);
        bool is_fake = (r->verdict == DISK_USB_VERDICT_FAKE_OR_FAULTY);
        bool is_cancel = (r->verdict == DISK_USB_VERDICT_CANCELLED);

        cui_tone vtone = is_genuine ? CUI_TONE_SUCCESS
                       : (is_cancel ? CUI_TONE_WARNING : CUI_TONE_DANGER);
        const char *vtitle = is_genuine ? "Genuine Capacity Verified"
                           : (is_fake ? "Counterfeit / Faulty Storage Detected (Data Corrupted or Wrapped)"
                           : (is_cancel ? "Capacity Test Cancelled" : "Capacity Test Failed"));
        const char *vdesc = r->summary[0] ? r->summary : r->error;

        cui_alert(ui, vtitle, .description = vdesc, .tone = vtone,
                  .icon = is_genuine ? CUI_ICON_BADGE_CHECK : CUI_ICON_TRIANGLE_ALERT);

        if (is_genuine || is_fake) {
            char ver_s[32], bad_s[32], wr_s[32], rd_s[32];
            uint64_t total_bad = r->corrupted_bytes + r->wrapped_bytes;
            winkit_format_bytes(r->verified_bytes, WINKIT_BYTES_DEFAULT, ver_s, sizeof ver_s);
            winkit_format_bytes(total_bad, WINKIT_BYTES_DEFAULT, bad_s, sizeof bad_s);
            snprintf(wr_s, sizeof wr_s, "%.1f MB/s", r->avg_write_mbps);
            snprintf(rd_s, sizeof rd_s, "%.1f MB/s", r->avg_read_mbps);

            cui_box(ui, .dir = CUI_GRID, .columns = narrow ? 2 : 4, .min_column_width = 150.0f, .gap = 10) {
                cui_card(ui, .pad = 12, .gap = 4) {
                    cui_text(ui, "Verified Capacity", .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED);
                    cui_text(ui, ver_s, .font = CUI_FONT_DISPLAY, .size = 21,
                             .color = CUI_COLOR_SUCCESS, .tabular = true);
                    cui_text(ui, r->mode == DISK_USB_TEST_FULL ? "Full free space" : "Quick spot-check",
                             .size = 11, .color = CUI_COLOR_TEXT_MUTED);
                }

                cui_card(ui, .pad = 12, .gap = 4) {
                    cui_text(ui, "Corrupted / Wrapped", .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED);
                    cui_text(ui, bad_s, .font = CUI_FONT_DISPLAY, .size = 21,
                             .color = total_bad > 0 ? CUI_COLOR_DANGER : CUI_COLOR_SUCCESS, .tabular = true);
                    char bsub[64];
                    if (r->wrapped_bytes > 0) {
                        char ws[24];
                        winkit_format_bytes(r->wrapped_bytes, WINKIT_BYTES_DEFAULT, ws, sizeof ws);
                        snprintf(bsub, sizeof bsub, "%s address wrap-around", ws);
                    } else {
                        snprintf(bsub, sizeof bsub, total_bad > 0 ? "Bit corruption / black-hole" : "0 bad sectors");
                    }
                    cui_text(ui, bsub, .size = 11, .color = CUI_COLOR_TEXT_MUTED);
                }

                cui_card(ui, .pad = 12, .gap = 4) {
                    cui_text(ui, "Avg Write Speed", .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED);
                    cui_text(ui, wr_s, .font = CUI_FONT_DISPLAY, .size = 21, .tabular = true);
                    cui_text(ui, "Flushed to media", .size = 11, .color = CUI_COLOR_TEXT_MUTED);
                }

                cui_card(ui, .pad = 12, .gap = 4) {
                    cui_text(ui, "Avg Read Speed", .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED);
                    cui_text(ui, rd_s, .font = CUI_FONT_DISPLAY, .size = 21, .tabular = true);
                    cui_text(ui, "Uncached readback", .size = 11, .color = CUI_COLOR_TEXT_MUTED);
                }
            }

            if (is_fake && r->has_first_bad_offset) {
                cui_card(ui, .pad = 12, .gap = 5, .border_color = CUI_COLOR_DANGER) {
                    cui_text(ui, "Diagnostic Failure Details", .font = CUI_FONT_MEDIUM, .size = 12.5f);
                    cui_separator(ui);
                    char foff[48], woff[48];
                    winkit_format_bytes(r->first_bad_offset, WINKIT_BYTES_DEFAULT, foff, sizeof foff);
                    draw_kv_row(ui, "First Bad Offset", foff, true);
                    if (r->has_wrap_target_offset) {
                        winkit_format_bytes(r->wrap_target_offset, WINKIT_BYTES_DEFAULT, woff, sizeof woff);
                        draw_kv_row(ui, "Wrapped From Offset", woff, true);
                    }
                    if (r->error[0]) draw_kv_row(ui, "I/O Error", r->error, false);
                }
            }
        }
    }
}

static void draw_health_tab(disk_page_state *page, cui_ctx *ui, app_chrome *chrome,
                            bool narrow, float pad_x) {
    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
               .pad_x = pad_x, .pad_top = 12, .pad_bottom = 12, .gap = 10) {
        /* Sub-tool switcher */
        static const char *const sub_labels[DISK_HEALTH_VIEW_COUNT] = {
            "S.M.A.R.T. Health",
            "Speed Benchmark",
            "Fake USB Tester",
        };
        static const char *const sub_icons[DISK_HEALTH_VIEW_COUNT] = {
            CUI_ICON_ACTIVITY,
            CUI_ICON_ZAP,
            CUI_ICON_BADGE_CHECK,
        };
        if (narrow) {
            cui_select(ui, "disk-health-sub-sel", sub_labels, DISK_HEALTH_VIEW_COUNT,
                       &page->health_subview, .icons = sub_icons, .width = CUI_FILL);
        } else {
            cui_segmented(ui, "disk-health-sub-seg", sub_labels, DISK_HEALTH_VIEW_COUNT,
                          &page->health_subview, .icons = sub_icons, .size = CUI_SIZE_SM);
        }

        cui_scroll(ui, .id = "disk-health-scroll", .width = CUI_FILL, .height = CUI_FILL, .gap = 12) {
            if (page->health_subview == DISK_HEALTH_VIEW_SMART) {
                draw_health_smart_view(page, ui, chrome, narrow);
            } else if (page->health_subview == DISK_HEALTH_VIEW_BENCH) {
                draw_health_bench_view(page, ui, chrome, narrow);
            } else {
                draw_health_usb_view(page, ui, chrome, narrow);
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
            const char *tab_labels[DISK_TAB_COUNT] = { drives_tab_lbl, "Drive Wiper", "Health & Tests" };
            static const char *const tab_icons[DISK_TAB_COUNT] = {
                CUI_ICON_DATABASE, CUI_ICON_TRASH_2, CUI_ICON_ACTIVITY
            };

            cui_box(ui, .width = CUI_FILL, .min_width = narrow ? 200.0f : 340.0f) {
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

        /* Persistent active wipe / benchmark / USB test progress bars across all tabs */
        draw_active_wipe_banner(page, ui, pad_x);
        draw_active_test_banner(page, ui, pad_x);

        /* Active tab body */
        if (page->active_tab == DISK_TAB_DRIVES) {
            draw_drives_tab(page, ui, chrome, narrow, pad_x);
        } else if (page->active_tab == DISK_TAB_HEALTH) {
            draw_health_tab(page, ui, chrome, narrow, pad_x);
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

static void cmd_check_smart(cui_ctx *ui, void *user) {
    disk_page_state *page = (disk_page_state *)user;
    if (page) {
        page->active_tab = DISK_TAB_HEALTH;
        page->health_subview = DISK_HEALTH_VIEW_SMART;
        if (page->on_navigate) page->on_navigate(ui, "disk-tools", page->on_navigate_user);
        if (page->service) {
            disk_service_request_smart_scan(page->service);
        }
    }
}

static void cmd_open_bench(cui_ctx *ui, void *user) {
    disk_page_state *page = (disk_page_state *)user;
    if (page) {
        page->active_tab = DISK_TAB_HEALTH;
        page->health_subview = DISK_HEALTH_VIEW_BENCH;
        if (page->on_navigate) page->on_navigate(ui, "disk-tools", page->on_navigate_user);
    }
}

static void cmd_open_usb_test(cui_ctx *ui, void *user) {
    disk_page_state *page = (disk_page_state *)user;
    if (page) {
        page->active_tab = DISK_TAB_HEALTH;
        page->health_subview = DISK_HEALTH_VIEW_USB;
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
        .title = "Disk Tools: Check Drive S.M.A.R.T. Health",
        .icon = CUI_ICON_ACTIVITY,
        .group = "Disk Tools",
        .on_trigger = cmd_check_smart,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Disk Tools: Run Disk Speed Benchmark",
        .icon = CUI_ICON_ZAP,
        .group = "Disk Tools",
        .on_trigger = cmd_open_bench,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Disk Tools: Run Fake USB Capacity Test",
        .icon = CUI_ICON_BADGE_CHECK,
        .group = "Disk Tools",
        .on_trigger = cmd_open_usb_test,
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
