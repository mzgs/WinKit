#include "power_page.h"
#include "winkit_common.h"
#include <cui/cui_app.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- Helpers ---------------- */

static void notify_ui(app_chrome *chrome, cui_ctx *ui, const char *msg, cui_tone tone) {
    if (chrome && ui) {
        app_chrome_notify(chrome, ui, msg, tone);
    } else if (ui && msg) {
        cui_toast(ui, msg, .tone = tone);
    }
}

static void trigger_relaunch_admin(cui_ctx *ui, app_chrome *chrome) {
    if (chrome) {
        app_chrome_relaunch_as_admin(chrome, ui, "power");
    }
}

static cui_tone health_tone(float pct, bool valid) {
    if (!valid) return CUI_TONE_NEUTRAL;
    if (pct >= 80.0f) return CUI_TONE_SUCCESS;
    if (pct >= 60.0f) return CUI_TONE_WARNING;
    return CUI_TONE_DANGER;
}

static cui_tone charge_tone(float pct, bool charging, bool critical) {
    if (critical || pct <= 15.0f) return CUI_TONE_DANGER;
    if (charging) return CUI_TONE_SUCCESS;
    if (pct <= 30.0f) return CUI_TONE_WARNING;
    return CUI_TONE_INFO;
}

static cui_tone request_cat_tone(power_request_category cat) {
    switch (cat) {
    case POWER_REQ_DISPLAY:          return CUI_TONE_WARNING;
    case POWER_REQ_SYSTEM:           return CUI_TONE_DANGER;
    case POWER_REQ_AWAYMODE:         return CUI_TONE_INFO;
    case POWER_REQ_EXECUTION:        return CUI_TONE_VIOLET;
    case POWER_REQ_PERFBOOST:        return CUI_TONE_TEAL;
    case POWER_REQ_ACTIVELOCKSCREEN: return CUI_TONE_NEUTRAL;
    default:                         return CUI_TONE_NEUTRAL;
    }
}

static const char *device_icon_for_name(const char *name) {
    if (!name || !name[0]) return CUI_ICON_CPU;
    if (winkit_str_contains_ci(name, "network") ||
        winkit_str_contains_ci(name, "ethernet") ||
        winkit_str_contains_ci(name, "wi-fi") ||
        winkit_str_contains_ci(name, "wifi") ||
        winkit_str_contains_ci(name, "wireless") ||
        winkit_str_contains_ci(name, "gbe") ||
        winkit_str_contains_ci(name, "nic")) {
        return CUI_ICON_WIFI;
    }
    if (winkit_str_contains_ci(name, "keyboard") ||
        winkit_str_contains_ci(name, "hid") ||
        winkit_str_contains_ci(name, "mouse")) {
        return CUI_ICON_KEYBOARD;
    }
    return CUI_ICON_CPU;
}

static bool has_ultimate_plan(const power_plan_list *plans) {
    if (!plans) return false;
    for (size_t i = 0; i < plans->count; ++i) {
        if (plans->items[i].is_ultimate) return true;
    }
    return false;
}

static const power_plan_item *find_active_plan(const power_plan_list *plans) {
    if (!plans) return NULL;
    for (size_t i = 0; i < plans->count; ++i) {
        if (plans->items[i].is_active) return &plans->items[i];
    }
    return NULL;
}

static void sync_draft_from_settings(power_page_state *page, bool force) {
    if (!page) return;
    bool scheme_changed = !winkit_str_eq_ci(page->draft_settings.scheme_guid, page->settings.scheme_guid);
    if (force || !page->draft_initialized || !page->draft_dirty || scheme_changed) {
        page->draft_settings = page->settings;
        page->draft_initialized = page->settings.valid;
        page->draft_dirty = false;
    }
}

static void draw_search_input(power_page_state *page, cui_ctx *ui, const char *id,
                              char *buf, size_t cap, const char *placeholder) {
    cui_search(ui, id, buf, cap, .placeholder = placeholder,
               .size = CUI_SIZE_SM, .width = CUI_FILL);
    if (page->focus_search_pending) {
        page->focus_search_pending = false;
        cui_set_focus(ui, cui_make_id(ui, id));
    }
}

static void draw_kv_row(cui_ctx *ui, const char *label, const char *value, bool mono) {
    cui_row(ui, .width = CUI_FILL, .min_height = 24.0f, .gap = 10, .align = CUI_ALIGN_CENTER) {
        cui_text(ui, label, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY,
                 .width = CUI_PX(148), .nowrap = true);
        cui_text(ui, (value && value[0]) ? value : "—",
                 .font = mono ? CUI_FONT_MONO : CUI_FONT_MEDIUM,
                 .size = mono ? 11.5f : 12.0f,
                 .color = (value && value[0]) ? CUI_COLOR_FOREGROUND : CUI_COLOR_TEXT_MUTED,
                 .tabular = true, .selectable = true, .width = CUI_FILL);
    }
}

static void draw_card_header(cui_ctx *ui, const char *icon, const char *title,
                             const char *badge, cui_tone badge_tone, bool badge_dot) {
    cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
        if (icon) cui_icon(ui, icon, 15, CUI_COLOR_TEXT_SECONDARY);
        cui_text(ui, title, .font = CUI_FONT_MEDIUM, .size = 13.5f, .nowrap = true);
        cui_spacer(ui);
        if (badge && badge[0]) {
            cui_badge(ui, badge, .tone = badge_tone, .dot = badge_dot, .size = CUI_SIZE_SM);
        }
    }
}

static void draw_admin_notice(const power_page_state *page, cui_ctx *ui, app_chrome *chrome,
                              const char *reason) {
    if (page->status.is_admin) return;
    cui_row(ui, .width = CUI_FILL, .pad_x = 12, .pad_y = 8, .gap = 10, .radius = 8,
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

/* ---------------- Service Synchronization ---------------- */

static void sync_service_state(power_page_state *page, cui_ctx *ui, app_chrome *chrome,
                               bool start_if_needed) {
    if (!page || !page->service) return;

    if (start_if_needed && !page->initial_scan_started && !page->screenshot_mode) {
        page->initial_scan_started = true;
        power_service_request_scan_all(page->service);
    }

    power_service_get_status(page->service, &page->status);

    if (page->status.plans_gen != page->synced_plans_gen) {
        page->synced_plans_gen = page->status.plans_gen;
        power_service_copy_plans(page->service, &page->plans);
        power_service_copy_settings(page->service, &page->settings);
        sync_draft_from_settings(page, false);
    }
    if (page->status.battery_gen != page->synced_battery_gen) {
        page->synced_battery_gen = page->status.battery_gen;
        power_service_copy_battery(page->service, &page->battery);
    }
    if (page->status.wake_gen != page->synced_wake_gen) {
        page->synced_wake_gen = page->status.wake_gen;
        power_service_copy_wake(page->service, &page->lastwake, &page->requests,
                                &page->timers, &page->wake_devices);
    }

    power_event ev;
    while (power_service_pop_event(page->service, &ev)) {
        cui_tone tone = (ev.level == POWER_EVENT_OK)   ? CUI_TONE_SUCCESS
                      : (ev.level == POWER_EVENT_WARN) ? CUI_TONE_WARNING
                                                       : CUI_TONE_DANGER;
        notify_ui(chrome, ui, ev.message, tone);
    }

    char report_path[1024] = { 0 };
    if (power_service_consume_open_report(page->service, report_path, sizeof report_path)) {
        if (!cui_app_open_url(report_path)) {
            notify_ui(chrome, ui, "Battery report saved, but could not launch browser.", CUI_TONE_WARNING);
        }
    }

    if (ui && power_service_is_busy(page->service)) {
        cui_request_wakeup(ui, 0.08f);
    }
}

/* ---------------- Lifecycle ---------------- */

void power_page_init(power_page_state *page, bool screenshot_mode, const char *settings_dir) {
    if (!page) return;
    memset(page, 0, sizeof *page);
    page->screenshot_mode = screenshot_mode;
    page->active_tab = POWER_TAB_PLANS;

    power_plan_list_init(&page->plans);
    power_request_list_init(&page->requests);
    power_waketimer_list_init(&page->timers);
    power_wake_device_list_init(&page->wake_devices);

    page->service = power_service_create(settings_dir);
    if (page->service) {
        power_service_get_status(page->service, &page->status);
    }
}

void power_page_shutdown(power_page_state *page) {
    if (!page) return;
    if (page->service) {
        power_service_destroy(page->service);
        page->service = NULL;
    }
    power_plan_list_free(&page->plans);
    power_request_list_free(&page->requests);
    power_waketimer_list_free(&page->timers);
    power_wake_device_list_free(&page->wake_devices);
    memset(page, 0, sizeof *page);
}

void power_page_tick_background(power_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    sync_service_state(page, ui, chrome, false);
}

void power_page_focus_search(power_page_state *page) {
    if (!page) return;
    if (page->active_tab == POWER_TAB_BATTERY) {
        page->active_tab = POWER_TAB_WAKE;
    }
    page->focus_search_pending = true;
}

const char *power_page_sidebar_badge(power_page_state *page) {
    if (!page) return NULL;
    size_t pending = page->status.queued_actions + (page->status.action_busy ? 1 : 0);
    if (pending > 0) {
        snprintf(page->badge_buf, sizeof page->badge_buf, "%zu", pending);
        return page->badge_buf;
    }
    if (page->status.battery_loaded && page->battery.present && page->battery.has_charge_pct) {
        int pct = (int)(page->battery.charge_pct + 0.5f);
        if (pct < 0) pct = 0;
        if (pct > 100) pct = 100;
        snprintf(page->badge_buf, sizeof page->badge_buf, "%d%%", pct);
        return page->badge_buf;
    }
    return NULL;
}

void power_page_trigger_export(power_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    if (!page || !ui) return;
    char path[4096] = { 0 };
    if (!cui_app_file_dialog(NULL, &(cui_file_dialog_opts){
            .kind = CUI_FILE_SAVE,
            .title = "Export Power & Battery Snapshot",
            .filter_name = "JSON",
            .filter = "json",
            .default_name = "winkit-power-snapshot.json",
        }, path, sizeof path)) {
        return;
    }
    char *json = power_export_snapshot_json(&page->plans, &page->settings,
                                            page->status.hibernation_enabled,
                                            &page->battery, &page->lastwake,
                                            &page->requests, &page->timers,
                                            &page->wake_devices);
    bool ok = json && power_service_write_utf8_file(path, json);
    free(json);
    notify_ui(chrome, ui,
              ok ? "Exported Power & Battery JSON snapshot."
                 : "Could not write snapshot file.",
              ok ? CUI_TONE_SUCCESS : CUI_TONE_DANGER);
}

/* ---------------- Tab 1: Power Plans & Settings ---------------- */

static void draw_plan_settings_column(cui_ctx *ui, const char *col_title, const char *col_icon,
                                      const char *id_suffix,
                                      bool has_disp, uint32_t *disp_min,
                                      bool has_sleep, uint32_t *sleep_min,
                                      bool has_max, uint32_t *max_pct,
                                      bool has_min, uint32_t *min_pct,
                                      bool has_boost, uint32_t *boost_mode,
                                      bool has_lid, uint32_t *lid_action,
                                      bool *changed_out) {
    static const char *const k_boost_labels[4] = {
        "Disabled", "Enabled", "Aggressive", "Efficient Aggressive"
    };
    static const char *const k_lid_labels[4] = {
        "Do nothing", "Sleep", "Hibernate", "Shut down"
    };

    cui_box(ui, .width = CUI_FILL, .pad = 14, .gap = 10, .radius = 10,
            .bg = CUI_COLOR_SURFACE_MUTED, .border = 1,
            .border_color = CUI_COLOR_BORDER_SUBTLE) {
        cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
            cui_icon(ui, col_icon, 14, CUI_COLOR_ACCENT);
            cui_text(ui, col_title, .font = CUI_FONT_MEDIUM, .size = 13);
        }
        cui_separator(ui);

        /* Display turn-off timeout */
        if (has_disp) {
            char id[48], hint[48];
            snprintf(id, sizeof id, "pwr-disp-%s", id_suffix);
            power_format_timeout_min(*disp_min, hint, sizeof hint);
            cui_column(ui, .width = CUI_FILL, .gap = 4) {
                cui_row(ui, .width = CUI_FILL, .align = CUI_ALIGN_CENTER) {
                    cui_text(ui, "Display Turn-Off Timeout", .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
                    cui_spacer(ui);
                    cui_text(ui, hint, .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED, .tabular = true);
                }
                double v = (double)*disp_min;
                if (cui_number(ui, id, &v, 0.0, 1440.0, .step = 1.0, .decimals = 0,
                               .suffix = "min (0=Never)", .width = CUI_FILL)) {
                    if (v < 0.0) v = 0.0;
                    if (v > 1440.0) v = 1440.0;
                    uint32_t nv = (uint32_t)(v + 0.5);
                    if (nv != *disp_min) {
                        *disp_min = nv;
                        *changed_out = true;
                    }
                }
            }
        }

        /* Sleep timeout */
        if (has_sleep) {
            char id[48], hint[48];
            snprintf(id, sizeof id, "pwr-sleep-%s", id_suffix);
            power_format_timeout_min(*sleep_min, hint, sizeof hint);
            cui_column(ui, .width = CUI_FILL, .gap = 4) {
                cui_row(ui, .width = CUI_FILL, .align = CUI_ALIGN_CENTER) {
                    cui_text(ui, "Sleep Timeout", .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
                    cui_spacer(ui);
                    cui_text(ui, hint, .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED, .tabular = true);
                }
                double v = (double)*sleep_min;
                if (cui_number(ui, id, &v, 0.0, 1440.0, .step = 1.0, .decimals = 0,
                               .suffix = "min (0=Never)", .width = CUI_FILL)) {
                    if (v < 0.0) v = 0.0;
                    if (v > 1440.0) v = 1440.0;
                    uint32_t nv = (uint32_t)(v + 0.5);
                    if (nv != *sleep_min) {
                        *sleep_min = nv;
                        *changed_out = true;
                    }
                }
            }
        }

        /* Maximum Processor State (50-100%) */
        if (has_max) {
            char lbl[64];
            snprintf(lbl, sizeof lbl, "Maximum Processor State##max-%s", id_suffix);
            float fmax = (float)(*max_pct < 50u ? 50u : (*max_pct > 100u ? 100u : *max_pct));
            if (cui_slider(ui, lbl, &fmax, 50.0f, 100.0f, .step = 1.0f,
                           .show_value = true, .format = "%.0f%%", .width = CUI_FILL)) {
                uint32_t nv = (uint32_t)(fmax + 0.5f);
                if (nv < 50u) nv = 50u;
                if (nv > 100u) nv = 100u;
                if (nv != *max_pct) {
                    *max_pct = nv;
                    if (has_min && *min_pct > nv) *min_pct = nv;
                    *changed_out = true;
                }
            }
        }

        /* Minimum Processor State (0-100%) */
        if (has_min) {
            char lbl[64];
            snprintf(lbl, sizeof lbl, "Minimum Processor State##min-%s", id_suffix);
            float fmin = (float)(*min_pct > 100u ? 100u : *min_pct);
            if (cui_slider(ui, lbl, &fmin, 0.0f, 100.0f, .step = 1.0f,
                           .show_value = true, .format = "%.0f%%", .width = CUI_FILL)) {
                uint32_t nv = (uint32_t)(fmin + 0.5f);
                if (nv > 100u) nv = 100u;
                if (nv != *min_pct) {
                    *min_pct = nv;
                    if (has_max && nv > *max_pct) {
                        *max_pct = nv < 50u ? 50u : nv;
                    }
                    *changed_out = true;
                }
            }
        }

        /* Processor Performance Boost Mode */
        if (has_boost) {
            char id[48];
            snprintf(id, sizeof id, "pwr-boost-%s", id_suffix);
            int idx = power_boost_mode_to_ui_index(*boost_mode);
            if (cui_select(ui, id, k_boost_labels, 4, &idx,
                           .label = "Processor Performance Boost Mode",
                           .width = CUI_FILL)) {
                uint32_t nv = power_boost_mode_from_ui_index(idx);
                if (nv != *boost_mode) {
                    *boost_mode = nv;
                    *changed_out = true;
                }
            }
        }

        /* Lid Close Action */
        if (has_lid) {
            char id[48];
            snprintf(id, sizeof id, "pwr-lid-%s", id_suffix);
            int idx = (int)(*lid_action > 3u ? 1u : *lid_action);
            if (cui_select(ui, id, k_lid_labels, 4, &idx,
                           .label = "Lid Close Action",
                           .width = CUI_FILL)) {
                if (idx >= 0 && idx <= 3 && (uint32_t)idx != *lid_action) {
                    *lid_action = (uint32_t)idx;
                    *changed_out = true;
                }
            }
        }
    }
}

static void draw_plans_tab(power_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    cui_scroll(ui, .id = "power-plans-scroll", .width = CUI_FILL, .height = CUI_FILL, .gap = 12) {
        if (page->status.plans_error[0]) {
            cui_alert(ui, "Power Plans Error", .description = page->status.plans_error,
                      .tone = CUI_TONE_DANGER);
        }

        /* Quick Summary & System Power Actions Card */
        cui_card(ui, .width = CUI_FILL, .pad = 14, .gap = 10) {
            const power_plan_item *active = find_active_plan(&page->plans);
            bool ultimate_present = has_ultimate_plan(&page->plans);

            cui_row(ui, .width = CUI_FILL, .gap = 10, .align = CUI_ALIGN_CENTER, .wrap = true) {
                cui_box(ui, .width = CUI_PX(34), .height = CUI_PX(34), .radius = 8,
                        .bg = CUI_COLOR_ACCENT_SUBTLE,
                        .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
                    cui_icon(ui, CUI_ICON_ZAP, 17, CUI_COLOR_ACCENT);
                }
                cui_column(ui, .width = CUI_FILL, .gap = 2) {
                    cui_row(ui, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
                        cui_text(ui, active ? active->name
                                            : (page->status.plans_loaded ? "Active Power Plan" : "Loading power plans…"),
                                 .font = CUI_FONT_MEDIUM, .size = 14);
                        if (active) {
                            cui_badge(ui, "Active", .tone = CUI_TONE_SUCCESS, .dot = true, .size = CUI_SIZE_SM);
                        }
                        if (page->status.plans_loaded) {
                            char hiber_badge[48];
                            if (page->status.hibernation_enabled && page->status.hiberfile_bytes > 0) {
                                char sz[24];
                                winkit_format_bytes(page->status.hiberfile_bytes, WINKIT_BYTES_DEFAULT,
                                                    sz, sizeof sz);
                                snprintf(hiber_badge, sizeof hiber_badge, "Hibernation On (%s)", sz);
                            } else {
                                snprintf(hiber_badge, sizeof hiber_badge,
                                         page->status.hibernation_enabled ? "Hibernation On" : "Hibernation Off");
                            }
                            cui_badge(ui, hiber_badge,
                                      .tone = page->status.hibernation_enabled ? CUI_TONE_INFO : CUI_TONE_NEUTRAL,
                                      .size = CUI_SIZE_SM);
                        }
                    }
                    cui_text(ui, active && active->description[0]
                                     ? active->description
                                     : "Manage Windows power schemes, unlock Ultimate Performance, and tune active plan settings.",
                             .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
                }
            }

            cui_separator(ui);

            cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
                if (ultimate_present) {
                    cui_button(ui, "Ultimate Performance Unlocked",
                               .icon = CUI_ICON_CHECK,
                               .variant = CUI_BUTTON_SECONDARY,
                               .size = CUI_SIZE_SM,
                               .disabled = true,
                               .tooltip = "Ultimate Performance plan is already available in the list below");
                } else {
                    if (cui_button(ui, "Unlock Ultimate Performance",
                                   .icon = CUI_ICON_ROCKET,
                                   .variant = CUI_BUTTON_SECONDARY,
                                   .size = CUI_SIZE_SM,
                                   .disabled = page->status.action_busy,
                                   .tooltip = "Duplicate the hidden Windows Ultimate Performance scheme (powercfg -duplicatescheme)")) {
                        power_service_unlock_ultimate_plan(page->service);
                    }
                }

                const char *hiber_lbl = page->status.hibernation_enabled
                    ? "Disable Hibernation" : "Enable Hibernation";
                const char *hiber_tip = page->status.is_admin
                    ? (page->status.hibernation_enabled
                           ? "Run powercfg /hibernate off (reclaims hiberfil.sys disk space)"
                           : "Run powercfg /hibernate on")
                    : "Administrator privileges required to toggle Hibernation";

                if (cui_button(ui, hiber_lbl,
                               .icon = CUI_ICON_MOON,
                               .variant = CUI_BUTTON_SECONDARY,
                               .size = CUI_SIZE_SM,
                               .disabled = page->status.action_busy || !page->status.plans_loaded,
                               .tooltip = hiber_tip)) {
                    if (!page->status.is_admin) {
                        notify_ui(chrome, ui,
                                  "Administrator privileges required to toggle Hibernation.",
                                  CUI_TONE_WARNING);
                    } else {
                        power_service_set_hibernation(page->service, !page->status.hibernation_enabled);
                    }
                }

                if (!page->status.is_admin) {
                    cui_spacer(ui);
                    if (cui_button(ui, "Restart as Admin", .icon = CUI_ICON_SHIELD,
                                   .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                                   .tooltip = "Elevate to toggle Hibernation and inspect sleep blockers")) {
                        trigger_relaunch_admin(ui, chrome);
                    }
                }
            }
        }

        /* Power Schemes List Card */
        cui_card(ui, .width = CUI_FILL, .pad = 14, .gap = 10) {
            cui_row(ui, .width = CUI_FILL, .gap = 10, .align = CUI_ALIGN_CENTER, .wrap = true) {
                cui_icon(ui, CUI_ICON_LIST, 15, CUI_COLOR_TEXT_SECONDARY);
                cui_text(ui, "Windows Power Plans", .font = CUI_FONT_MEDIUM, .size = 13.5f, .nowrap = true);
                char cnt_buf[24];
                snprintf(cnt_buf, sizeof cnt_buf, "%zu", page->plans.count);
                cui_badge(ui, cnt_buf, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                cui_spacer(ui);
                cui_box(ui, .width = narrow ? CUI_FILL : CUI_PX(240)) {
                    draw_search_input(page, ui, "power-plans-search", page->plans_filter,
                                      sizeof page->plans_filter, "Filter power plans…");
                }
            }

            if (!page->status.plans_loaded && page->status.plans_busy) {
                cui_row(ui, .width = CUI_FILL, .pad_y = 14, .gap = 8, .align = CUI_ALIGN_CENTER) {
                    cui_spinner(ui, 16);
                    cui_text(ui, "Enumerating Windows power schemes…",
                             .size = 12.5f, .color = CUI_COLOR_TEXT_SECONDARY);
                }
            } else if (page->plans.count == 0) {
                cui_text(ui, "No power plans found.", .size = 12.5f, .color = CUI_COLOR_TEXT_MUTED);
            } else {
                size_t shown = 0;
                for (size_t i = 0; i < page->plans.count; ++i) {
                    const power_plan_item *p = &page->plans.items[i];
                    if (page->plans_filter[0] &&
                        !winkit_str_contains_ci(p->name, page->plans_filter) &&
                        !winkit_str_contains_ci(p->description, page->plans_filter) &&
                        !winkit_str_contains_ci(p->guid, page->plans_filter)) {
                        continue;
                    }
                    shown++;
                    cui_push_id_int(ui, (int)i);
                    cui_box(ui, .width = CUI_FILL, .pad = 12, .gap = 8, .radius = 10,
                            .bg = p->is_active ? CUI_COLOR_SURFACE_RAISED : CUI_COLOR_SURFACE_MUTED,
                            .border = 1,
                            .border_color = p->is_active ? CUI_COLOR_ACCENT : CUI_COLOR_BORDER_SUBTLE) {
                        cui_row(ui, .width = CUI_FILL, .gap = 10, .align = CUI_ALIGN_CENTER, .wrap = true) {
                            cui_column(ui, .width = CUI_FILL, .gap = 4) {
                                cui_row(ui, .gap = 6, .align = CUI_ALIGN_CENTER, .wrap = true) {
                                    cui_text(ui, p->name, .font = CUI_FONT_MEDIUM, .size = 13.5f);
                                    if (p->is_active) {
                                        cui_badge(ui, "Active", .tone = CUI_TONE_SUCCESS, .dot = true, .size = CUI_SIZE_SM);
                                    }
                                    if (p->is_ultimate) {
                                        cui_badge(ui, "Ultimate", .tone = CUI_TONE_VIOLET, .size = CUI_SIZE_SM);
                                    } else if (p->is_builtin) {
                                        cui_badge(ui, "Built-in", .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                                    } else {
                                        cui_badge(ui, "Custom", .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
                                    }
                                }
                                if (p->description[0]) {
                                    cui_text(ui, p->description, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
                                }
                                cui_row(ui, .gap = 6, .align = CUI_ALIGN_CENTER) {
                                    cui_text(ui, p->guid, .font = CUI_FONT_MONO, .size = 11,
                                             .color = CUI_COLOR_TEXT_MUTED, .selectable = true);
                                    if (cui_icon_button(ui, CUI_ICON_COPY, .size = CUI_SIZE_SM,
                                                        .tooltip = "Copy power plan GUID")) {
                                        cui_clipboard_set(ui, p->guid);
                                        notify_ui(chrome, ui, "Copied power plan GUID.", CUI_TONE_SUCCESS);
                                    }
                                }
                            }

                            cui_row(ui, .gap = 6, .align = CUI_ALIGN_CENTER) {
                                if (!p->is_active) {
                                    if (cui_button(ui, "Activate", .icon = CUI_ICON_PLAY,
                                                   .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM,
                                                   .disabled = page->status.action_busy)) {
                                        power_service_activate_plan(page->service, p->guid, p->name);
                                    }
                                } else {
                                    cui_text(ui, "Current", .size = 12, .color = CUI_COLOR_SUCCESS);
                                }

                                if (!p->is_active && !p->is_builtin) {
                                    if (cui_confirm_button(ui, "Delete",
                                                           .confirm_label = "Confirm Delete",
                                                           .icon = CUI_ICON_TRASH_2,
                                                           .variant = CUI_BUTTON_DANGER,
                                                           .size = CUI_SIZE_SM)) {
                                        power_service_delete_plan(page->service, p->guid, p->name);
                                    }
                                }
                            }
                        }
                    }
                    cui_pop_id(ui);
                }
                if (shown == 0) {
                    cui_text(ui, "No power plans match your filter.",
                             .size = 12.5f, .color = CUI_COLOR_TEXT_MUTED);
                }
            }
        }

        /* Active Plan Quick Controls Card */
        cui_card(ui, .width = CUI_FILL, .pad = 16, .gap = 12) {
            cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
                cui_icon(ui, CUI_ICON_SLIDERS_HORIZONTAL, 15, CUI_COLOR_TEXT_SECONDARY);
                cui_text(ui, "Active Plan Quick Controls", .font = CUI_FONT_MEDIUM, .size = 13.5f);
                if (page->draft_settings.scheme_name[0]) {
                    cui_badge(ui, page->draft_settings.scheme_name,
                              .tone = CUI_TONE_ACCENT, .size = CUI_SIZE_SM);
                }
                if (page->draft_dirty) {
                    cui_badge(ui, "Unsaved changes", .tone = CUI_TONE_WARNING, .dot = true, .size = CUI_SIZE_SM);
                }
            }

            if (!page->draft_initialized) {
                cui_text(ui, "Active power plan settings will appear once loaded.",
                         .size = 12.5f, .color = CUI_COLOR_TEXT_MUTED);
            } else {
                bool changed = false;
                if (!narrow) {
                    cui_row(ui, .width = CUI_FILL, .gap = 12, .align = CUI_ALIGN_START) {
                        draw_plan_settings_column(
                            ui, "Plugged In (AC)", CUI_ICON_ZAP, "ac",
                            page->draft_settings.has_display_timeout, &page->draft_settings.display_timeout_ac_min,
                            page->draft_settings.has_sleep_timeout, &page->draft_settings.sleep_timeout_ac_min,
                            page->draft_settings.has_cpu_max, &page->draft_settings.cpu_max_ac_pct,
                            page->draft_settings.has_cpu_min, &page->draft_settings.cpu_min_ac_pct,
                            page->draft_settings.has_boost_mode, &page->draft_settings.boost_mode_ac,
                            page->draft_settings.has_lid_action, &page->draft_settings.lid_action_ac,
                            &changed);

                        draw_plan_settings_column(
                            ui, "On Battery (DC)", CUI_ICON_BATTERY, "dc",
                            page->draft_settings.has_display_timeout, &page->draft_settings.display_timeout_dc_min,
                            page->draft_settings.has_sleep_timeout, &page->draft_settings.sleep_timeout_dc_min,
                            page->draft_settings.has_cpu_max, &page->draft_settings.cpu_max_dc_pct,
                            page->draft_settings.has_cpu_min, &page->draft_settings.cpu_min_dc_pct,
                            page->draft_settings.has_boost_mode, &page->draft_settings.boost_mode_dc,
                            page->draft_settings.has_lid_action, &page->draft_settings.lid_action_dc,
                            &changed);
                    }
                } else {
                    draw_plan_settings_column(
                        ui, "Plugged In (AC)", CUI_ICON_ZAP, "ac",
                        page->draft_settings.has_display_timeout, &page->draft_settings.display_timeout_ac_min,
                        page->draft_settings.has_sleep_timeout, &page->draft_settings.sleep_timeout_ac_min,
                        page->draft_settings.has_cpu_max, &page->draft_settings.cpu_max_ac_pct,
                        page->draft_settings.has_cpu_min, &page->draft_settings.cpu_min_ac_pct,
                        page->draft_settings.has_boost_mode, &page->draft_settings.boost_mode_ac,
                        page->draft_settings.has_lid_action, &page->draft_settings.lid_action_ac,
                        &changed);

                    draw_plan_settings_column(
                        ui, "On Battery (DC)", CUI_ICON_BATTERY, "dc",
                        page->draft_settings.has_display_timeout, &page->draft_settings.display_timeout_dc_min,
                        page->draft_settings.has_sleep_timeout, &page->draft_settings.sleep_timeout_dc_min,
                        page->draft_settings.has_cpu_max, &page->draft_settings.cpu_max_dc_pct,
                        page->draft_settings.has_cpu_min, &page->draft_settings.cpu_min_dc_pct,
                        page->draft_settings.has_boost_mode, &page->draft_settings.boost_mode_dc,
                        page->draft_settings.has_lid_action, &page->draft_settings.lid_action_dc,
                        &changed);
                }

                if (changed) page->draft_dirty = true;

                cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
                    cui_text(ui, page->draft_dirty
                                     ? "Click Apply Settings to write changes to the active Windows power plan."
                                     : "Synced with the active Windows power plan.",
                             .size = 12, .color = CUI_COLOR_TEXT_MUTED, .width = CUI_FILL);
                    if (cui_button(ui, "Reset", .icon = CUI_ICON_ROTATE_CCW,
                                   .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                                   .disabled = !page->draft_dirty)) {
                        sync_draft_from_settings(page, true);
                    }
                    if (cui_button(ui, "Apply Settings", .icon = CUI_ICON_CHECK,
                                   .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM,
                                   .disabled = !page->draft_dirty || page->status.action_busy)) {
                        if (power_service_apply_plan_settings(page->service, &page->draft_settings)) {
                            page->draft_dirty = false;
                        }
                    }
                }
            }
        }
    }
}

/* ---------------- Tab 2: Battery Health ---------------- */

static void draw_desktop_ac_card(power_page_state *page, cui_ctx *ui, bool narrow) {
    (void)narrow;
    const power_plan_item *active = find_active_plan(&page->plans);

    cui_card(ui, .width = CUI_FILL, .pad = 20, .gap = 14) {
        cui_row(ui, .width = CUI_FILL, .gap = 12, .align = CUI_ALIGN_CENTER, .wrap = true) {
            cui_box(ui, .width = CUI_PX(44), .height = CUI_PX(44), .radius = 10,
                    .bg = CUI_COLOR_ACCENT_SUBTLE,
                    .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
                cui_icon(ui, CUI_ICON_ZAP, 22, CUI_COLOR_ACCENT);
            }
            cui_column(ui, .width = CUI_FILL, .gap = 3) {
                cui_row(ui, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
                    cui_text(ui, "AC Power (No Battery Detected)", .font = CUI_FONT_MEDIUM, .size = 16);
                    cui_badge(ui, "AC Mains", .tone = CUI_TONE_SUCCESS, .dot = true, .size = CUI_SIZE_SM);
                }
                cui_text(ui, "No internal system battery was reported by Windows. Power Plans and Sleep & Wake troubleshooting tools remain fully available.",
                         .size = 12.5f, .color = CUI_COLOR_TEXT_SECONDARY);
            }
        }

        cui_separator(ui);

        cui_column(ui, .width = CUI_FILL, .gap = 4) {
            draw_kv_row(ui, "Active Power Plan",
                        active ? active->name : (page->settings.scheme_name[0] ? page->settings.scheme_name : "—"),
                        false);
            if (active && active->guid[0]) {
                draw_kv_row(ui, "Active Scheme GUID", active->guid, true);
            }
            char hiber_val[64];
            if (page->status.hibernation_enabled && page->status.hiberfile_bytes > 0) {
                char sz[24];
                winkit_format_bytes(page->status.hiberfile_bytes, WINKIT_BYTES_DEFAULT, sz, sizeof sz);
                snprintf(hiber_val, sizeof hiber_val, "Enabled (%s hiberfil.sys)", sz);
            } else {
                snprintf(hiber_val, sizeof hiber_val,
                         page->status.hibernation_enabled ? "Enabled" : "Disabled");
            }
            draw_kv_row(ui, "Hibernation", hiber_val, false);

            char wake_val[96];
            snprintf(wake_val, sizeof wake_val, "%zu wake-armed device%s · %zu wake timer%s",
                     page->wake_devices.count, page->wake_devices.count == 1 ? "" : "s",
                     page->timers.count, page->timers.count == 1 ? "" : "s");
            draw_kv_row(ui, "Wake Status", wake_val, false);
        }

        cui_separator(ui);

        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
            if (cui_button(ui, "Manage Power Plans", .icon = CUI_ICON_ZAP,
                           .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM)) {
                page->active_tab = POWER_TAB_PLANS;
            }
            if (cui_button(ui, "Sleep & Wake Troubleshooter", .icon = CUI_ICON_MOON,
                           .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                page->active_tab = POWER_TAB_WAKE;
            }
            if (cui_button(ui, "Re-check Hardware", .icon = CUI_ICON_REFRESH_CW,
                           .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                           .loading = page->status.battery_busy)) {
                power_service_request_scan_battery(page->service);
            }
        }
    }
}

static void draw_battery_tab(power_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    (void)chrome;

    /* Periodic live telemetry refresh every 10s when viewing an installed battery */
    if (!page->screenshot_mode && page->service && page->status.battery_loaded && page->battery.present) {
        double now = cui_time(ui);
        if (page->last_battery_poll_time == 0.0) {
            page->last_battery_poll_time = now;
        } else if (now - page->last_battery_poll_time >= 10.0 && !page->status.battery_busy) {
            page->last_battery_poll_time = now;
            power_service_request_scan_battery(page->service);
        }
        cui_request_wakeup(ui, 10.0f);
    }

    cui_scroll(ui, .id = "power-battery-scroll", .width = CUI_FILL, .height = CUI_FILL, .gap = 12) {
        if (!page->status.battery_loaded && page->status.battery_busy) {
            cui_card(ui, .width = CUI_FILL, .pad = 20, .gap = 8) {
                cui_row(ui, .gap = 10, .align = CUI_ALIGN_CENTER) {
                    cui_spinner(ui, 18);
                    cui_text(ui, "Querying hardware battery sensors…",
                             .size = 13, .color = CUI_COLOR_TEXT_SECONDARY);
                }
            }
        } else if (!page->battery.present) {
            draw_desktop_ac_card(page, ui, narrow);
        } else {
            const power_battery_info *b = &page->battery;

            /* Hero Battery Health & Charge Card */
            cui_card(ui, .width = CUI_FILL, .pad = 16, .gap = 14) {
                cui_row(ui, .width = CUI_FILL, .gap = 10, .align = CUI_ALIGN_CENTER, .wrap = true) {
                    cui_box(ui, .width = CUI_PX(36), .height = CUI_PX(36), .radius = 8,
                            .bg = CUI_COLOR_ACCENT_SUBTLE,
                            .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
                        cui_icon(ui, CUI_ICON_BATTERY, 18, CUI_COLOR_ACCENT);
                    }
                    cui_column(ui, .width = CUI_FILL, .gap = 2) {
                        cui_row(ui, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
                            cui_text(ui, b->name[0] ? b->name : "System Battery",
                                     .font = CUI_FONT_MEDIUM, .size = 15);
                            cui_badge(ui, power_battery_status_label(b),
                                      .tone = charge_tone(b->charge_pct, b->is_charging, b->is_critical),
                                      .dot = true, .size = CUI_SIZE_SM);
                            if (b->battery_saver_on) {
                                cui_badge(ui, "Battery Saver", .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
                            }
                        }
                        char sub[192];
                        snprintf(sub, sizeof sub, "%s · %s",
                                 b->manufacturer[0] ? b->manufacturer : "Unknown Manufacturer",
                                 b->chemistry_label[0] ? b->chemistry_label : "Unknown Chemistry");
                        cui_text(ui, sub, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
                    }

                    cui_row(ui, .gap = 6, .align = CUI_ALIGN_CENTER) {
                        if (cui_button(ui, "Generate Battery Report", .icon = CUI_ICON_FILE_TEXT,
                                       .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM,
                                       .disabled = page->status.action_busy,
                                       .tooltip = "Run powercfg /batteryreport and open the HTML report in your browser")) {
                            power_service_generate_battery_report(page->service);
                        }
                        if (page->status.last_battery_report_path[0]) {
                            if (cui_icon_button(ui, CUI_ICON_EXTERNAL_LINK, .size = CUI_SIZE_SM,
                                                .tooltip = "Open last generated HTML Battery Report")) {
                                cui_app_open_url(page->status.last_battery_report_path);
                            }
                        }
                    }
                }

                cui_separator(ui);

                /* Health Ring + Charge Overview */
                cui_row(ui, .width = CUI_FILL, .gap = 16, .align = CUI_ALIGN_CENTER, .wrap = narrow) {
                    if (b->has_health) {
                        cui_progress_ring(ui, "Health", b->health_pct / 100.0f, 84.0f);
                    }
                    cui_column(ui, .width = CUI_FILL, .gap = 8) {
                        /* Health & Wear bar */
                        cui_column(ui, .width = CUI_FILL, .gap = 4) {
                            cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
                                cui_text(ui, "Battery Health", .font = CUI_FONT_MEDIUM, .size = 12.5f);
                                char grade_buf[48];
                                if (b->has_health) {
                                    snprintf(grade_buf, sizeof grade_buf, "%s · %.1f%% wear",
                                             power_battery_health_grade(b->health_pct, true),
                                             (double)b->wear_pct);
                                } else {
                                    snprintf(grade_buf, sizeof grade_buf, "Unavailable");
                                }
                                cui_badge(ui, grade_buf,
                                          .tone = health_tone(b->health_pct, b->has_health),
                                          .size = CUI_SIZE_SM);
                                cui_spacer(ui);
                                char cap_txt[64];
                                if (b->design_capacity_mwh > 0 && b->full_charged_capacity_mwh > 0) {
                                    snprintf(cap_txt, sizeof cap_txt, "%u / %u mWh",
                                             (unsigned)b->full_charged_capacity_mwh,
                                             (unsigned)b->design_capacity_mwh);
                                } else {
                                    snprintf(cap_txt, sizeof cap_txt, "—");
                                }
                                cui_text(ui, cap_txt, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY, .tabular = true);
                            }
                            cui_progress(ui, b->has_health ? (b->health_pct / 100.0f) : 0.0f,
                                         .tone = health_tone(b->health_pct, b->has_health),
                                         .height = 8, .width = CUI_FILL);
                        }

                        /* Current Charge bar */
                        cui_column(ui, .width = CUI_FILL, .gap = 4) {
                            cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
                                cui_text(ui, "Current Charge", .font = CUI_FONT_MEDIUM, .size = 12.5f);
                                char est_txt[48] = { 0 };
                                if (b->has_estimated_time) {
                                    char dur[24];
                                    power_format_duration(b->estimated_seconds, dur, sizeof dur);
                                    snprintf(est_txt, sizeof est_txt, "%s remaining", dur);
                                    cui_badge(ui, est_txt, .icon = CUI_ICON_CLOCK,
                                              .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
                                }
                                cui_spacer(ui);
                                char chg_txt[64];
                                if (b->has_current_charge && b->has_charge_pct) {
                                    snprintf(chg_txt, sizeof chg_txt, "%.0f%% (%u mWh)",
                                             (double)b->charge_pct, (unsigned)b->current_charge_mwh);
                                } else if (b->has_charge_pct) {
                                    snprintf(chg_txt, sizeof chg_txt, "%.0f%%", (double)b->charge_pct);
                                } else {
                                    snprintf(chg_txt, sizeof chg_txt, "—");
                                }
                                cui_text(ui, chg_txt, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY, .tabular = true);
                            }
                            cui_progress(ui, b->has_charge_pct ? (b->charge_pct / 100.0f) : 0.0f,
                                         .tone = charge_tone(b->charge_pct, b->is_charging, b->is_critical),
                                         .height = 8, .width = CUI_FILL);
                        }
                    }
                }
            }

            /* 4 Key Metric Cards */
            char m_health[32], m_cycles[32], m_rate[48], m_volt[32];
            if (b->has_health) snprintf(m_health, sizeof m_health, "%.1f%%", (double)b->health_pct);
            else snprintf(m_health, sizeof m_health, "—");

            if (b->has_cycle_count) snprintf(m_cycles, sizeof m_cycles, "%u", (unsigned)b->cycle_count);
            else snprintf(m_cycles, sizeof m_cycles, "N/A");

            if (b->has_rate) {
                double watts = (double)b->rate_mw / 1000.0;
                snprintf(m_rate, sizeof m_rate, "%+.1f W", watts);
            } else {
                snprintf(m_rate, sizeof m_rate, "—");
            }

            if (b->has_voltage) {
                snprintf(m_volt, sizeof m_volt, "%.2f V", (double)b->voltage_mv / 1000.0);
            } else {
                snprintf(m_volt, sizeof m_volt, "—");
            }

            cui_box(ui, .dir = CUI_GRID, .columns = narrow ? 2 : 4, .width = CUI_FILL, .gap = 10) {
                cui_metric(ui, "Battery Health", m_health, .icon = CUI_ICON_BATTERY, .width = CUI_FILL);
                cui_metric(ui, "Cycle Count", m_cycles, .icon = CUI_ICON_REFRESH_CW, .width = CUI_FILL);
                cui_metric(ui, b->rate_mw > 0 ? "Charge Rate" : "Power Rate", m_rate,
                           .icon = CUI_ICON_ZAP, .width = CUI_FILL);
                cui_metric(ui, "Voltage", m_volt, .icon = CUI_ICON_ACTIVITY, .width = CUI_FILL);
            }

            /* Detailed Hardware Telemetry Card */
            cui_card(ui, .width = CUI_FILL, .pad = 14, .gap = 6) {
                draw_card_header(ui, CUI_ICON_INFO, "Battery Hardware Details",
                                 b->battery_count > 1 ? "Multi-Battery" : NULL,
                                 CUI_TONE_INFO, false);
                cui_separator(ui);

                draw_kv_row(ui, "Device Name", b->name, false);
                draw_kv_row(ui, "Manufacturer", b->manufacturer, false);
                char chem_disp[64];
                if (b->chemistry_raw[0]) {
                    snprintf(chem_disp, sizeof chem_disp, "%s (%s)", b->chemistry_label, b->chemistry_raw);
                } else {
                    snprintf(chem_disp, sizeof chem_disp, "%s", b->chemistry_label);
                }
                draw_kv_row(ui, "Chemistry", chem_disp, false);

                char design_str[48], full_str[48], wear_str[48], cur_str[48], rate_str[64], volt_str[48], est_str[48];
                if (b->design_capacity_mwh > 0) snprintf(design_str, sizeof design_str, "%u mWh", (unsigned)b->design_capacity_mwh);
                else snprintf(design_str, sizeof design_str, "—");

                if (b->full_charged_capacity_mwh > 0) snprintf(full_str, sizeof full_str, "%u mWh", (unsigned)b->full_charged_capacity_mwh);
                else snprintf(full_str, sizeof full_str, "—");

                if (b->has_health) snprintf(wear_str, sizeof wear_str, "%.1f%% wear (%.1f%% health)", (double)b->wear_pct, (double)b->health_pct);
                else snprintf(wear_str, sizeof wear_str, "—");

                if (b->has_current_charge) snprintf(cur_str, sizeof cur_str, "%u mWh (%.1f%%)", (unsigned)b->current_charge_mwh, (double)b->charge_pct);
                else snprintf(cur_str, sizeof cur_str, "—");

                if (b->has_rate) {
                    const char *dir = b->rate_mw > 0 ? "Charging" : (b->rate_mw < 0 ? "Discharging" : "Idle");
                    snprintf(rate_str, sizeof rate_str, "%+d mW (%.2f W · %s)", (int)b->rate_mw,
                             (double)b->rate_mw / 1000.0, dir);
                } else {
                    snprintf(rate_str, sizeof rate_str, "—");
                }

                if (b->has_voltage) snprintf(volt_str, sizeof volt_str, "%u mV (%.2f V)", (unsigned)b->voltage_mv, (double)b->voltage_mv / 1000.0);
                else snprintf(volt_str, sizeof volt_str, "—");

                if (b->has_estimated_time) power_format_duration(b->estimated_seconds, est_str, sizeof est_str);
                else snprintf(est_str, sizeof est_str, b->ac_status == POWER_AC_ONLINE ? "Plugged In" : "—");

                draw_kv_row(ui, "Design Capacity", design_str, true);
                draw_kv_row(ui, "Full Charged Capacity", full_str, true);
                draw_kv_row(ui, "Wear Level", wear_str, false);
                draw_kv_row(ui, "Current Charge", cur_str, true);
                draw_kv_row(ui, "Live Charge/Drain Rate", rate_str, true);
                draw_kv_row(ui, "Voltage", volt_str, true);
                draw_kv_row(ui, "Cycle Count", m_cycles, true);
                draw_kv_row(ui, "Estimated Remaining", est_str, false);
                draw_kv_row(ui, "Power Source",
                            b->ac_status == POWER_AC_ONLINE ? "AC Power (Plugged In)" : "Battery Power",
                            false);
                if (b->serial_number[0]) {
                    draw_kv_row(ui, "Serial Number", b->serial_number, true);
                }
            }
        }
    }
}

/* ---------------- Tab 3: Sleep & Wake Troubleshooter ---------------- */

static void draw_wake_tab(power_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    cui_scroll(ui, .id = "power-wake-scroll", .width = CUI_FILL, .height = CUI_FILL, .gap = 12) {
        draw_admin_notice(page, ui, chrome,
                          "Run WinKit as Administrator to view active Sleep Blockers (powercfg /requests) and disarm wake-capable hardware devices.");

        if (page->status.wake_error[0]) {
            cui_alert(ui, "Diagnostics Error", .description = page->status.wake_error,
                      .tone = CUI_TONE_DANGER);
        }

        /* Search & Refresh bar */
        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
            draw_search_input(page, ui, "power-wake-search", page->wake_filter,
                              sizeof page->wake_filter,
                              "Filter sleep blockers, wake timers, or armed devices…");
            if (cui_button(ui, "Run Diagnostics", .icon = CUI_ICON_REFRESH_CW,
                           .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                           .loading = page->status.wake_busy)) {
                power_service_request_scan_wake(page->service);
            }
        }

        /* Summary Metric Cards */
        char m_req[32], m_timer[32], m_dev[32], m_lw[48];
        if (page->status.requests_requires_admin) {
            snprintf(m_req, sizeof m_req, "Admin Req");
        } else {
            snprintf(m_req, sizeof m_req, "%zu", page->requests.count);
        }
        snprintf(m_timer, sizeof m_timer, "%zu", page->timers.count);
        snprintf(m_dev, sizeof m_dev, "%zu", page->wake_devices.count);
        if (page->lastwake.source_type[0]) {
            snprintf(m_lw, sizeof m_lw, "%s", page->lastwake.source_type);
        } else if (page->lastwake.history_count == 0) {
            snprintf(m_lw, sizeof m_lw, "None");
        } else {
            snprintf(m_lw, sizeof m_lw, "Recorded");
        }

        cui_box(ui, .dir = CUI_GRID, .columns = narrow ? 2 : 4, .width = CUI_FILL, .gap = 10) {
            cui_metric(ui, "Last Wake", m_lw, .icon = CUI_ICON_MOON, .width = CUI_FILL);
            cui_metric(ui, "Sleep Blockers", m_req, .icon = CUI_ICON_TRIANGLE_ALERT, .width = CUI_FILL);
            cui_metric(ui, "Wake Timers", m_timer, .icon = CUI_ICON_CLOCK, .width = CUI_FILL);
            cui_metric(ui, "Armed Devices", m_dev, .icon = CUI_ICON_CPU, .width = CUI_FILL);
        }

        /* Card 1: Last Wake Event */
        cui_card(ui, .width = CUI_FILL, .pad = 14, .gap = 10) {
            char lw_badge[32];
            snprintf(lw_badge, sizeof lw_badge, "History: %d", page->lastwake.history_count);
            draw_card_header(ui, CUI_ICON_MOON, "Last Wake Event (powercfg /lastwake)",
                             lw_badge,
                             page->lastwake.history_count > 0 ? CUI_TONE_INFO : CUI_TONE_NEUTRAL,
                             false);
            cui_separator(ui);

            cui_text(ui, page->lastwake.summary[0]
                             ? page->lastwake.summary
                             : (page->status.wake_loaded ? "No wake history recorded." : "Querying last wake event…"),
                     .font = CUI_FONT_MEDIUM, .size = 13);

            if (page->lastwake.source_count > 0) {
                cui_column(ui, .width = CUI_FILL, .gap = 3) {
                    if (page->lastwake.source_type[0]) {
                        draw_kv_row(ui, "Source Type", page->lastwake.source_type, false);
                    }
                    if (page->lastwake.friendly_name[0]) {
                        draw_kv_row(ui, "Device / Owner", page->lastwake.friendly_name, false);
                    }
                    if (page->lastwake.description[0]) {
                        draw_kv_row(ui, "Description", page->lastwake.description, false);
                    }
                    if (page->lastwake.manufacturer[0]) {
                        draw_kv_row(ui, "Manufacturer", page->lastwake.manufacturer, false);
                    }
                    if (page->lastwake.instance_path[0]) {
                        draw_kv_row(ui, "Instance Path", page->lastwake.instance_path, true);
                    }
                }
            }

            if (page->lastwake.raw_text[0]) {
                cui_accordion(ui, "Raw powercfg /lastwake output", &page->lastwake_raw_open) {
                    cui_box(ui, .width = CUI_FILL, .pad = 10, .radius = 8,
                            .bg = CUI_COLOR_SURFACE_MUTED, .border = 1,
                            .border_color = CUI_COLOR_BORDER_SUBTLE) {
                        cui_text(ui, page->lastwake.raw_text, .font = CUI_FONT_MONO,
                                 .size = 11.5f, .color = CUI_COLOR_TEXT_SECONDARY,
                                 .selectable = true, .width = CUI_FILL);
                    }
                }
            }
        }

        /* Card 2: Active Sleep Blockers (powercfg /requests) */
        cui_card(ui, .width = CUI_FILL, .pad = 14, .gap = 10) {
            char rb[32];
            cui_tone rt = CUI_TONE_SUCCESS;
            if (page->status.requests_requires_admin) {
                snprintf(rb, sizeof rb, "Admin Required");
                rt = CUI_TONE_WARNING;
            } else if (page->requests.count > 0) {
                snprintf(rb, sizeof rb, "%zu active", page->requests.count);
                rt = CUI_TONE_DANGER;
            } else {
                snprintf(rb, sizeof rb, "Clear");
                rt = CUI_TONE_SUCCESS;
            }
            draw_card_header(ui, CUI_ICON_TRIANGLE_ALERT,
                             "Active Sleep Blockers (powercfg /requests)",
                             rb, rt, page->requests.count > 0);
            cui_separator(ui);

            if (page->status.requests_requires_admin) {
                cui_row(ui, .width = CUI_FILL, .gap = 10, .align = CUI_ALIGN_CENTER, .wrap = true) {
                    cui_icon(ui, CUI_ICON_SHIELD, 16, CUI_COLOR_WARNING);
                    cui_text(ui, "Windows requires Administrator elevation to inspect active DISPLAY, SYSTEM, EXECUTION, and PERFBOOST power requests.",
                             .size = 12, .color = CUI_COLOR_TEXT_SECONDARY, .width = CUI_FILL);
                    if (cui_button(ui, "Elevate", .icon = CUI_ICON_SHIELD,
                                   .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                        trigger_relaunch_admin(ui, chrome);
                    }
                }
            } else if (page->requests.count == 0) {
                cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                    cui_icon(ui, CUI_ICON_CIRCLE_CHECK, 16, CUI_COLOR_SUCCESS);
                    cui_text(ui, "No active processes, drivers, or services are currently blocking Sleep.",
                             .size = 12.5f, .color = CUI_COLOR_TEXT_SECONDARY);
                }
            } else {
                size_t shown = 0;
                for (size_t i = 0; i < page->requests.count; ++i) {
                    const power_request_item *r = &page->requests.items[i];
                    if (page->wake_filter[0] &&
                        !winkit_str_contains_ci(r->short_name, page->wake_filter) &&
                        !winkit_str_contains_ci(r->caller, page->wake_filter) &&
                        !winkit_str_contains_ci(r->reason, page->wake_filter) &&
                        !winkit_str_contains_ci(power_request_category_label(r->category), page->wake_filter)) {
                        continue;
                    }
                    shown++;
                    cui_push_id_int(ui, (int)i);
                    cui_box(ui, .width = CUI_FILL, .pad = 10, .gap = 4, .radius = 8,
                            .bg = CUI_COLOR_SURFACE_MUTED, .border = 1,
                            .border_color = CUI_COLOR_BORDER_SUBTLE) {
                        cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER, .wrap = true) {
                            cui_badge(ui, power_request_category_label(r->category),
                                      .tone = request_cat_tone(r->category), .size = CUI_SIZE_SM);
                            if (r->caller_type[0]) {
                                cui_badge(ui, r->caller_type, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                            }
                            cui_text(ui, r->short_name, .font = CUI_FONT_MEDIUM, .size = 13);
                        }
                        if (r->reason[0]) {
                            cui_text(ui, r->reason, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
                        }
                        if (r->caller[0]) {
                            cui_text(ui, r->caller, .font = CUI_FONT_MONO, .size = 11,
                                     .color = CUI_COLOR_TEXT_MUTED, .selectable = true);
                        }
                    }
                    cui_pop_id(ui);
                }
                if (shown == 0) {
                    cui_text(ui, "No sleep blockers match your filter.",
                             .size = 12, .color = CUI_COLOR_TEXT_MUTED);
                }
            }
        }

        /* Card 3: Scheduled Wake Timers (powercfg /waketimers) */
        cui_card(ui, .width = CUI_FILL, .pad = 14, .gap = 10) {
            char tb[32];
            snprintf(tb, sizeof tb, "%zu scheduled", page->timers.count);
            draw_card_header(ui, CUI_ICON_CLOCK,
                             "Scheduled Wake Timers (powercfg /waketimers)",
                             tb,
                             page->timers.count > 0 ? CUI_TONE_WARNING : CUI_TONE_SUCCESS,
                             false);
            cui_separator(ui);

            if (page->timers.count == 0) {
                cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                    cui_icon(ui, CUI_ICON_CIRCLE_CHECK, 16, CUI_COLOR_SUCCESS);
                    cui_text(ui, "No scheduled wake timers are active.",
                             .size = 12.5f, .color = CUI_COLOR_TEXT_SECONDARY);
                }
            } else {
                size_t shown = 0;
                for (size_t i = 0; i < page->timers.count; ++i) {
                    const power_waketimer_item *t = &page->timers.items[i];
                    if (page->wake_filter[0] &&
                        !winkit_str_contains_ci(t->short_name, page->wake_filter) &&
                        !winkit_str_contains_ci(t->owner, page->wake_filter) &&
                        !winkit_str_contains_ci(t->reason, page->wake_filter)) {
                        continue;
                    }
                    shown++;
                    cui_push_id_int(ui, (int)i);
                    cui_box(ui, .width = CUI_FILL, .pad = 10, .gap = 4, .radius = 8,
                            .bg = CUI_COLOR_SURFACE_MUTED, .border = 1,
                            .border_color = CUI_COLOR_BORDER_SUBTLE) {
                        cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER, .wrap = true) {
                            if (t->owner_type[0]) {
                                cui_badge(ui, t->owner_type, .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
                            }
                            cui_text(ui, t->short_name, .font = CUI_FONT_MEDIUM, .size = 13);
                            cui_spacer(ui);
                            if (t->expires_at[0]) {
                                cui_badge(ui, t->expires_at, .icon = CUI_ICON_CLOCK,
                                          .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
                            }
                        }
                        if (t->reason[0]) {
                            cui_text(ui, t->reason, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
                        }
                        if (t->owner[0]) {
                            cui_text(ui, t->owner, .font = CUI_FONT_MONO, .size = 11,
                                     .color = CUI_COLOR_TEXT_MUTED, .selectable = true);
                        }
                    }
                    cui_pop_id(ui);
                }
                if (shown == 0) {
                    cui_text(ui, "No wake timers match your filter.",
                             .size = 12, .color = CUI_COLOR_TEXT_MUTED);
                }
            }
        }

        /* Card 4: Wake-Armed Hardware Devices (powercfg /devicequery wake_armed) */
        cui_card(ui, .width = CUI_FILL, .pad = 14, .gap = 10) {
            char db[32];
            snprintf(db, sizeof db, "%zu armed", page->wake_devices.count);
            draw_card_header(ui, CUI_ICON_CPU,
                             "Wake-Armed Hardware Devices (powercfg /devicequery wake_armed)",
                             db,
                             page->wake_devices.count > 0 ? CUI_TONE_INFO : CUI_TONE_SUCCESS,
                             false);
            cui_separator(ui);

            if (page->wake_devices.count == 0) {
                cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                    cui_icon(ui, CUI_ICON_CIRCLE_CHECK, 16, CUI_COLOR_SUCCESS);
                    cui_text(ui, "No hardware devices are currently armed to wake this PC.",
                             .size = 12.5f, .color = CUI_COLOR_TEXT_SECONDARY);
                }
            } else {
                size_t shown = 0;
                for (size_t i = 0; i < page->wake_devices.count; ++i) {
                    const power_wake_device_item *d = &page->wake_devices.items[i];
                    if (page->wake_filter[0] &&
                        !winkit_str_contains_ci(d->name, page->wake_filter)) {
                        continue;
                    }
                    shown++;
                    cui_push_id_int(ui, (int)i);
                    cui_box(ui, .width = CUI_FILL, .pad_x = 12, .pad_y = 9, .radius = 8,
                            .bg = CUI_COLOR_SURFACE_MUTED, .border = 1,
                            .border_color = CUI_COLOR_BORDER_SUBTLE) {
                        cui_row(ui, .width = CUI_FILL, .gap = 10, .align = CUI_ALIGN_CENTER, .wrap = true) {
                            cui_icon(ui, device_icon_for_name(d->name), 15, CUI_COLOR_TEXT_SECONDARY);
                            cui_text(ui, d->name, .font = CUI_FONT_MEDIUM, .size = 12.5f,
                                     .selectable = true, .width = CUI_FILL);
                            if (cui_button(ui, "Disarm Device", .icon = CUI_ICON_X,
                                           .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                                           .disabled = page->status.action_busy || !power_is_safe_device_name(d->name),
                                           .tooltip = page->status.is_admin
                                               ? "Prevent this device from waking the PC (powercfg /devicedisablewake)"
                                               : "Administrator privileges required to disarm wake devices")) {
                                if (!page->status.is_admin) {
                                    notify_ui(chrome, ui,
                                              "Administrator privileges required to disarm wake devices.",
                                              CUI_TONE_WARNING);
                                } else {
                                    power_service_disarm_wake_device(page->service, d->name);
                                }
                            }
                        }
                    }
                    cui_pop_id(ui);
                }
                if (shown == 0) {
                    cui_text(ui, "No wake-armed devices match your filter.",
                             .size = 12, .color = CUI_COLOR_TEXT_MUTED);
                }
            }
        }
    }
}

/* ---------------- Bottom Activity Bar ---------------- */

static void draw_activity_bar(power_page_state *page, cui_ctx *ui, float pad_x) {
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
            snprintf(msg, sizeof msg, "Updating Windows power settings…");
        }
        cui_text(ui, msg, .font = CUI_FONT_MEDIUM, .size = 12, .nowrap = true);
        cui_spacer(ui);
        cui_progress(ui, 0.0f, .indeterminate = true, .width = CUI_PX(88), .height = 5);
    }
}

/* ---------------- Main Page Draw ---------------- */

void power_page_draw(power_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    if (!page || !ui) return;
    sync_service_state(page, ui, chrome, true);

    float pad_x = narrow ? 14.0f : 22.0f;
    float vp_w = cui_viewport_size(ui).x;
    bool compact_bar = narrow || vp_w < 960.0f;

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL) {
        /* Top tab bar + contextual actions */
        cui_row(ui, .width = CUI_FILL, .pad_x = pad_x, .pad_y = 8,
                .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
            char t_plans[40], t_bat[40], t_wake[40];

            if (page->status.plans_loaded) {
                snprintf(t_plans, sizeof t_plans, "Power Plans (%zu)", page->plans.count);
            } else {
                snprintf(t_plans, sizeof t_plans, "Power Plans");
            }

            if (page->status.battery_loaded && page->battery.present && page->battery.has_health) {
                snprintf(t_bat, sizeof t_bat, "Battery Health (%.0f%%)", (double)page->battery.health_pct);
            } else {
                snprintf(t_bat, sizeof t_bat, "Battery Health");
            }

            if (page->status.wake_loaded && page->requests.count > 0) {
                snprintf(t_wake, sizeof t_wake, "Sleep & Wake (%zu)", page->requests.count);
            } else {
                snprintf(t_wake, sizeof t_wake, "Sleep & Wake");
            }

            const char *tab_labels[POWER_TAB_COUNT] = { t_plans, t_bat, t_wake };
            static const char *const tab_icons[POWER_TAB_COUNT] = {
                CUI_ICON_ZAP, CUI_ICON_BATTERY, CUI_ICON_MOON
            };

            cui_tabs(ui, "power-tabs", tab_labels, POWER_TAB_COUNT, &page->active_tab,
                     .variant = CUI_TABS_PILL, .icons = tab_icons);

            cui_spacer(ui);

            cui_row(ui, .gap = 6, .align = CUI_ALIGN_CENTER) {
                bool active_busy =
                    (page->active_tab == POWER_TAB_PLANS && page->status.plans_busy) ||
                    (page->active_tab == POWER_TAB_BATTERY && page->status.battery_busy) ||
                    (page->active_tab == POWER_TAB_WAKE && page->status.wake_busy);

                if (compact_bar) {
                    if (cui_icon_button(ui, CUI_ICON_REFRESH_CW, .size = CUI_SIZE_SM,
                                        .loading = active_busy,
                                        .tooltip = "Refresh current tab")) {
                        if (page->active_tab == POWER_TAB_PLANS)
                            power_service_request_scan_plans(page->service);
                        else if (page->active_tab == POWER_TAB_BATTERY)
                            power_service_request_scan_battery(page->service);
                        else
                            power_service_request_scan_wake(page->service);
                    }
                } else {
                    if (cui_button(ui, "Refresh", .icon = CUI_ICON_REFRESH_CW,
                                   .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                                   .loading = active_busy,
                                   .tooltip = "Refresh current tab")) {
                        if (page->active_tab == POWER_TAB_PLANS)
                            power_service_request_scan_plans(page->service);
                        else if (page->active_tab == POWER_TAB_BATTERY)
                            power_service_request_scan_battery(page->service);
                        else
                            power_service_request_scan_wake(page->service);
                    }
                }

                if (cui_icon_button(ui, CUI_ICON_DOWNLOAD, .size = CUI_SIZE_SM,
                                    .tooltip = "Export JSON snapshot (Ctrl+S)")) {
                    power_page_trigger_export(page, ui, chrome);
                }
            }
        }
        cui_separator(ui);

        /* Active tab body */
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .pad_x = pad_x, .pad_top = 12, .pad_bottom = 12, .gap = 10) {
            switch (page->active_tab) {
            case POWER_TAB_PLANS:
                draw_plans_tab(page, ui, chrome, narrow);
                break;
            case POWER_TAB_BATTERY:
                draw_battery_tab(page, ui, chrome, narrow);
                break;
            case POWER_TAB_WAKE:
                draw_wake_tab(page, ui, chrome, narrow);
                break;
            default:
                page->active_tab = POWER_TAB_PLANS;
                draw_plans_tab(page, ui, chrome, narrow);
                break;
            }
        }

        draw_activity_bar(page, ui, pad_x);
    }
}

/* ---------------- Command Palette Integration ---------------- */

static void cmd_refresh_all(cui_ctx *ui, void *user) {
    (void)ui;
    power_page_state *page = user;
    if (page && page->service) power_service_request_scan_all(page->service);
}

static void cmd_unlock_ultimate(cui_ctx *ui, void *user) {
    (void)ui;
    power_page_state *page = user;
    if (page && page->service) {
        page->active_tab = POWER_TAB_PLANS;
        power_service_unlock_ultimate_plan(page->service);
    }
}

static void cmd_toggle_hibernation(cui_ctx *ui, void *user) {
    (void)ui;
    power_page_state *page = user;
    if (page && page->service) {
        page->active_tab = POWER_TAB_PLANS;
        power_service_set_hibernation(page->service, !page->status.hibernation_enabled);
    }
}

static void cmd_battery_report(cui_ctx *ui, void *user) {
    (void)ui;
    power_page_state *page = user;
    if (page && page->service) {
        page->active_tab = POWER_TAB_BATTERY;
        power_service_generate_battery_report(page->service);
    }
}

static void cmd_run_wake_diag(cui_ctx *ui, void *user) {
    (void)ui;
    power_page_state *page = user;
    if (page && page->service) {
        page->active_tab = POWER_TAB_WAKE;
        power_service_request_scan_wake(page->service);
    }
}

static void cmd_export(cui_ctx *ui, void *user) {
    power_page_state *page = user;
    if (page && ui) power_page_trigger_export(page, ui, NULL);
}

void power_page_provide_palette_commands(power_page_state *page, app_palette_builder *builder) {
    if (!page || !builder) return;
    app_palette_add(builder, &(app_palette_command){
        .title = "Power: Refresh Plans, Battery & Wake Diagnostics",
        .icon = CUI_ICON_REFRESH_CW,
        .group = "Power & Battery",
        .on_trigger = cmd_refresh_all,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Power: Unlock Ultimate Performance Plan",
        .icon = CUI_ICON_ROCKET,
        .group = "Power & Battery",
        .on_trigger = cmd_unlock_ultimate,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Power: Toggle Hibernation",
        .icon = CUI_ICON_MOON,
        .group = "Power & Battery",
        .on_trigger = cmd_toggle_hibernation,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Power: Generate Windows HTML Battery Report",
        .icon = CUI_ICON_FILE_TEXT,
        .group = "Power & Battery",
        .on_trigger = cmd_battery_report,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Power: Run Sleep & Wake Troubleshooter",
        .icon = CUI_ICON_ACTIVITY,
        .group = "Power & Battery",
        .on_trigger = cmd_run_wake_diag,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Power: Export JSON Snapshot…",
        .icon = CUI_ICON_DOWNLOAD,
        .group = "Power & Battery",
        .on_trigger = cmd_export,
        .user = page,
    });
}
