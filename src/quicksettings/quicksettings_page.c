#include "quicksettings_page.h"
#include "winkit_common.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- Helpers ---------------- */

static cui_tone event_level_tone(qs_event_level lvl) {
    switch (lvl) {
    case QS_EVENT_SUCCESS: return CUI_TONE_SUCCESS;
    case QS_EVENT_WARNING: return CUI_TONE_WARNING;
    case QS_EVENT_ERROR:   return CUI_TONE_DANGER;
    default:               return CUI_TONE_INFO;
    }
}

static void notify_user(app_chrome *chrome, cui_ctx *ui, const char *msg, cui_tone tone) {
    if (!msg || !msg[0]) return;
    if (chrome && ui) app_chrome_notify(chrome, ui, msg, tone);
    else if (ui) cui_toast(ui, msg, .tone = tone);
}

static bool category_visible(const quicksettings_page_state *page, qs_category cat) {
    return page->active_category == QS_CAT_ALL || page->active_category == cat;
}

/* ---------------- Service Synchronization ---------------- */

static void sync_service_state(quicksettings_page_state *page, cui_ctx *ui,
                               app_chrome *chrome, bool start_if_needed) {
    if (!page || !page->service) return;

    if (start_if_needed && !page->initial_scan_started && !page->screenshot_mode) {
        page->initial_scan_started = true;
        qs_service_request_scan(page->service);
    }

    qs_service_get_status(page->service, &page->status);

    if (page->status.generation != page->synced_gen &&
        page->status.completed_seq == page->status.submitted_seq) {
        page->synced_gen = page->status.generation;
        qs_service_copy_snapshot(page->service, &page->snap);
        if (!page->power_source_initialized && page->status.loaded) {
            page->power_source_initialized = true;
            page->power_source_tab = (page->snap.has_battery && !page->snap.on_ac_power) ? 1 : 0;
        }
    }

    qs_event ev;
    while (qs_service_pop_event(page->service, &ev)) {
        notify_user(chrome, ui, ev.message, event_level_tone(ev.level));
    }

    if (ui && (page->status.scan_busy || page->status.action_busy)) {
        cui_request_wakeup(ui, 0.05f);
    }
}

/* ---------------- Lifecycle ---------------- */

void quicksettings_page_init(quicksettings_page_state *page, bool screenshot_mode) {
    if (!page) return;
    memset(page, 0, sizeof *page);
    page->screenshot_mode = screenshot_mode;
    page->active_category = QS_CAT_ALL;
    qs_snapshot_init(&page->snap);
    page->service = qs_service_create();
    if (page->service) {
        qs_service_get_status(page->service, &page->status);
        page->synced_gen = page->status.generation;
    }
}

void quicksettings_page_shutdown(quicksettings_page_state *page) {
    if (!page) return;
    if (page->service) {
        qs_service_destroy(page->service);
        page->service = NULL;
    }
}

void quicksettings_page_tick_background(quicksettings_page_state *page, cui_ctx *ui,
                                        app_chrome *chrome) {
    sync_service_state(page, ui, chrome, false);
}

void quicksettings_page_focus_search(quicksettings_page_state *page) {
    if (page) page->focus_search_pending = true;
}

const char *quicksettings_page_sidebar_badge(quicksettings_page_state *page) {
    if (!page) return NULL;
    if (page->status.keep_awake_active || page->snap.keep_awake) {
        snprintf(page->badge_buf, sizeof page->badge_buf, "Awake");
        return page->badge_buf;
    }
    return NULL;
}

/* ---------------- Command Palette Integration ---------------- */

static void on_pal_refresh(cui_ctx *ui, void *user) {
    (void)ui;
    quicksettings_page_state *page = user;
    if (page && page->service) qs_service_request_scan(page->service);
}

static void on_pal_toggle_dark(cui_ctx *ui, void *user) {
    (void)ui;
    quicksettings_page_state *page = user;
    if (!page || !page->service) return;
    bool next = !(page->snap.apps_dark_mode && page->snap.system_dark_mode);
    page->snap.apps_dark_mode = next;
    page->snap.system_dark_mode = next;
    qs_service_set_both_dark(page->service, next);
}

static void on_pal_toggle_awake(cui_ctx *ui, void *user) {
    (void)ui;
    quicksettings_page_state *page = user;
    if (!page || !page->service) return;
    page->snap.keep_awake = !page->snap.keep_awake;
    qs_service_set_keep_awake(page->service, page->snap.keep_awake, page->snap.keep_display_awake);
}

static void on_pal_toggle_mute_out(cui_ctx *ui, void *user) {
    (void)ui;
    quicksettings_page_state *page = user;
    if (!page || !page->service) return;
    page->snap.audio_out_muted = !page->snap.audio_out_muted;
    qs_service_set_audio_out_mute(page->service, page->snap.audio_out_muted);
}

static void on_pal_toggle_mute_mic(cui_ctx *ui, void *user) {
    (void)ui;
    quicksettings_page_state *page = user;
    if (!page || !page->service) return;
    page->snap.audio_in_muted = !page->snap.audio_in_muted;
    qs_service_set_audio_in_mute(page->service, page->snap.audio_in_muted);
}

static void on_pal_toggle_file_ext(cui_ctx *ui, void *user) {
    (void)ui;
    quicksettings_page_state *page = user;
    if (!page || !page->service) return;
    page->snap.show_file_extensions = !page->snap.show_file_extensions;
    qs_service_set_show_file_ext(page->service, page->snap.show_file_extensions);
}

static void on_pal_toggle_hidden(cui_ctx *ui, void *user) {
    (void)ui;
    quicksettings_page_state *page = user;
    if (!page || !page->service) return;
    page->snap.show_hidden_files = !page->snap.show_hidden_files;
    qs_service_set_show_hidden(page->service, page->snap.show_hidden_files);
}

static void on_pal_restart_explorer(cui_ctx *ui, void *user) {
    (void)ui;
    quicksettings_page_state *page = user;
    if (page && page->service) qs_service_run_action(page->service, QS_ACTION_RESTART_EXPLORER);
}

static void on_pal_lock_pc(cui_ctx *ui, void *user) {
    (void)ui;
    quicksettings_page_state *page = user;
    if (page && page->service) qs_service_run_action(page->service, QS_ACTION_LOCK_PC);
}

static void on_pal_flush_dns(cui_ctx *ui, void *user) {
    (void)ui;
    quicksettings_page_state *page = user;
    if (page && page->service) qs_service_run_action(page->service, QS_ACTION_FLUSH_DNS);
}

static void on_pal_clear_clipboard(cui_ctx *ui, void *user) {
    (void)ui;
    quicksettings_page_state *page = user;
    if (page && page->service) qs_service_run_action(page->service, QS_ACTION_CLEAR_CLIPBOARD);
}

static void on_pal_toggle_antivirus(cui_ctx *ui, void *user) {
    (void)ui;
    quicksettings_page_state *page = user;
    if (!page || !page->service) return;
    bool next = !page->snap.antivirus_enabled;
    if (page->status.is_admin && page->snap.antivirus_available &&
        !page->snap.antivirus_tamper_protected &&
        !(page->snap.antivirus_third_party && !page->snap.antivirus_service_enabled)) {
        page->snap.antivirus_enabled = next;
    }
    qs_service_set_antivirus(page->service, next);
}

static void on_pal_toggle_rdp(cui_ctx *ui, void *user) {
    (void)ui;
    quicksettings_page_state *page = user;
    if (!page || !page->service) return;
    bool next = !page->snap.rdp_enabled;
    if (page->status.is_admin) {
        page->snap.rdp_enabled = next;
    }
    qs_service_set_rdp(page->service, next);
}

void quicksettings_page_provide_palette_commands(quicksettings_page_state *page,
                                                 app_palette_builder *builder) {
    if (!page || !builder) return;
    app_palette_add(builder, &(app_palette_command){
        .title = "Quick Settings: Refresh Live State",
        .icon = CUI_ICON_REFRESH_CW,
        .group = "Quick Settings",
        .on_trigger = on_pal_refresh,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Quick Settings: Toggle Windows Dark / Light Mode",
        .icon = CUI_ICON_MOON,
        .group = "Quick Settings",
        .on_trigger = on_pal_toggle_dark,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = page->snap.keep_awake
            ? "Quick Settings: Disable Keep Awake"
            : "Quick Settings: Enable Keep Awake (Prevent Sleep)",
        .icon = CUI_ICON_SUN,
        .group = "Quick Settings",
        .on_trigger = on_pal_toggle_awake,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = page->snap.audio_out_muted
            ? "Quick Settings: Unmute Speaker Volume"
            : "Quick Settings: Mute Speaker Volume",
        .icon = page->snap.audio_out_muted ? CUI_ICON_VOLUME_2 : CUI_ICON_VOLUME_X,
        .group = "Quick Settings",
        .on_trigger = on_pal_toggle_mute_out,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = page->snap.audio_in_muted
            ? "Quick Settings: Unmute Microphone"
            : "Quick Settings: Mute Microphone",
        .icon = CUI_ICON_MIC,
        .group = "Quick Settings",
        .on_trigger = on_pal_toggle_mute_mic,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Quick Settings: Toggle Show File Extensions",
        .icon = CUI_ICON_FILE,
        .group = "Quick Settings",
        .on_trigger = on_pal_toggle_file_ext,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Quick Settings: Toggle Show Hidden Files",
        .icon = CUI_ICON_EYE,
        .group = "Quick Settings",
        .on_trigger = on_pal_toggle_hidden,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Quick Settings: Restart Windows Explorer",
        .icon = CUI_ICON_REFRESH_CW,
        .group = "Quick Settings",
        .on_trigger = on_pal_restart_explorer,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Quick Settings: Lock PC",
        .icon = CUI_ICON_LOCK,
        .group = "Quick Settings",
        .on_trigger = on_pal_lock_pc,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Quick Settings: Flush DNS Cache",
        .icon = CUI_ICON_GLOBE,
        .group = "Quick Settings",
        .on_trigger = on_pal_flush_dns,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Quick Settings: Clear Clipboard",
        .icon = CUI_ICON_CLIPBOARD,
        .group = "Quick Settings",
        .on_trigger = on_pal_clear_clipboard,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = page->snap.antivirus_enabled
            ? "Quick Settings: Disable Microsoft Defender Antivirus"
            : "Quick Settings: Enable Microsoft Defender Antivirus",
        .icon = CUI_ICON_SHIELD,
        .group = "Quick Settings",
        .on_trigger = on_pal_toggle_antivirus,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = page->snap.rdp_enabled
            ? "Quick Settings: Disable Remote Desktop (RDP)"
            : "Quick Settings: Enable Remote Desktop (RDP)",
        .icon = CUI_ICON_MONITOR,
        .group = "Quick Settings",
        .on_trigger = on_pal_toggle_rdp,
        .user = page,
    });
}

/* ---------------- Reusable UI Building Blocks ---------------- */

static void draw_card_header(cui_ctx *ui, const char *icon, const char *title,
                             const char *subtitle, const char *badge, cui_tone badge_tone) {
    cui_column(ui, .width = CUI_FILL, .gap = 2) {
        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
            cui_icon(ui, icon, 16, CUI_COLOR_ACCENT);
            cui_text(ui, title, .font = CUI_FONT_MEDIUM, .size = 14.5f);
            cui_spacer(ui);
            if (badge && badge[0]) {
                cui_badge(ui, badge, .tone = badge_tone, .size = CUI_SIZE_SM);
            }
        }
        if (subtitle && subtitle[0]) {
            cui_text(ui, subtitle, .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED);
        }
    }
}

static bool draw_admin_switch_row(cui_ctx *ui, const char *label, const char *desc,
                                  bool *value, bool is_admin, bool extra_disabled) {
    bool locked = !is_admin;
    bool changed = false;
    cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
        cui_box(ui, .width = CUI_FILL) {
            changed = cui_switch(ui, label, value,
                                 .description = desc,
                                 .disabled = locked || extra_disabled);
        }
        cui_badge(ui, "Admin", .icon = CUI_ICON_SHIELD,
                  .tone = is_admin ? CUI_TONE_NEUTRAL : CUI_TONE_INFO,
                  .size = CUI_SIZE_SM);
    }
    return changed;
}

static bool draw_status_admin_switch_row(cui_ctx *ui, const char *label, const char *desc,
                                         bool *value, bool is_admin, bool extra_disabled,
                                         const char *status_badge, cui_tone status_tone) {
    bool locked = !is_admin;
    bool changed = false;
    cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
        cui_box(ui, .width = CUI_FILL) {
            changed = cui_switch(ui, label, value,
                                 .description = desc,
                                 .disabled = locked || extra_disabled);
        }
        if (status_badge && status_badge[0]) {
            cui_badge(ui, status_badge, .tone = status_tone, .size = CUI_SIZE_SM);
        }
        cui_badge(ui, "Admin", .icon = CUI_ICON_SHIELD,
                  .tone = is_admin ? CUI_TONE_NEUTRAL : CUI_TONE_INFO,
                  .size = CUI_SIZE_SM);
    }
    return changed;
}

static bool draw_timeout_select(cui_ctx *ui, const char *id, const char *label,
                                const qs_timeout_preset *presets, size_t preset_count,
                                uint32_t current_sec, uint32_t *new_sec_out, bool disabled) {
    const char *labels[16];
    uint32_t values[16];
    char custom_buf[48] = { 0 };
    int count = 0;

    for (size_t i = 0; i < preset_count && count < 15; ++i) {
        labels[count] = presets[i].label;
        values[count] = presets[i].seconds;
        count++;
    }

    int idx = qs_find_timeout_preset(presets, preset_count, current_sec);
    if (idx < 0 && count < 16) {
        char fmt[32];
        qs_format_timeout_label(current_sec, fmt, sizeof fmt);
        snprintf(custom_buf, sizeof custom_buf, "Custom (%s)", fmt);
        labels[count] = custom_buf;
        values[count] = current_sec;
        idx = count;
        count++;
    }

    cui_row(ui, .width = CUI_FILL, .gap = 10, .align = CUI_ALIGN_CENTER, .wrap = true) {
        cui_text(ui, label, .font = CUI_FONT_MEDIUM, .size = 12.5f, .width = CUI_PX(128));
        int chosen = idx;
        if (cui_select(ui, id, labels, count, &chosen, .width = CUI_FILL, .disabled = disabled)) {
            if (chosen >= 0 && chosen < count && values[chosen] != current_sec) {
                if (new_sec_out) *new_sec_out = values[chosen];
                return true;
            }
        }
    }
    return false;
}

/* ---------------- Section Cards ---------------- */

static bool draw_quick_actions_card(quicksettings_page_state *page, cui_ctx *ui) {
    if (!category_visible(page, QS_CAT_ALL) && page->active_category != QS_CAT_POWER &&
        page->active_category != QS_CAT_SYSTEM && page->active_category != QS_CAT_EXPLORER) {
        return false;
    }

    const char *q = page->filter;
    size_t total = qs_quick_action_count();
    size_t matched = 0;
    for (size_t i = 0; i < total; ++i) {
        const qs_quick_action_def *a = qs_quick_action_get(i);
        if (a && qs_matches_query(q, a->label, a->description, a->keywords)) matched++;
    }
    if (matched == 0) return false;

    cui_card(ui, .id = "qs-card-actions", .width = CUI_FILL, .pad_x = 14, .pad_y = 12,
             .gap = 10, .radius = 10) {
        draw_card_header(ui, CUI_ICON_ZAP, "Quick Actions",
                         "One-click everyday Windows actions.", NULL, CUI_TONE_NEUTRAL);

        cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
            for (size_t i = 0; i < total; ++i) {
                const qs_quick_action_def *a = qs_quick_action_get(i);
                if (!a || !qs_matches_query(q, a->label, a->description, a->keywords)) continue;

                cui_push_id(ui, a->slug);
                if (a->needs_confirm) {
                    char pop_id[64];
                    snprintf(pop_id, sizeof pop_id, "qs-act-pop-%s", a->slug);
                    if (cui_button(ui, a->label, .icon = a->icon,
                                   .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                                   .tooltip = a->description)) {
                        cui_popover_open(ui, pop_id);
                    }
                    if (cui_confirm_popover(ui, pop_id,
                                            .title = a->confirm_title,
                                            .description = a->confirm_body,
                                            .confirm_label = a->confirm_button,
                                            .danger = (a->id == QS_ACTION_EMPTY_RECYCLE_BIN))) {
                        if (page->service) qs_service_run_action(page->service, a->id);
                    }
                } else {
                    if (cui_button(ui, a->label, .icon = a->icon,
                                   .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                                   .tooltip = a->description)) {
                        if (page->service) qs_service_run_action(page->service, a->id);
                    }
                }
                cui_pop_id(ui);
            }
        }
    }
    return true;
}

static bool draw_audio_display_card(quicksettings_page_state *page, cui_ctx *ui) {
    if (!category_visible(page, QS_CAT_AUDIO_DISPLAY)) return false;
    const char *q = page->filter;

    bool show_vol = qs_matches_query(q, "Output Volume", page->snap.audio_out_name,
                                     "audio sound speaker headphones mute volume");
    bool show_mic = qs_matches_query(q, "Microphone", page->snap.audio_in_name,
                                     "mic input recording mute voice audio");
    bool show_bright = qs_matches_query(q, "Screen Brightness",
                                        qs_brightness_backend_label(page->snap.brightness_backend),
                                        "display backlight monitor dim brightness screen");
    if (!show_vol && !show_mic && !show_bright) return false;

    cui_card(ui, .id = "qs-card-audio-display", .width = CUI_FILL, .pad_x = 14, .pad_y = 14,
             .gap = 12, .radius = 10) {
        draw_card_header(ui, CUI_ICON_VOLUME_2, "Audio & Display",
                         "Live speaker, microphone, and display brightness controls.",
                         NULL, CUI_TONE_NEUTRAL);

        if (show_vol) {
            cui_column(ui, .width = CUI_FILL, .gap = 6) {
                cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                    cui_text(ui, "Output Volume", .font = CUI_FONT_MEDIUM, .size = 12.5f);
                    if (page->snap.audio_out_available && page->snap.audio_out_name[0]) {
                        cui_text(ui, page->snap.audio_out_name, .size = 11.5f,
                                 .color = CUI_COLOR_TEXT_MUTED, .nowrap = true, .width = CUI_FILL);
                    } else if (!page->snap.audio_out_available) {
                        cui_text(ui, "No output device detected", .size = 11.5f,
                                 .color = CUI_COLOR_TEXT_MUTED, .width = CUI_FILL);
                    } else {
                        cui_spacer(ui);
                    }
                    char vbuf[16];
                    snprintf(vbuf, sizeof vbuf, "%d%%", page->snap.audio_out_volume);
                    cui_text(ui, page->snap.audio_out_muted ? "Muted" : vbuf,
                             .font = CUI_FONT_MEDIUM, .size = 12, .tabular = true,
                             .color = page->snap.audio_out_muted ? CUI_COLOR_DANGER
                                                                 : CUI_COLOR_TEXT_SECONDARY);
                }
                cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                    if (cui_button(ui, page->snap.audio_out_muted ? "Muted###qs-mute-out"
                                                                  : "Mute###qs-mute-out",
                                   .icon = page->snap.audio_out_muted ? CUI_ICON_VOLUME_X
                                                                      : CUI_ICON_VOLUME_2,
                                   .variant = page->snap.audio_out_muted ? CUI_BUTTON_DANGER
                                                                         : CUI_BUTTON_SECONDARY,
                                   .size = CUI_SIZE_SM,
                                   .disabled = !page->snap.audio_out_available,
                                   .tooltip = "Mute or unmute default audio output")) {
                        page->snap.audio_out_muted = !page->snap.audio_out_muted;
                        if (page->service) {
                            qs_service_set_audio_out_mute(page->service, page->snap.audio_out_muted);
                        }
                    }
                    float vol = (float)page->snap.audio_out_volume;
                    if (cui_slider(ui, "##qs-vol-out", &vol, 0.0f, 100.0f,
                                   .step = 1.0f, .show_value = false,
                                   .disabled = !page->snap.audio_out_available,
                                   .width = CUI_FILL)) {
                        int ivol = qs_clamp_percent((int)lroundf(vol));
                        if (ivol != page->snap.audio_out_volume) {
                            page->snap.audio_out_volume = ivol;
                            if (page->service) qs_service_set_audio_out_volume(page->service, ivol);
                        }
                    }
                }
            }
        }

        if (show_mic) {
            if (show_vol) cui_separator(ui);
            cui_column(ui, .width = CUI_FILL, .gap = 6) {
                cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                    cui_text(ui, "Microphone", .font = CUI_FONT_MEDIUM, .size = 12.5f);
                    if (page->snap.audio_in_available && page->snap.audio_in_name[0]) {
                        cui_text(ui, page->snap.audio_in_name, .size = 11.5f,
                                 .color = CUI_COLOR_TEXT_MUTED, .nowrap = true, .width = CUI_FILL);
                    } else if (!page->snap.audio_in_available) {
                        cui_text(ui, "No microphone detected", .size = 11.5f,
                                 .color = CUI_COLOR_TEXT_MUTED, .width = CUI_FILL);
                    } else {
                        cui_spacer(ui);
                    }
                    char mbuf[16];
                    snprintf(mbuf, sizeof mbuf, "%d%%", page->snap.audio_in_volume);
                    cui_text(ui, page->snap.audio_in_muted ? "Muted" : mbuf,
                             .font = CUI_FONT_MEDIUM, .size = 12, .tabular = true,
                             .color = page->snap.audio_in_muted ? CUI_COLOR_DANGER
                                                                : CUI_COLOR_TEXT_SECONDARY);
                }
                cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                    if (cui_button(ui, page->snap.audio_in_muted ? "Muted###qs-mute-in"
                                                                 : "Mute###qs-mute-in",
                                   .icon = CUI_ICON_MIC,
                                   .variant = page->snap.audio_in_muted ? CUI_BUTTON_DANGER
                                                                        : CUI_BUTTON_SECONDARY,
                                   .size = CUI_SIZE_SM,
                                   .disabled = !page->snap.audio_in_available,
                                   .tooltip = "Mute or unmute default microphone")) {
                        page->snap.audio_in_muted = !page->snap.audio_in_muted;
                        if (page->service) {
                            qs_service_set_audio_in_mute(page->service, page->snap.audio_in_muted);
                        }
                    }
                    float mic = (float)page->snap.audio_in_volume;
                    if (cui_slider(ui, "##qs-vol-in", &mic, 0.0f, 100.0f,
                                   .step = 1.0f, .show_value = false,
                                   .disabled = !page->snap.audio_in_available,
                                   .width = CUI_FILL)) {
                        int imic = qs_clamp_percent((int)lroundf(mic));
                        if (imic != page->snap.audio_in_volume) {
                            page->snap.audio_in_volume = imic;
                            if (page->service) qs_service_set_audio_in_volume(page->service, imic);
                        }
                    }
                }
            }
        }

        if (show_bright) {
            if (show_vol || show_mic) cui_separator(ui);
            cui_column(ui, .width = CUI_FILL, .gap = 6) {
                cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                    cui_text(ui, "Screen Brightness", .font = CUI_FONT_MEDIUM, .size = 12.5f);
                    cui_spacer(ui);
                    if (page->snap.brightness_supported) {
                        cui_badge(ui, qs_brightness_backend_label(page->snap.brightness_backend),
                                  .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                        char bbuf[16];
                        snprintf(bbuf, sizeof bbuf, "%d%%", page->snap.brightness_level);
                        cui_text(ui, bbuf, .font = CUI_FONT_MEDIUM, .size = 12,
                                 .tabular = true, .color = CUI_COLOR_TEXT_SECONDARY);
                    }
                }
                if (page->snap.brightness_supported) {
                    cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                        cui_icon(ui, CUI_ICON_SUN, 15, CUI_COLOR_TEXT_SECONDARY);
                        float br = (float)page->snap.brightness_level;
                        if (cui_slider(ui, "##qs-brightness", &br, 0.0f, 100.0f,
                                       .step = 1.0f, .show_value = false,
                                       .width = CUI_FILL)) {
                            int ibr = qs_clamp_percent((int)lroundf(br));
                            if (ibr != page->snap.brightness_level) {
                                page->snap.brightness_level = ibr;
                                if (page->service) qs_service_set_brightness(page->service, ibr);
                            }
                        }
                    }
                } else {
                    cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
                        cui_text(ui, "Hardware brightness control is unavailable on this monitor.",
                                 .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED, .width = CUI_FILL);
                        if (cui_button(ui, "Display Settings", .icon = CUI_ICON_EXTERNAL_LINK,
                                       .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM)) {
                            if (page->service &&
                                !qs_service_open_shortcut(page->service, "Display", "ms-settings:display")) {
                                cui_request_redraw(ui);
                            }
                        }
                    }
                }
            }
        }
    }
    return true;
}

static bool draw_appearance_card(quicksettings_page_state *page, cui_ctx *ui) {
    if (!category_visible(page, QS_CAT_APPEARANCE)) return false;
    const char *q = page->filter;

    bool show_app_theme = qs_matches_query(q, "App Theme", "Light or Dark mode for Windows apps",
                                           "dark light mode theme appearance color");
    bool show_sys_theme = qs_matches_query(q, "Windows & Taskbar Theme",
                                           "Light or Dark mode for Start menu and taskbar",
                                           "dark light mode shell taskbar start theme");
    bool show_transp = qs_matches_query(q, "Transparency Effects",
                                        "Acrylic and Mica translucency on surfaces",
                                        "blur mica acrylic glass transparency visual");
    bool show_acc_tb = qs_matches_query(q, "Accent Color on Start & Taskbar",
                                        "Tint Start menu and taskbar (active in Dark shell mode)",
                                        "accent color taskbar start personalize");
    bool show_acc_ttl = qs_matches_query(q, "Accent Color on Title Bars",
                                         "Show Windows accent color on window title bars and borders",
                                         "accent color titlebar window border dwm");
    bool show_anim = qs_matches_query(q, "Window & UI Animations",
                                      "Enable smooth minimize, maximize, and control animations",
                                      "reduce motion animation performance visual effects");

    if (!show_app_theme && !show_sys_theme && !show_transp &&
        !show_acc_tb && !show_acc_ttl && !show_anim) {
        return false;
    }

    static const char *const k_theme_labels[] = { "Light", "Dark" };
    static const char *const k_theme_icons[] = { CUI_ICON_SUN, CUI_ICON_MOON };

    cui_card(ui, .id = "qs-card-appearance", .width = CUI_FILL, .pad_x = 14, .pad_y = 14,
             .gap = 10, .radius = 10) {
        draw_card_header(ui, CUI_ICON_PALETTE, "Appearance & Theme",
                         "Instant Windows dark mode, transparency, accent, and motion controls.",
                         NULL, CUI_TONE_NEUTRAL);

        if (show_app_theme) {
            cui_row(ui, .width = CUI_FILL, .gap = 10, .align = CUI_ALIGN_CENTER, .wrap = true) {
                cui_column(ui, .width = CUI_FILL, .gap = 1) {
                    cui_text(ui, "App Theme", .font = CUI_FONT_MEDIUM, .size = 12.5f);
                    cui_text(ui, "Controls Dark/Light mode for Explorer and Windows apps",
                             .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED);
                }
                int idx = page->snap.apps_dark_mode ? 1 : 0;
                if (cui_segmented(ui, "qs-app-theme", k_theme_labels, 2, &idx,
                                  .icons = k_theme_icons, .size = CUI_SIZE_SM)) {
                    page->snap.apps_dark_mode = (idx == 1);
                    if (page->service) qs_service_set_apps_dark(page->service, page->snap.apps_dark_mode);
                }
            }
        }

        if (show_sys_theme) {
            cui_row(ui, .width = CUI_FILL, .gap = 10, .align = CUI_ALIGN_CENTER, .wrap = true) {
                cui_column(ui, .width = CUI_FILL, .gap = 1) {
                    cui_text(ui, "Windows & Taskbar Theme", .font = CUI_FONT_MEDIUM, .size = 12.5f);
                    cui_text(ui, "Controls Dark/Light mode for Start, Taskbar, and Action Center",
                             .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED);
                }
                int idx = page->snap.system_dark_mode ? 1 : 0;
                if (cui_segmented(ui, "qs-sys-theme", k_theme_labels, 2, &idx,
                                  .icons = k_theme_icons, .size = CUI_SIZE_SM)) {
                    page->snap.system_dark_mode = (idx == 1);
                    if (page->service) qs_service_set_system_dark(page->service, page->snap.system_dark_mode);
                }
            }
        }

        if ((show_app_theme || show_sys_theme) &&
            (show_transp || show_acc_tb || show_acc_ttl || show_anim)) {
            cui_separator(ui);
        }

        if (show_transp) {
            if (cui_switch(ui, "Transparency Effects", &page->snap.transparency_enabled,
                           .description = "Enable Acrylic & Mica translucency across Windows")) {
                if (page->service) {
                    qs_service_set_transparency(page->service, page->snap.transparency_enabled);
                }
            }
        }
        if (show_acc_tb) {
            if (cui_switch(ui, "Accent Color on Start & Taskbar", &page->snap.accent_on_taskbar,
                           .description = "Applies when Windows & Taskbar theme is set to Dark")) {
                if (page->service) {
                    qs_service_set_accent_taskbar(page->service, page->snap.accent_on_taskbar);
                }
            }
        }
        if (show_acc_ttl) {
            if (cui_switch(ui, "Accent Color on Title Bars & Borders", &page->snap.accent_on_titlebars,
                           .description = "Tint active window title bars and borders")) {
                if (page->service) {
                    qs_service_set_accent_titlebars(page->service, page->snap.accent_on_titlebars);
                }
            }
        }
        if (show_anim) {
            if (cui_switch(ui, "Window & UI Animations", &page->snap.animations_enabled,
                           .description = "Turn off for reduced motion and snappier window transitions")) {
                if (page->service) {
                    qs_service_set_animations(page->service, page->snap.animations_enabled);
                }
            }
        }
    }
    return true;
}

static bool draw_power_card(quicksettings_page_state *page, cui_ctx *ui) {
    if (!category_visible(page, QS_CAT_POWER)) return false;
    const char *q = page->filter;

    bool show_plan = qs_matches_query(q, "Active Power Plan",
                                      "Balanced High Performance Power Saver scheme",
                                      "power plan battery performance cpu");
    bool show_awake = qs_matches_query(q, "Keep Awake",
                                       "Prevent PC and display from sleeping while WinKit is open",
                                       "caffeine awake sleep prevent screen stay on");
    bool show_screen_to = qs_matches_query(q, "Screen Turn-Off Timeout",
                                           "Minutes before Windows turns off the display",
                                           "display screen sleep idle timeout power");
    bool show_sleep_to = qs_matches_query(q, "PC Sleep Timeout",
                                          "Minutes before Windows enters Sleep mode",
                                          "standby sleep idle timeout power");
    bool show_fast = qs_matches_query(q, "Fast Startup",
                                      "Hybrid kernel shutdown for faster cold boots",
                                      "hiberboot fast startup boot shutdown dual boot");
    bool show_hiber = qs_matches_query(q, "Hibernation",
                                       "Save RAM to hiberfil.sys for zero-power resume",
                                       "hibernate hiberfil disk space powercfg");

    if (!show_plan && !show_awake && !show_screen_to &&
        !show_sleep_to && !show_fast && !show_hiber) {
        return false;
    }

    char pwr_badge[40] = { 0 };
    cui_tone pwr_tone = CUI_TONE_NEUTRAL;
    if (page->snap.has_battery) {
        if (page->snap.battery_percent >= 0) {
            snprintf(pwr_badge, sizeof pwr_badge, "%s · %d%%",
                     page->snap.on_ac_power ? "Charging" : "Battery",
                     page->snap.battery_percent);
        } else {
            snprintf(pwr_badge, sizeof pwr_badge, "%s",
                     page->snap.on_ac_power ? "Plugged In" : "Battery");
        }
        pwr_tone = page->snap.on_ac_power ? CUI_TONE_SUCCESS : CUI_TONE_INFO;
    } else if (page->status.loaded) {
        snprintf(pwr_badge, sizeof pwr_badge, "AC Power");
    }

    cui_card(ui, .id = "qs-card-power", .width = CUI_FILL, .pad_x = 14, .pad_y = 14,
             .gap = 10, .radius = 10,
             .border_color = page->snap.keep_awake ? CUI_COLOR_ACCENT : CUI_TRANSPARENT) {
        draw_card_header(ui, CUI_ICON_BATTERY, "Power & Sleep",
                         "Power plans, Keep Awake lock, idle timeouts, and startup modes.",
                         pwr_badge, pwr_tone);

        if (show_plan) {
            cui_row(ui, .width = CUI_FILL, .gap = 10, .align = CUI_ALIGN_CENTER, .wrap = true) {
                cui_text(ui, "Power Plan", .font = CUI_FONT_MEDIUM, .size = 12.5f, .width = CUI_PX(128));
                if (page->snap.power_plan_count > 0) {
                    const char *plan_names[QS_MAX_POWER_PLANS];
                    for (size_t i = 0; i < page->snap.power_plan_count; ++i) {
                        plan_names[i] = page->snap.power_plans[i].name;
                    }
                    int cur = page->snap.active_power_plan_idx;
                    if (cui_select(ui, "qs-power-plan", plan_names,
                                   (int)page->snap.power_plan_count, &cur, .width = CUI_FILL)) {
                        if (cur >= 0 && (size_t)cur < page->snap.power_plan_count) {
                            page->snap.active_power_plan_idx = cur;
                            if (page->service) {
                                qs_service_set_power_plan(page->service,
                                                          page->snap.power_plans[cur].guid,
                                                          page->snap.power_plans[cur].name);
                            }
                        }
                    }
                } else {
                    cui_text(ui, page->status.loaded ? "No power plans enumerated" : "Loading…",
                             .size = 12, .color = CUI_COLOR_TEXT_MUTED);
                }
            }
        }

        if (show_awake) {
            if (show_plan) cui_separator(ui);
            if (cui_switch(ui, "Keep Awake (Prevent Sleep)", &page->snap.keep_awake,
                           .description = "Prevents Windows from sleeping while WinKit remains open")) {
                if (page->service) {
                    qs_service_set_keep_awake(page->service, page->snap.keep_awake,
                                              page->snap.keep_display_awake);
                }
            }
            if (page->snap.keep_awake) {
                cui_box(ui, .width = CUI_FILL, .pad_left = 20) {
                    if (cui_checkbox(ui, "Also keep display turned on",
                                     &page->snap.keep_display_awake)) {
                        if (page->service) {
                            qs_service_set_keep_awake(page->service, true,
                                                      page->snap.keep_display_awake);
                        }
                    }
                }
            }
        }

        if (show_screen_to || show_sleep_to) {
            if (show_plan || show_awake) cui_separator(ui);
            bool on_batt = page->snap.has_battery && (page->power_source_tab == 1);
            if (page->snap.has_battery) {
                static const char *const k_src_labels[] = { "Plugged In", "On Battery" };
                static const char *const k_src_icons[] = { CUI_ICON_ZAP, CUI_ICON_BATTERY };
                cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                    cui_text(ui, "Timeouts For", .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
                    cui_spacer(ui);
                    cui_segmented(ui, "qs-pwr-src", k_src_labels, 2, &page->power_source_tab,
                                  .icons = k_src_icons, .size = CUI_SIZE_SM);
                }
                on_batt = (page->power_source_tab == 1);
            }

            if (show_screen_to) {
                uint32_t cur = on_batt ? page->snap.screen_timeout_dc_sec
                                       : page->snap.screen_timeout_ac_sec;
                uint32_t next = cur;
                if (draw_timeout_select(ui, "qs-screen-timeout", "Screen Off After",
                                        qs_screen_timeout_presets(),
                                        qs_screen_timeout_preset_count(),
                                        cur, &next, !page->snap.screen_timeout_supported)) {
                    if (on_batt) page->snap.screen_timeout_dc_sec = next;
                    else page->snap.screen_timeout_ac_sec = next;
                    if (page->service) qs_service_set_screen_timeout(page->service, on_batt, next);
                }
            }

            if (show_sleep_to) {
                uint32_t cur = on_batt ? page->snap.sleep_timeout_dc_sec
                                       : page->snap.sleep_timeout_ac_sec;
                uint32_t next = cur;
                if (draw_timeout_select(ui, "qs-sleep-timeout", "Sleep After",
                                        qs_sleep_timeout_presets(),
                                        qs_sleep_timeout_preset_count(),
                                        cur, &next, !page->snap.sleep_timeout_supported)) {
                    if (on_batt) page->snap.sleep_timeout_dc_sec = next;
                    else page->snap.sleep_timeout_ac_sec = next;
                    if (page->service) qs_service_set_sleep_timeout(page->service, on_batt, next);
                }
            }
        }

        if (show_fast || show_hiber) {
            if (show_plan || show_awake || show_screen_to || show_sleep_to) cui_separator(ui);
            if (show_fast) {
                if (draw_admin_switch_row(ui, "Fast Startup",
                                          "Hybrid boot mode (turn off for clean restarts or dual-boot)",
                                          &page->snap.fast_startup_enabled,
                                          page->status.is_admin, false)) {
                    if (page->service) {
                        qs_service_set_fast_startup(page->service, page->snap.fast_startup_enabled);
                    }
                }
            }
            if (show_hiber) {
                char hdesc[128] = "Enable hibernation support (hiberfil.sys)";
                if (page->snap.hiberfile_bytes > 0) {
                    char sz[32];
                    winkit_format_bytes(page->snap.hiberfile_bytes, WINKIT_BYTES_DEFAULT, sz, sizeof sz);
                    snprintf(hdesc, sizeof hdesc, "Uses %s on system drive (hiberfil.sys)", sz);
                } else if (!page->snap.hibernation_supported && page->status.loaded) {
                    snprintf(hdesc, sizeof hdesc, "Not supported by this PC's firmware or power mode");
                }
                if (draw_admin_switch_row(ui, "Hibernation", hdesc,
                                          &page->snap.hibernation_enabled,
                                          page->status.is_admin,
                                          !page->snap.hibernation_supported && !page->snap.hibernation_enabled)) {
                    if (page->service) {
                        qs_service_set_hibernation(page->service, page->snap.hibernation_enabled);
                    }
                }
            }
        }
    }
    return true;
}

static bool draw_explorer_card(quicksettings_page_state *page, cui_ctx *ui) {
    if (!category_visible(page, QS_CAT_EXPLORER)) return false;
    const char *q = page->filter;

    bool show_align = qs_matches_query(q, "Taskbar Alignment", "Left or Center icons (Win11)",
                                       "taskbar left center start button win11");
    bool show_search = qs_matches_query(q, "Taskbar Search", "Hidden, Icon, or Search Box",
                                        "taskbar search bar hide icon box");
    bool show_autohide = qs_matches_query(q, "Auto-Hide Taskbar",
                                          "Automatically hide the taskbar until you hover near the edge",
                                          "taskbar autohide hide fullscreen");
    bool show_sec = qs_matches_query(q, "Show Seconds in Taskbar Clock",
                                     "Display live seconds on the Windows 11 system tray clock",
                                     "clock time seconds tray taskbar");
    bool show_end = qs_matches_query(q, "Taskbar Right-Click \"End Task\"",
                                     "Add an instant End Task option to Windows 11 taskbar app menus",
                                     "kill process end task taskbar developer");
    bool show_ext = qs_matches_query(q, "Show File Name Extensions",
                                     "Display file extensions (.exe, .txt, .json) in File Explorer",
                                     "explorer extensions hidefileext files");
    bool show_hid = qs_matches_query(q, "Show Hidden Files & Folders",
                                     "Reveal hidden files and directories like AppData",
                                     "explorer hidden appdata files folders");
    bool show_prot = qs_matches_query(q, "Show Protected System Files",
                                      "Reveal hidden OS system files (super-hidden)",
                                      "explorer system files superhidden desktop.ini");
    bool show_desk = qs_matches_query(q, "Show Desktop Icons",
                                      "Quickly hide or restore desktop icons before screen sharing",
                                      "desktop icons hide clean screen share presentation");
    bool show_comp = qs_matches_query(q, "File Explorer Compact View",
                                      "Reduce row spacing in Windows 11 File Explorer lists",
                                      "explorer compact dense spacing win11");

    bool any_tb = show_align || show_search || show_autohide || show_sec || show_end;
    bool any_exp = show_ext || show_hid || show_prot || show_desk || show_comp;
    if (!any_tb && !any_exp) return false;

    static const char *const k_align_labels[] = { "Left", "Center" };
    static const char *const k_search_labels[] = { "Hidden", "Icon", "Box" };

    cui_card(ui, .id = "qs-card-explorer", .width = CUI_FILL, .pad_x = 14, .pad_y = 14,
             .gap = 10, .radius = 10) {
        draw_card_header(ui, CUI_ICON_FOLDER, "Taskbar & File Explorer",
                         "Everyday taskbar layout and File Explorer visibility switches.",
                         NULL, CUI_TONE_NEUTRAL);

        if (show_align) {
            cui_row(ui, .width = CUI_FILL, .gap = 10, .align = CUI_ALIGN_CENTER, .wrap = true) {
                cui_text(ui, "Taskbar Alignment", .font = CUI_FONT_MEDIUM, .size = 12.5f,
                         .width = CUI_FILL);
                int idx = page->snap.taskbar_center ? 1 : 0;
                if (cui_segmented(ui, "qs-tb-align", k_align_labels, 2, &idx, .size = CUI_SIZE_SM)) {
                    page->snap.taskbar_center = (idx == 1);
                    if (page->service) {
                        qs_service_set_taskbar_center(page->service, page->snap.taskbar_center);
                    }
                }
            }
        }

        if (show_search) {
            cui_row(ui, .width = CUI_FILL, .gap = 10, .align = CUI_ALIGN_CENTER, .wrap = true) {
                cui_text(ui, "Taskbar Search", .font = CUI_FONT_MEDIUM, .size = 12.5f,
                         .width = CUI_FILL);
                int mode = page->snap.taskbar_search_mode;
                if (mode < 0 || mode > 2) mode = QS_SEARCH_BOX;
                if (cui_segmented(ui, "qs-tb-search", k_search_labels, 3, &mode, .size = CUI_SIZE_SM)) {
                    page->snap.taskbar_search_mode = mode;
                    if (page->service) qs_service_set_taskbar_search(page->service, mode);
                }
            }
        }

        if (show_autohide) {
            if (cui_switch(ui, "Auto-Hide Taskbar", &page->snap.taskbar_autohide,
                           .description = "Hide the taskbar automatically until hovered")) {
                if (page->service) {
                    qs_service_set_taskbar_autohide(page->service, page->snap.taskbar_autohide);
                }
            }
        }
        if (show_sec) {
            if (cui_switch(ui, "Show Seconds in Taskbar Clock", &page->snap.taskbar_show_seconds,
                           .description = "Display live seconds in the Windows 11 system clock")) {
                if (page->service) {
                    qs_service_set_taskbar_seconds(page->service, page->snap.taskbar_show_seconds);
                }
            }
        }
        if (show_end) {
            if (cui_switch(ui, "Taskbar Right-Click \"End Task\"", &page->snap.taskbar_end_task,
                           .description = "Add End Task when right-clicking running taskbar apps (Win11)")) {
                if (page->service) {
                    qs_service_set_taskbar_end_task(page->service, page->snap.taskbar_end_task);
                }
            }
        }

        if (any_tb && any_exp) cui_separator(ui);

        if (show_ext) {
            if (cui_switch(ui, "Show File Name Extensions", &page->snap.show_file_extensions,
                           .description = "Always show extensions like .exe, .txt, and .json")) {
                if (page->service) {
                    qs_service_set_show_file_ext(page->service, page->snap.show_file_extensions);
                }
            }
        }
        if (show_hid) {
            if (cui_switch(ui, "Show Hidden Files & Folders", &page->snap.show_hidden_files,
                           .description = "Reveal hidden folders such as AppData and .git")) {
                if (page->service) {
                    qs_service_set_show_hidden(page->service, page->snap.show_hidden_files);
                }
            }
        }
        if (show_prot) {
            if (cui_switch(ui, "Show Protected System Files", &page->snap.show_protected_files,
                           .description = "Reveal hidden Windows OS files (desktop.ini, etc.)")) {
                if (page->service) {
                    qs_service_set_show_protected(page->service, page->snap.show_protected_files);
                }
            }
        }
        if (show_desk) {
            if (cui_switch(ui, "Show Desktop Icons", &page->snap.show_desktop_icons,
                           .description = "Toggle desktop shortcuts on or off for clean screen sharing")) {
                if (page->service) {
                    qs_service_set_show_desktop_icons(page->service, page->snap.show_desktop_icons);
                }
            }
        }
        if (show_comp) {
            if (cui_switch(ui, "File Explorer Compact View", &page->snap.explorer_compact_mode,
                           .description = "Tighten row padding in Windows 11 File Explorer")) {
                if (page->service) {
                    qs_service_set_explorer_compact(page->service, page->snap.explorer_compact_mode);
                }
            }
        }
    }
    return true;
}

static bool draw_input_card(quicksettings_page_state *page, cui_ctx *ui) {
    if (!category_visible(page, QS_CAT_INPUT)) return false;
    const char *q = page->filter;

    bool show_speed = qs_matches_query(q, "Mouse Pointer Speed", "Cursor sensitivity 1 to 20",
                                       "mouse cursor pointer speed dpi sensitivity");
    bool show_accel = qs_matches_query(q, "Mouse Acceleration", "Enhance pointer precision",
                                       "mouse acceleration gaming 1:1 pointer precision");
    bool show_scroll = qs_matches_query(q, "Scroll Wheel Lines", "Lines scrolled per notch",
                                        "mouse wheel scroll lines speed");
    bool show_swap = qs_matches_query(q, "Left-Handed Mouse", "Swap primary left and right mouse buttons",
                                      "mouse swap button left handed");
    bool show_snap = qs_matches_query(q, "Window Snapping", "Snap windows when dragged to screen edges",
                                      "aero snap window arrange tiling");
    bool show_clip = qs_matches_query(q, "Clipboard History (Win+V)",
                                      "Save multiple clipboard items and paste history",
                                      "clipboard history copy paste win+v");
    bool show_prtsc = qs_matches_query(q, "Print Screen Opens Snipping Tool",
                                       "Press PrtSc key to launch screen snipping",
                                       "screenshot prtsc print screen snipping tool");
    bool show_numlock = qs_matches_query(q, "Num Lock on Startup",
                                         "Enable keyboard Num Lock automatically at sign-in",
                                         "numlock numpad keyboard boot startup");

    bool any_mouse = show_speed || show_accel || show_scroll || show_swap;
    bool any_prod = show_snap || show_clip || show_prtsc || show_numlock;
    if (!any_mouse && !any_prod) return false;

    cui_card(ui, .id = "qs-card-input", .width = CUI_FILL, .pad_x = 14, .pad_y = 14,
             .gap = 10, .radius = 10) {
        draw_card_header(ui, CUI_ICON_KEYBOARD, "Input & Productivity",
                         "Live mouse feel, keyboard behavior, window snapping, and clipboard.",
                         NULL, CUI_TONE_NEUTRAL);

        if (show_speed) {
            cui_column(ui, .width = CUI_FILL, .gap = 4) {
                cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                    cui_text(ui, "Mouse Pointer Speed", .font = CUI_FONT_MEDIUM, .size = 12.5f);
                    cui_spacer(ui);
                    char sbuf[16];
                    snprintf(sbuf, sizeof sbuf, "%d / 20", page->snap.mouse_speed);
                    cui_text(ui, sbuf, .font = CUI_FONT_MEDIUM, .size = 12,
                             .tabular = true, .color = CUI_COLOR_TEXT_SECONDARY);
                }
                float spd = (float)page->snap.mouse_speed;
                if (cui_slider(ui, "##qs-mouse-speed", &spd, 1.0f, 20.0f,
                               .step = 1.0f, .show_value = false,
                               .width = CUI_FILL)) {
                    int ispd = qs_clamp_mouse_speed((int)lroundf(spd));
                    if (ispd != page->snap.mouse_speed) {
                        page->snap.mouse_speed = ispd;
                        if (page->service) qs_service_set_mouse_speed(page->service, ispd);
                    }
                }
            }
        }

        if (show_scroll) {
            cui_column(ui, .width = CUI_FILL, .gap = 4) {
                cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                    cui_text(ui, "Mouse Wheel Scroll Lines", .font = CUI_FONT_MEDIUM, .size = 12.5f);
                    cui_spacer(ui);
                    char lbuf[20];
                    snprintf(lbuf, sizeof lbuf, "%d %s", page->snap.scroll_lines,
                             page->snap.scroll_lines == 1 ? "line" : "lines");
                    cui_text(ui, lbuf, .font = CUI_FONT_MEDIUM, .size = 12,
                             .tabular = true, .color = CUI_COLOR_TEXT_SECONDARY);
                }
                float lines = (float)page->snap.scroll_lines;
                if (cui_slider(ui, "##qs-scroll-lines", &lines, 1.0f, 12.0f,
                               .step = 1.0f, .show_value = false,
                               .width = CUI_FILL)) {
                    int il = qs_clamp_scroll_lines((int)lroundf(lines));
                    if (il != page->snap.scroll_lines) {
                        page->snap.scroll_lines = il;
                        if (page->service) qs_service_set_scroll_lines(page->service, il);
                    }
                }
            }
        }

        if (show_accel) {
            if (cui_switch(ui, "Mouse Acceleration (Enhance Pointer Precision)",
                           &page->snap.mouse_acceleration,
                           .description = "Applies immediately — disable for consistent 1:1 gaming aim")) {
                if (page->service) {
                    qs_service_set_mouse_accel(page->service, page->snap.mouse_acceleration);
                }
            }
        }
        if (show_swap) {
            if (cui_switch(ui, "Left-Handed Mouse (Swap Primary Button)",
                           &page->snap.mouse_swap_buttons,
                           .description = "Use right mouse button as primary click")) {
                if (page->service) {
                    qs_service_set_mouse_swap(page->service, page->snap.mouse_swap_buttons);
                }
            }
        }

        if (any_mouse && any_prod) cui_separator(ui);

        if (show_snap) {
            if (cui_switch(ui, "Window Snapping", &page->snap.window_snapping,
                           .description = "Automatically resize windows when dragged to screen edges")) {
                if (page->service) {
                    qs_service_set_window_snapping(page->service, page->snap.window_snapping);
                }
            }
        }
        if (show_clip) {
            if (cui_switch(ui, "Clipboard History (Win+V)", &page->snap.clipboard_history,
                           .description = "Keep a history of copied text and images")) {
                if (page->service) {
                    qs_service_set_clipboard_history(page->service, page->snap.clipboard_history);
                }
            }
        }
        if (show_prtsc) {
            if (cui_switch(ui, "Print Screen Opens Snipping Tool", &page->snap.prtsc_snipping_tool,
                           .description = "Map the PrtSc key directly to Windows Screen Snipping")) {
                if (page->service) {
                    qs_service_set_prtsc_snip(page->service, page->snap.prtsc_snipping_tool);
                }
            }
        }
        if (show_numlock) {
            if (cui_switch(ui, "Num Lock on Startup", &page->snap.numlock_on_startup,
                           .description = "Turn Num Lock on automatically when signing in")) {
                if (page->service) {
                    qs_service_set_numlock_startup(page->service, page->snap.numlock_on_startup);
                }
            }
        }
    }
    return true;
}

static bool draw_security_card(quicksettings_page_state *page, cui_ctx *ui) {
    if (!category_visible(page, QS_CAT_SECURITY)) return false;
    const char *q = page->filter;

    bool show_av = qs_matches_query(
        q, "Antivirus (Microsoft Defender)",
        "Enable or disable Microsoft Defender real-time antivirus protection",
        "antivirus defender virus malware security real-time realtime protection tamper");
    bool show_rdp = qs_matches_query(
        q, "Remote Desktop (RDP)",
        "Enable or disable incoming Remote Desktop connections, port, TermService, and Firewall rules",
        "rdp remote desktop mstsc terminal server nla firewall port 3389");
    if (!show_av && !show_rdp) return false;

    cui_card(ui, .id = "qs-card-security", .width = CUI_FILL, .pad_x = 14, .pad_y = 14,
             .gap = 10, .radius = 10) {
        draw_card_header(ui, CUI_ICON_SHIELD, "Security & Remote Access",
                         "Microsoft Defender real-time antivirus and Windows Remote Desktop (RDP).",
                         NULL, CUI_TONE_NEUTRAL);

        if (show_av) {
            bool third_party_only = page->snap.antivirus_third_party &&
                                    !page->snap.antivirus_service_enabled;
            const char *av_badge = NULL;
            cui_tone av_tone = CUI_TONE_NEUTRAL;
            char av_desc[192] = "Checking Microsoft Defender Antivirus status…";

            if (page->status.loaded) {
                if (third_party_only) {
                    av_badge = "3rd-Party AV";
                    av_tone = CUI_TONE_INFO;
                    snprintf(av_desc, sizeof av_desc,
                             "Managed by %s (Microsoft Defender is inactive)",
                             page->snap.antivirus_product[0]
                                 ? page->snap.antivirus_product
                                 : "third-party antivirus");
                } else if (!page->snap.antivirus_available) {
                    av_badge = "Unavailable";
                    av_tone = CUI_TONE_NEUTRAL;
                    snprintf(av_desc, sizeof av_desc,
                             "Microsoft Defender Antivirus was not detected on this system");
                } else if (page->snap.antivirus_tamper_protected) {
                    av_badge = page->snap.antivirus_enabled ? "Tamper Lock" : "Locked";
                    av_tone = CUI_TONE_WARNING;
                    snprintf(av_desc, sizeof av_desc,
                             "Tamper Protection is on — disable it in Windows Security to toggle Defender here");
                } else if (page->snap.antivirus_enabled) {
                    av_badge = "Protected";
                    av_tone = CUI_TONE_SUCCESS;
                    snprintf(av_desc, sizeof av_desc,
                             "Real-time antivirus protection is actively scanning files and downloads");
                } else if (page->snap.antivirus_policy_disabled) {
                    av_badge = "Disabled";
                    av_tone = CUI_TONE_DANGER;
                    snprintf(av_desc, sizeof av_desc,
                             "Disabled by local Windows policy — turning on clears the override and re-enables Defender");
                } else {
                    av_badge = "Disabled";
                    av_tone = CUI_TONE_DANGER;
                    snprintf(av_desc, sizeof av_desc,
                             "Real-time antivirus protection is turned off");
                }
            }

            bool av_extra_disabled = !page->snap.antivirus_available ||
                                     page->snap.antivirus_tamper_protected ||
                                     third_party_only;
            if (draw_status_admin_switch_row(ui, "Antivirus (Microsoft Defender)", av_desc,
                                             &page->snap.antivirus_enabled,
                                             page->status.is_admin, av_extra_disabled,
                                             av_badge, av_tone)) {
                if (page->service) {
                    qs_service_set_antivirus(page->service, page->snap.antivirus_enabled);
                }
            }
        }

        if (show_av && show_rdp) cui_separator(ui);

        if (show_rdp) {
            const char *rdp_badge = NULL;
            cui_tone rdp_tone = CUI_TONE_NEUTRAL;
            char rdp_desc[192] = "Allow incoming Remote Desktop connections, start TermService, and toggle Firewall rules";

            if (page->status.loaded) {
                rdp_badge = page->snap.rdp_enabled ? "Enabled" : "Disabled";
                rdp_tone = page->snap.rdp_enabled ? CUI_TONE_SUCCESS : CUI_TONE_NEUTRAL;
                if (page->snap.rdp_enabled) {
                    if (page->snap.rdp_home_edition) {
                        snprintf(rdp_desc, sizeof rdp_desc,
                                 "Registry & Firewall enabled (Windows Home has no native RDP host)");
                    } else {
                        snprintf(rdp_desc, sizeof rdp_desc,
                                 "Accepting connections · Port %u · Service %s",
                                 (unsigned)(page->snap.rdp_port ? page->snap.rdp_port : 3389u),
                                 page->snap.rdp_service_running ? "Running" : "Stopped");
                    }
                } else if (page->snap.rdp_home_edition) {
                    snprintf(rdp_desc, sizeof rdp_desc,
                             "Windows Home edition does not include native Remote Desktop host support");
                }
            }

            if (draw_status_admin_switch_row(ui, "Remote Desktop (RDP)", rdp_desc,
                                             &page->snap.rdp_enabled,
                                             page->status.is_admin, false,
                                             rdp_badge, rdp_tone)) {
                if (page->service) {
                    qs_service_set_rdp(page->service, page->snap.rdp_enabled);
                }
            }
            {
                uint32_t cur_port = (page->snap.rdp_port >= (uint32_t)QS_RDP_MIN_PORT &&
                                     page->snap.rdp_port <= (uint32_t)QS_RDP_MAX_PORT)
                    ? page->snap.rdp_port
                    : (uint32_t)QS_RDP_DEFAULT_PORT;
                if (!page->rdp_port_initialized || cur_port != page->rdp_port_synced) {
                    page->rdp_port_synced = cur_port;
                    page->rdp_port_initialized = true;
                    snprintf(page->rdp_port_buf, sizeof page->rdp_port_buf, "%u", (unsigned)cur_port);
                }

                uint32_t parsed_port = 0;
                bool port_valid = qs_parse_rdp_port(page->rdp_port_buf, &parsed_port);
                bool port_dirty = port_valid && (parsed_port != cur_port);

                cui_column(ui, .width = CUI_FILL, .pad_left = 20, .gap = 8) {
                    if (page->snap.rdp_enabled) {
                        if (cui_checkbox(ui, "Require Network Level Authentication (NLA)",
                                         &page->snap.rdp_nla_enabled,
                                         .disabled = !page->status.is_admin)) {
                            if (page->service) {
                                qs_service_set_rdp_nla(page->service, page->snap.rdp_nla_enabled);
                            }
                        }
                    }

                    cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
                        cui_text(ui, "Port", .font = CUI_FONT_MEDIUM, .size = 12,
                                 .color = CUI_COLOR_TEXT_SECONDARY);
                        int port_ev = cui_input(ui, "qs-rdp-port",
                                                page->rdp_port_buf, sizeof page->rdp_port_buf,
                                                .placeholder = "3389",
                                                .size = CUI_SIZE_SM,
                                                .width = CUI_PX(86),
                                                .disabled = !page->status.is_admin);
                        bool trigger_apply = ((port_ev & CUI_SUBMITTED) != 0) &&
                                             page->status.is_admin && port_valid && port_dirty;

                        if (cui_button(ui, "Apply###qs-rdp-port-apply",
                                       .variant = port_dirty ? CUI_BUTTON_PRIMARY : CUI_BUTTON_SECONDARY,
                                       .size = CUI_SIZE_SM,
                                       .disabled = !page->status.is_admin || !port_valid || !port_dirty,
                                       .tooltip = "Save RDP port, update Windows Firewall, and restart TermService")) {
                            trigger_apply = true;
                        }
                        if (trigger_apply) {
                            page->snap.rdp_port = parsed_port;
                            page->rdp_port_synced = parsed_port;
                            snprintf(page->rdp_port_buf, sizeof page->rdp_port_buf,
                                     "%u", (unsigned)parsed_port);
                            if (page->service) {
                                qs_service_set_rdp_port(page->service, parsed_port);
                            }
                        }

                        if (cur_port != (uint32_t)QS_RDP_DEFAULT_PORT) {
                            if (cui_button(ui, "Reset 3389###qs-rdp-port-reset",
                                           .variant = CUI_BUTTON_GHOST,
                                           .size = CUI_SIZE_SM,
                                           .disabled = !page->status.is_admin,
                                           .tooltip = "Restore default Remote Desktop port (3389)")) {
                                page->snap.rdp_port = (uint32_t)QS_RDP_DEFAULT_PORT;
                                page->rdp_port_synced = (uint32_t)QS_RDP_DEFAULT_PORT;
                                snprintf(page->rdp_port_buf, sizeof page->rdp_port_buf,
                                         "%u", (unsigned)QS_RDP_DEFAULT_PORT);
                                if (page->service) {
                                    qs_service_set_rdp_port(page->service, (uint32_t)QS_RDP_DEFAULT_PORT);
                                }
                            }
                        }

                        if (!port_valid && page->rdp_port_buf[0]) {
                            cui_text(ui, "1–65535", .size = 11.5f, .color = CUI_COLOR_DANGER);
                        } else if (cur_port != (uint32_t)QS_RDP_DEFAULT_PORT) {
                            cui_text(ui, "Custom · Firewall synced", .size = 11.5f,
                                     .color = CUI_COLOR_TEXT_MUTED);
                        } else {
                            cui_text(ui, "Default 3389", .size = 11.5f,
                                     .color = CUI_COLOR_TEXT_MUTED);
                        }
                    }
                }
            }
        }

        cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
            if (show_av) {
                if (cui_button(ui, "Windows Security", .icon = CUI_ICON_EXTERNAL_LINK,
                               .variant = page->snap.antivirus_tamper_protected
                                              ? CUI_BUTTON_SECONDARY : CUI_BUTTON_GHOST,
                               .size = CUI_SIZE_SM,
                               .tooltip = "Open Virus & threat protection settings (Tamper Protection)")) {
                    if (page->service &&
                        !qs_service_open_shortcut(page->service, "Windows Security",
                                                  "windowsdefender://threatsettings")) {
                        cui_request_redraw(ui);
                    }
                }
            }
            if (show_rdp) {
                if (cui_button(ui, "Remote Desktop Settings", .icon = CUI_ICON_EXTERNAL_LINK,
                               .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                               .tooltip = "Open Windows Remote Desktop settings")) {
                    if (page->service &&
                        !qs_service_open_shortcut(page->service, "Remote Desktop",
                                                  "ms-settings:remotedesktop")) {
                        cui_request_redraw(ui);
                    }
                }
            }
        }
    }
    return true;
}

static bool draw_system_card(quicksettings_page_state *page, cui_ctx *ui) {
    if (!category_visible(page, QS_CAT_SYSTEM)) return false;
    const char *q = page->filter;

    bool show_notifs = qs_matches_query(q, "System Notifications",
                                        "Allow Windows app and system toast banners",
                                        "notifications toast banners popups quiet do not disturb");
    bool show_lock_n = qs_matches_query(q, "Lock Screen Notifications",
                                        "Show notification banners on the lock screen",
                                        "lock screen notifications privacy");
    bool show_game = qs_matches_query(q, "Windows Game Mode",
                                      "Prioritize active games and defer background updates",
                                      "gaming fps game mode");
    bool show_sense = qs_matches_query(q, "Storage Sense",
                                       "Automatically free up temporary files and old Recycle Bin items",
                                       "storage sense cleanup temp disk space");
    bool show_dev = qs_matches_query(q, "Developer Mode",
                                     "Allow unprivileged symlinks, sideloading, and Windows dev tools",
                                     "developer mode symlink git sideload dev");
    bool show_long = qs_matches_query(q, "Win32 Long File Paths",
                                      "Remove the legacy 260-character MAX_PATH limit",
                                      "long paths max_path git build filesystem");

    bool any_user = show_notifs || show_lock_n || show_game || show_sense;
    bool any_admin = show_dev || show_long;
    if (!any_user && !any_admin) return false;

    cui_card(ui, .id = "qs-card-system", .width = CUI_FILL, .pad_x = 14, .pad_y = 14,
             .gap = 10, .radius = 10) {
        draw_card_header(ui, CUI_ICON_SLIDERS_HORIZONTAL, "System & Privacy",
                         "Notifications, Gaming, Storage Sense, Developer Mode, and Win32 Long Paths.",
                         NULL, CUI_TONE_NEUTRAL);

        if (show_notifs) {
            if (cui_switch(ui, "System Notifications", &page->snap.notifications_enabled,
                           .description = "Show Windows toast notification banners from apps and system")) {
                if (page->service) {
                    qs_service_set_notifications(page->service, page->snap.notifications_enabled);
                }
            }
        }
        if (show_lock_n) {
            if (cui_switch(ui, "Lock Screen Notifications", &page->snap.lockscreen_notifications,
                           .description = "Display notification previews while the PC is locked")) {
                if (page->service) {
                    qs_service_set_lockscreen_notifs(page->service,
                                                     page->snap.lockscreen_notifications);
                }
            }
        }
        if (show_game) {
            if (cui_switch(ui, "Windows Game Mode", &page->snap.game_mode_enabled,
                           .description = "Optimize system scheduling while playing games")) {
                if (page->service) {
                    qs_service_set_game_mode(page->service, page->snap.game_mode_enabled);
                }
            }
        }
        if (show_sense) {
            if (cui_switch(ui, "Storage Sense", &page->snap.storage_sense_enabled,
                           .description = "Automatically clean temporary files when space runs low")) {
                if (page->service) {
                    qs_service_set_storage_sense(page->service, page->snap.storage_sense_enabled);
                }
            }
        }

        if (any_user && any_admin) cui_separator(ui);

        if (show_dev) {
            if (draw_admin_switch_row(ui, "Developer Mode",
                                      "Enable unprivileged symlinks, WSL/dev tooling, and sideloading",
                                      &page->snap.developer_mode_enabled,
                                      page->status.is_admin, false)) {
                if (page->service) {
                    qs_service_set_dev_mode(page->service, page->snap.developer_mode_enabled);
                }
            }
        }
        if (show_long) {
            if (draw_admin_switch_row(ui, "Win32 Long File Paths (>260 chars)",
                                      "Lift the legacy 260-character path limit for modern apps and Git",
                                      &page->snap.long_paths_enabled,
                                      page->status.is_admin, false)) {
                if (page->service) {
                    qs_service_set_long_paths(page->service, page->snap.long_paths_enabled);
                }
            }
        }
    }
    return true;
}

static bool draw_shortcuts_card(quicksettings_page_state *page, cui_ctx *ui) {
    if (!category_visible(page, QS_CAT_SHORTCUTS)) return false;
    const char *q = page->filter;

    size_t total = qs_shortcut_count();
    size_t win_count = 0;
    size_t cpl_count = 0;
    for (size_t i = 0; i < total; ++i) {
        const qs_shortcut_def *sc = qs_shortcut_get(i);
        if (!sc || !qs_matches_query(q, sc->label, sc->group, sc->keywords)) continue;
        if (strcmp(sc->group, "Windows Settings") == 0) win_count++;
        else cpl_count++;
    }
    if (win_count == 0 && cpl_count == 0) return false;

    cui_card(ui, .id = "qs-card-shortcuts", .width = CUI_FILL, .pad_x = 14, .pad_y = 14,
             .gap = 10, .radius = 10) {
        draw_card_header(ui, CUI_ICON_EXTERNAL_LINK, "Windows Settings & Classic Panels",
                         "Jump straight to built-in Windows Settings pages and classic administrative tools.",
                         NULL, CUI_TONE_NEUTRAL);

        if (win_count > 0) {
            cui_text(ui, "Windows Settings", .font = CUI_FONT_MEDIUM, .size = 11.5f,
                     .color = CUI_COLOR_TEXT_MUTED);
            cui_row(ui, .width = CUI_FILL, .gap = 6, .wrap = true) {
                for (size_t i = 0; i < total; ++i) {
                    const qs_shortcut_def *sc = qs_shortcut_get(i);
                    if (!sc || strcmp(sc->group, "Windows Settings") != 0) continue;
                    if (!qs_matches_query(q, sc->label, sc->group, sc->keywords)) continue;
                    cui_push_id(ui, sc->id);
                    if (cui_button(ui, sc->label, .icon = sc->icon,
                                   .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                                   .tooltip = sc->target)) {
                        if (page->service &&
                            !qs_service_open_shortcut(page->service, sc->label, sc->target)) {
                            cui_request_redraw(ui);
                        }
                    }
                    cui_pop_id(ui);
                }
            }
        }

        if (win_count > 0 && cpl_count > 0) cui_separator(ui);

        if (cpl_count > 0) {
            cui_text(ui, "Classic Control Panels & Admin Tools", .font = CUI_FONT_MEDIUM,
                     .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED);
            cui_row(ui, .width = CUI_FILL, .gap = 6, .wrap = true) {
                for (size_t i = 0; i < total; ++i) {
                    const qs_shortcut_def *sc = qs_shortcut_get(i);
                    if (!sc || strcmp(sc->group, "Windows Settings") == 0) continue;
                    if (!qs_matches_query(q, sc->label, sc->group, sc->keywords)) continue;
                    cui_push_id(ui, sc->id);
                    if (cui_button(ui, sc->label, .icon = sc->icon,
                                   .variant = CUI_BUTTON_OUTLINE, .size = CUI_SIZE_SM,
                                   .tooltip = sc->target)) {
                        if (page->service &&
                            !qs_service_open_shortcut(page->service, sc->label, sc->target)) {
                            cui_request_redraw(ui);
                        }
                    }
                    cui_pop_id(ui);
                }
            }
        }
    }
    return true;
}

/* ---------------- Main Page Draw ---------------- */

void quicksettings_page_draw(quicksettings_page_state *page, cui_ctx *ui,
                             app_chrome *chrome, bool narrow) {
    if (!page || !ui) return;
    sync_service_state(page, ui, chrome, true);

    float pad_x = narrow ? 14.0f : 22.0f;
    cui_vec2 vp = cui_viewport_size(ui);
    bool two_col = (!narrow && vp.x >= 980.0f &&
                    page->active_category == QS_CAT_ALL && !page->filter[0]);

    /* Top sticky toolbar: search + Keep Awake toggle + Refresh + category filter pills */
    cui_column(ui, .width = CUI_FILL, .pad_x = pad_x, .pad_y = 10, .gap = 8) {
        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = narrow) {
            cui_search(ui, "qs-search", page->filter, sizeof page->filter,
                       .placeholder = "Filter quick settings, actions, or Windows shortcuts…",
                       .size = CUI_SIZE_SM, .width = CUI_FILL);
            if (page->focus_search_pending) {
                page->focus_search_pending = false;
                cui_set_focus(ui, cui_make_id(ui, "qs-search"));
            }

            if (cui_button(ui, page->snap.keep_awake ? "Awake On###qs-tb-awake"
                                                     : "Keep Awake###qs-tb-awake",
                           .icon = CUI_ICON_SUN,
                           .variant = page->snap.keep_awake ? CUI_BUTTON_PRIMARY
                                                            : CUI_BUTTON_SECONDARY,
                           .size = CUI_SIZE_SM,
                           .tooltip = "Prevent Windows from sleeping while WinKit is open")) {
                page->snap.keep_awake = !page->snap.keep_awake;
                if (page->service) {
                    qs_service_set_keep_awake(page->service, page->snap.keep_awake,
                                              page->snap.keep_display_awake);
                }
            }

            if (cui_button(ui, "Refresh", .icon = CUI_ICON_REFRESH_CW,
                           .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                           .loading = page->status.scan_busy,
                           .tooltip = "Re-read live Windows settings")) {
                if (page->service) qs_service_request_scan(page->service);
            }
        }

        /* Category filter chips */
        cui_row(ui, .width = CUI_FILL, .gap = 6, .wrap = true, .align = CUI_ALIGN_CENTER) {
            for (int c = 0; c < QS_CAT_COUNT; ++c) {
                bool sel = (page->active_category == (qs_category)c);
                cui_push_id_int(ui, c);
                if (cui_button(ui, qs_category_label((qs_category)c),
                               .icon = qs_category_icon((qs_category)c),
                               .variant = sel ? CUI_BUTTON_PRIMARY : CUI_BUTTON_GHOST,
                               .size = CUI_SIZE_SM)) {
                    page->active_category = (qs_category)c;
                }
                cui_pop_id(ui);
            }
        }
    }
    cui_separator(ui);

    /* Scrollable dashboard body */
    cui_scroll(ui, .id = "page-body", .width = CUI_FILL, .height = CUI_FILL) {
        cui_column(ui, .width = CUI_FILL, .pad_x = pad_x, .pad_y = 14, .gap = 12) {
            if (!page->status.is_admin && !page->admin_banner_dismissed) {
                cui_row(ui, .width = CUI_FILL, .pad_x = 12, .pad_y = 8, .gap = 10, .radius = 8,
                        .bg = CUI_COLOR_SURFACE_MUTED, .border = 1,
                        .border_color = CUI_COLOR_BORDER_SUBTLE,
                        .align = CUI_ALIGN_CENTER, .wrap = true) {
                    cui_icon(ui, CUI_ICON_SHIELD, 15, CUI_COLOR_INFO);
                    cui_text(ui, "Most Quick Settings apply immediately. Settings marked Admin (Antivirus, Remote Desktop, Fast Startup, Hibernation, Developer Mode, Long Paths) require elevation.",
                             .size = 12, .color = CUI_COLOR_TEXT_SECONDARY, .width = CUI_FILL);
                    if (cui_button(ui, "Restart as Administrator", .icon = CUI_ICON_SHIELD,
                                   .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                        if (chrome) app_chrome_relaunch_as_admin(chrome, ui, "quick-settings");
                    }
                    if (cui_icon_button(ui, CUI_ICON_X, .size = CUI_SIZE_SM,
                                        .tooltip = "Dismiss notice")) {
                        page->admin_banner_dismissed = true;
                    }
                }
            }

            if (page->status.scan_busy && !page->status.loaded) {
                cui_row(ui, .width = CUI_FILL, .pad_y = 24, .gap = 10,
                        .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
                    cui_spinner(ui, 18);
                    cui_text(ui, "Reading live Windows settings…",
                             .size = 13, .color = CUI_COLOR_TEXT_SECONDARY);
                }
            } else {
                bool any_shown = false;

                if (draw_quick_actions_card(page, ui)) any_shown = true;

                if (two_col) {
                    cui_row(ui, .width = CUI_FILL, .gap = 12, .align = CUI_ALIGN_STRETCH) {
                        cui_column(ui, .width = CUI_FILL, .gap = 12) {
                            if (draw_security_card(page, ui)) any_shown = true;
                            if (draw_audio_display_card(page, ui)) any_shown = true;
                            if (draw_appearance_card(page, ui)) any_shown = true;
                            if (draw_power_card(page, ui)) any_shown = true;
                        }
                        cui_column(ui, .width = CUI_FILL, .gap = 12) {
                            if (draw_explorer_card(page, ui)) any_shown = true;
                            if (draw_input_card(page, ui)) any_shown = true;
                            if (draw_system_card(page, ui)) any_shown = true;
                        }
                    }
                } else {
                    if (draw_security_card(page, ui)) any_shown = true;
                    if (draw_audio_display_card(page, ui)) any_shown = true;
                    if (draw_appearance_card(page, ui)) any_shown = true;
                    if (draw_power_card(page, ui)) any_shown = true;
                    if (draw_explorer_card(page, ui)) any_shown = true;
                    if (draw_input_card(page, ui)) any_shown = true;
                    if (draw_system_card(page, ui)) any_shown = true;
                }

                if (draw_shortcuts_card(page, ui)) any_shown = true;

                if (!any_shown) {
                    cui_column(ui, .width = CUI_FILL, .pad_y = 32, .gap = 10,
                               .align = CUI_ALIGN_CENTER) {
                        cui_icon(ui, CUI_ICON_SEARCH, 26, CUI_COLOR_TEXT_MUTED);
                        cui_text(ui, "No quick settings match your filter.",
                                 .font = CUI_FONT_MEDIUM, .size = 14);
                        cui_text(ui, "Try searching for antivirus, remote desktop, volume, dark mode, taskbar, mouse, or sleep.",
                                 .size = 12, .color = CUI_COLOR_TEXT_MUTED);
                        if (cui_button(ui, "Clear Filter", .variant = CUI_BUTTON_SECONDARY,
                                       .size = CUI_SIZE_SM)) {
                            page->filter[0] = '\0';
                            page->active_category = QS_CAT_ALL;
                        }
                    }
                }
            }
        }
    }
}
