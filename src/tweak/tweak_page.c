#include "tweak_page.h"
#include "platform.h"
#include <cui/cui_app.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TWEAK_TERM_TEXT_CAP  (192 * 1024)
#define TWEAK_TERM_LINE_CAP  4096

/* ---------------- Helpers ---------------- */

static bool is_item_pending(const tweak_page_state *page, size_t i) {
    if (!page || !page->desired_initialized || i >= page->item_count) return false;
    bool live_on = (page->live_states[i] == TWEAK_STATE_APPLIED);
    return page->desired[i] != live_on;
}

static void reset_desired_to_live(tweak_page_state *page) {
    if (!page) return;
    for (size_t i = 0; i < page->item_count; ++i) {
        page->desired[i] = (page->live_states[i] == TWEAK_STATE_APPLIED);
    }
    page->desired_initialized = true;
}

static void stage_preset(tweak_page_state *page, uint32_t preset_bit) {
    if (!page) return;
    for (size_t i = 0; i < page->item_count; ++i) {
        const tweak_def *def = tweak_catalog_get(i);
        if (!def) continue;
        if (preset_bit == 0) {
            /* Windows Defaults: stage all tweaks off (or only those currently applied/partial) */
            page->desired[i] = false;
        } else if (def->presets & preset_bit) {
            if (!def->needs_admin || page->status.is_admin) {
                page->desired[i] = true;
            }
        }
    }
    page->desired_initialized = true;
}

static void trigger_relaunch_admin(cui_ctx *ui, app_chrome *chrome) {
    bool cancelled = false;
    const char *settings_path = chrome ? chrome->cli.settings_path : NULL;
    bool sw = chrome ? chrome->cli.software_renderer : false;
    if (app_relaunch_as_admin("tweak", settings_path, sw, &cancelled)) {
        cui_app_quit(NULL);
    } else if (chrome && ui) {
        app_chrome_notify(chrome, ui,
                          cancelled ? "Administrator elevation cancelled."
                                    : "Could not restart WinKit as Administrator.",
                          cancelled ? CUI_TONE_INFO : CUI_TONE_DANGER);
    }
}

void tweak_page_trigger_export(tweak_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    if (!page || !ui) return;
    char path[1024] = { 0 };
    if (!cui_app_file_dialog(NULL, &(cui_file_dialog_opts){
            .kind = CUI_FILE_SAVE,
            .title = "Export WinKit Tweak Profile",
            .filter_name = "JSON Profile (*.json)",
            .filter = "json",
            .default_name = "winkit-tweaks.json",
        }, path, sizeof path)) {
        return;
    }

    char *json = tweak_profile_to_json(page->desired, page->item_count);
    if (!json) {
        if (chrome) app_chrome_notify(chrome, ui, "Could not format tweak profile.", CUI_TONE_DANGER);
        return;
    }
    bool ok = tweak_write_utf8_file(path, json);
    free(json);
    if (chrome) {
        app_chrome_notify(chrome, ui,
                          ok ? "Tweak profile exported." : "Could not write tweak profile file.",
                          ok ? CUI_TONE_SUCCESS : CUI_TONE_DANGER);
    }
}

static void trigger_import_profile(tweak_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    if (!page || !ui) return;
    char path[1024] = { 0 };
    if (!cui_app_file_dialog(NULL, &(cui_file_dialog_opts){
            .kind = CUI_FILE_OPEN,
            .title = "Import WinKit Tweak Profile",
            .filter_name = "JSON Profile (*.json)",
            .filter = "json",
        }, path, sizeof path)) {
        return;
    }

    char *json = tweak_read_utf8_file(path);
    if (!json) {
        if (chrome) app_chrome_notify(chrome, ui, "Could not read profile file.", CUI_TONE_DANGER);
        return;
    }

    bool staged[TWEAK_MAX_ITEMS];
    memcpy(staged, page->desired, sizeof staged);
    size_t matched = 0;
    bool ok = tweak_profile_from_json(json, staged, page->item_count, &matched);
    free(json);

    if (ok) {
        memcpy(page->desired, staged, sizeof staged);
        page->desired_initialized = true;
        if (chrome) {
            char msg[128];
            snprintf(msg, sizeof msg, "Loaded %zu tweak settings for review. Click Apply Changes to commit.",
                     matched);
            app_chrome_notify(chrome, ui, msg, CUI_TONE_INFO);
        }
    } else if (chrome) {
        app_chrome_notify(chrome, ui, "Invalid or empty tweak profile JSON.", CUI_TONE_DANGER);
    }
}

static void apply_staged_changes(tweak_page_state *page) {
    if (!page || !page->service) return;
    bool mask[TWEAK_MAX_ITEMS] = { 0 };
    size_t count = 0;
    for (size_t i = 0; i < page->item_count; ++i) {
        if (is_item_pending(page, i)) {
            mask[i] = true;
            count++;
        }
    }
    if (count == 0) return;
    bool do_rp = page->create_restore_point && page->status.is_admin && !page->restore_point_created_session;
    if (tweak_service_request_apply(page->service, mask, page->desired, page->item_count, do_rp)) {
        if (do_rp) page->restore_point_created_session = true;
        if (page->auto_open_log) page->drawer_open = true;
    }
}

/* ---------------- Service sync ---------------- */

static void sync_service_state(tweak_page_state *page, cui_ctx *ui, app_chrome *chrome,
                               bool start_if_needed) {
    if (!page || !page->service) return;

    if (start_if_needed && !page->initial_scan_started && !page->screenshot_mode) {
        page->initial_scan_started = true;
        tweak_service_request_scan(page->service);
    }

    tweak_service_get_status(page->service, &page->status);

    if (page->status.generation != page->synced_generation) {
        page->synced_generation = page->status.generation;
        page->item_count = tweak_service_copy_states(page->service, page->live_states, TWEAK_MAX_ITEMS);
        reset_desired_to_live(page);
    }

    char chunk[4096];
    for (int iter = 0; iter < 16; ++iter) {
        size_t got = tweak_service_drain_output(page->service, chunk, sizeof chunk);
        if (got == 0) break;
        if (page->term_text && page->term_lines) {
            cui_terminal_write(&page->term, chunk, (int)got);
            page->has_term_output = true;
        }
    }

    tweak_event ev;
    while (tweak_service_pop_event(page->service, &ev)) {
        if (ev.explorer_restart_needed) page->explorer_banner_dismissed = false;
        if (ev.reboot_needed) page->reboot_banner_dismissed = false;
        if (chrome && ui) {
            cui_tone tone = ev.had_errors ? CUI_TONE_WARNING : CUI_TONE_SUCCESS;
            app_chrome_notify(chrome, ui, ev.summary, tone);
        }
    }

    if (ui && tweak_service_is_busy(page->service)) {
        cui_request_wakeup(ui, 0.08f);
    }
}

/* ---------------- Lifecycle ---------------- */

void tweak_page_init(tweak_page_state *page, bool screenshot_mode, const char *backup_dir) {
    if (!page) return;
    memset(page, 0, sizeof *page);
    page->screenshot_mode = screenshot_mode;
    page->create_restore_point = true;
    page->auto_open_log = true;
    page->inspector_index = -1;
    page->item_count = tweak_catalog_count();
    if (page->item_count > TWEAK_MAX_ITEMS) page->item_count = TWEAK_MAX_ITEMS;

    page->term_text = malloc(TWEAK_TERM_TEXT_CAP);
    page->term_lines = malloc(TWEAK_TERM_LINE_CAP * sizeof *page->term_lines);
    if (page->term_text && page->term_lines) {
        cui_terminal_init(&page->term, page->term_text, TWEAK_TERM_TEXT_CAP,
                          page->term_lines, TWEAK_TERM_LINE_CAP);
        cui_terminal_printf(&page->term,
                            "\x1b[2mReady. Registry changes, power plan updates, and backup snapshots log here.\x1b[0m\n");
    }

    page->service = tweak_service_create(backup_dir);
    if (page->service) {
        tweak_service_get_status(page->service, &page->status);
    }
}

void tweak_page_shutdown(tweak_page_state *page) {
    if (!page) return;
    if (page->service) {
        tweak_service_destroy(page->service);
        page->service = NULL;
    }
    free(page->term_text);
    free(page->term_lines);
    page->term_text = NULL;
    page->term_lines = NULL;
}

void tweak_page_tick_background(tweak_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    sync_service_state(page, ui, chrome, false);
}

void tweak_page_focus_search(tweak_page_state *page) {
    if (page) page->focus_search_pending = true;
}

const char *tweak_page_sidebar_badge(tweak_page_state *page) {
    if (!page || !page->desired_initialized) return NULL;
    size_t pending = 0;
    for (size_t i = 0; i < page->item_count; ++i) {
        if (is_item_pending(page, i)) pending++;
    }
    if (pending == 0) return NULL;
    snprintf(page->badge_buf, sizeof page->badge_buf, "%zu", pending);
    return page->badge_buf;
}

/* ---------------- Inspector Sheet & Output Drawer ---------------- */

static void draw_inspector_sheet(tweak_page_state *page, cui_ctx *ui, bool narrow) {
    if (!page->inspector_open) return;
    const tweak_def *def = (page->inspector_index >= 0 && (size_t)page->inspector_index < page->item_count)
        ? tweak_catalog_get((size_t)page->inspector_index) : NULL;
    const char *title = def ? def->name : "Tweak Details";
    float sheet_w = narrow ? 310.0f : 440.0f;

    cui_sheet(ui, title, &page->inspector_open, .side = CUI_SIDE_RIGHT, .size = sheet_w) {
        cui_id_scope(ui, "tweak-inspector") {
            if (!def) {
                cui_empty_state(ui, "Tweak not found", .icon = CUI_ICON_SLIDERS_HORIZONTAL);
            } else {
                tweak_state st = page->live_states[page->inspector_index];
                cui_scroll(ui, .id = "tweak-insp-scroll", .width = CUI_FILL, .height = CUI_FILL, .gap = 12) {
                    cui_row(ui, .width = CUI_FILL, .gap = 6, .wrap = true) {
                        cui_badge(ui, tweak_state_label(st),
                                  .tone = st == TWEAK_STATE_APPLIED ? CUI_TONE_SUCCESS
                                        : (st == TWEAK_STATE_PARTIAL ? CUI_TONE_WARNING : CUI_TONE_NEUTRAL),
                                  .dot = (st == TWEAK_STATE_APPLIED), .size = CUI_SIZE_SM);
                        cui_badge(ui, tweak_category_label(def->category),
                                  .icon = tweak_category_icon(def->category),
                                  .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                        cui_badge(ui, tweak_risk_label(def->risk),
                                  .tone = def->risk == TWEAK_RISK_SAFE ? CUI_TONE_SUCCESS : CUI_TONE_WARNING,
                                  .size = CUI_SIZE_SM);
                        if (def->needs_admin) {
                            cui_badge(ui, "Admin", .icon = CUI_ICON_SHIELD, .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
                        }
                        if (def->needs_explorer_restart) {
                            cui_badge(ui, "Explorer Restart", .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
                        }
                        if (def->needs_reboot) {
                            cui_badge(ui, "Reboot Required", .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
                        }
                    }

                    cui_text(ui, def->description, .size = 12.5f, .color = CUI_COLOR_TEXT_SECONDARY);

                    cui_card(ui, .pad = 12, .gap = 8) {
                        cui_label(ui, "Changes When Applied");
                        for (size_t k = 0; k < def->op_count; ++k) {
                            char buf[320];
                            tweak_format_op_summary(&def->ops[k], true, buf, sizeof buf);
                            cui_text(ui, buf, .font = CUI_FONT_MONO, .size = 11,
                                     .color = CUI_COLOR_TEXT_SECONDARY);
                        }
                    }

                    cui_card(ui, .pad = 12, .gap = 8) {
                        cui_label(ui, "Changes When Reverted");
                        for (size_t k = 0; k < def->op_count; ++k) {
                            char buf[320];
                            tweak_format_op_summary(&def->ops[k], false, buf, sizeof buf);
                            cui_text(ui, buf, .font = CUI_FONT_MONO, .size = 11,
                                     .color = CUI_COLOR_TEXT_MUTED);
                        }
                    }

                    if (st == TWEAK_STATE_APPLIED || st == TWEAK_STATE_PARTIAL) {
                        bool dis = page->status.apply_busy ||
                                   (def->needs_admin && !page->status.is_admin);
                        cui_push_disabled(ui, dis);
                        if (cui_confirm_button(ui, "Revert to Windows Default", .confirm_label = "Confirm Revert",
                                               .icon = CUI_ICON_ROTATE_CCW, .variant = CUI_BUTTON_SECONDARY)) {
                            bool mask[TWEAK_MAX_ITEMS] = { 0 };
                            bool vals[TWEAK_MAX_ITEMS] = { 0 };
                            mask[page->inspector_index] = true;
                            vals[page->inspector_index] = false;
                            if (tweak_service_request_apply(page->service, mask, vals, page->item_count, false) &&
                                page->auto_open_log) {
                                page->drawer_open = true;
                            }
                        }
                        cui_pop_disabled(ui);
                    }
                }
            }
        }
    }
}

static void draw_output_drawer(tweak_page_state *page, cui_ctx *ui) {
    if (!page->drawer_open) return;
    bool busy = page->status.scan_busy || page->status.apply_busy;

    cui_vec2 vp = cui_viewport_size(ui);
    cui_separator(ui);
    cui_column(ui, .width = CUI_FILL, .bg = CUI_COLOR_SURFACE_MUTED) {
        cui_row(ui, .width = CUI_FILL, .pad_x = 12, .pad_y = 6,
                .gap = 8, .align = CUI_ALIGN_CENTER) {
            if (cui_icon_button(ui, CUI_ICON_X,
                                .size = CUI_SIZE_SM,
                                .tooltip = "Close activity log")) {
                page->drawer_open = false;
            }
            if (busy) {
                cui_spinner(ui, 14);
                cui_text(ui, page->status.apply_busy ? "Applying registry & system tweaks…"
                                                     : "Scanning current Windows settings…",
                         .font = CUI_FONT_MEDIUM, .size = 12, .nowrap = true);
            } else {
                cui_icon(ui, CUI_ICON_TERMINAL, 14, CUI_COLOR_TEXT_SECONDARY);
                cui_text(ui, "Tweak activity log", .font = CUI_FONT_MEDIUM, .size = 12, .nowrap = true);
            }
            cui_spacer(ui);
            if (page->drawer_open && page->has_term_output) {
                if (cui_button(ui, "Clear Log", .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                               .icon = CUI_ICON_TRASH_2)) {
                    cui_terminal_clear(&page->term);
                    page->has_term_output = false;
                }
            }
        }
        if (page->drawer_open && page->term_text && page->term_lines) {
            cui_separator(ui);
            float body_h = fmaxf(140.0f, fminf(vp.y * 0.28f, 230.0f));
            cui_box(ui, .width = CUI_FILL, .height = CUI_PX(body_h), .pad = 6) {
                cui_terminal_result tr = cui_terminal(ui, "tweak-terminal",
                                                      &page->term, .height = -1,
                                                      .size = 12, .no_input = true);
                if (tr.link) cui_app_open_url(tr.link);
            }
        }
    }
}

/* ---------------- Main Entry Point ---------------- */

void tweak_page_draw(tweak_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    if (!page || !ui) return;
    sync_service_state(page, ui, chrome, true);

    float pad_x = narrow ? 14.0f : 22.0f;
    bool busy = page->status.scan_busy || page->status.apply_busy;

    /* Count staged changes */
    size_t pending_apply = 0;
    size_t pending_revert = 0;
    size_t pending_needs_admin = 0;
    for (size_t i = 0; i < page->item_count; ++i) {
        if (!is_item_pending(page, i)) continue;
        const tweak_def *def = tweak_catalog_get(i);
        if (page->desired[i]) pending_apply++;
        else pending_revert++;
        if (def && def->needs_admin && !page->status.is_admin) pending_needs_admin++;
    }
    size_t pending_total = pending_apply + pending_revert;

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL) {
        /* Top Category Pill Tabs + Refresh + Options + Log */
        cui_row(ui, .width = CUI_FILL, .pad_x = pad_x, .pad_y = 8,
                .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
            static const char *const cat_tabs[TWEAK_CAT_COUNT + 1] = {
                "All", "Privacy", "AI", "UI & Explorer", "Performance", "Gaming", "Network"
            };
            static const char *const cat_icons[TWEAK_CAT_COUNT + 1] = {
                CUI_ICON_SLIDERS_HORIZONTAL, CUI_ICON_SHIELD, CUI_ICON_SPARKLES,
                CUI_ICON_LAYOUT_DASHBOARD, CUI_ICON_ZAP, CUI_ICON_ROCKET, CUI_ICON_WIFI
            };
            cui_box(ui, .width = CUI_FILL, .min_width = narrow ? 150.0f : 240.0f) {
                if (narrow) {
                    cui_select(ui, "tweak-cat-select", cat_tabs, TWEAK_CAT_COUNT + 1,
                               &page->active_category, .icons = cat_icons, .width = CUI_FILL);
                } else {
                    cui_tabs(ui, "tweak-cat-tabs", cat_tabs, TWEAK_CAT_COUNT + 1,
                             &page->active_category, .variant = CUI_TABS_PILL, .icons = cat_icons);
                }
            }

            cui_row(ui, .gap = 6, .align = CUI_ALIGN_CENTER) {
                if (narrow) {
                    if (cui_icon_button(ui, CUI_ICON_REFRESH_CW, .size = CUI_SIZE_SM,
                                        .loading = page->status.scan_busy,
                                        .disabled = page->status.apply_busy,
                                        .tooltip = "Re-read live Windows registry states")) {
                        tweak_service_request_scan(page->service);
                    }
                } else {
                    if (cui_button(ui, "Rescan", .icon = CUI_ICON_REFRESH_CW,
                                   .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                                   .loading = page->status.scan_busy,
                                   .disabled = page->status.apply_busy)) {
                        tweak_service_request_scan(page->service);
                    }
                }

                if (cui_icon_button(ui, CUI_ICON_SLIDERS_HORIZONTAL, .size = CUI_SIZE_SM,
                                    .tooltip = "Tweak safety options & profile tools")) {
                    cui_popover_toggle(ui, "tweak-options-popover");
                }
                cui_popover(ui, "tweak-options-popover", .placement = CUI_PLACE_BOTTOM_END,
                            .width = 300, .pad = 14, .gap = 10) {
                    cui_label(ui, "Tweak options");
                    cui_switch(ui, "Create Restore Point first", &page->create_restore_point,
                               .description = "Create a System Restore Point before applying tweaks (Admin)",
                               .disabled = !page->status.is_admin);
                    cui_switch(ui, "Auto-open output log", &page->auto_open_log,
                               .description = "Show the activity log automatically when applying tweaks");
                    cui_separator(ui);
                    cui_row(ui, .width = CUI_FILL, .gap = 6, .wrap = true) {
                        if (cui_button(ui, "Export…", .icon = CUI_ICON_DOWNLOAD,
                                       .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                            cui_popover_close(ui, "tweak-options-popover");
                            tweak_page_trigger_export(page, ui, chrome);
                        }
                        if (cui_button(ui, "Import…", .icon = CUI_ICON_UPLOAD,
                                       .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                            cui_popover_close(ui, "tweak-options-popover");
                            trigger_import_profile(page, ui, chrome);
                        }
                    }
                    cui_push_disabled(ui, busy || (page->status.applied_count + page->status.partial_count == 0));
                    if (cui_confirm_button(ui, "Reinforce Active Policies", .confirm_label = "Confirm Reinforce",
                                           .icon = CUI_ICON_SHIELD, .variant = CUI_BUTTON_SECONDARY,
                                           .size = CUI_SIZE_SM)) {
                        cui_popover_close(ui, "tweak-options-popover");
                        if (tweak_service_request_reinforce(page->service) && page->auto_open_log) {
                            page->drawer_open = true;
                        }
                    }
                    cui_pop_disabled(ui);
                    cui_separator(ui);
                    cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                        cui_text(ui, page->status.is_admin ? "Running as Administrator"
                                                           : "Running as Standard User",
                                 .size = 12, .color = CUI_COLOR_TEXT_SECONDARY, .width = CUI_FILL);
                        if (!page->status.is_admin) {
                            if (cui_button(ui, "Elevate", .icon = CUI_ICON_SHIELD,
                                           .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                                trigger_relaunch_admin(ui, chrome);
                            }
                        }
                    }
                }

                if (narrow) {
                    if (cui_icon_button(ui, CUI_ICON_TERMINAL, .size = CUI_SIZE_SM,
                                        .selected = page->drawer_open, .tooltip = "Toggle activity log")) {
                        page->drawer_open = !page->drawer_open;
                    }
                } else {
                    if (cui_button(ui, "Log###twk-log-btn", .icon = CUI_ICON_TERMINAL,
                                   .variant = page->drawer_open ? CUI_BUTTON_SECONDARY : CUI_BUTTON_GHOST,
                                   .size = CUI_SIZE_SM, .selected = page->drawer_open)) {
                        page->drawer_open = !page->drawer_open;
                    }
                }
            }
        }
        cui_separator(ui);

        /* Body */
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .pad_x = pad_x, .pad_top = 12, .pad_bottom = 12, .gap = 10) {
            /* Presets & Backup strip */
            cui_row(ui, .width = CUI_FILL, .pad_x = 12, .pad_y = 8, .gap = 8, .radius = 8,
                    .bg = CUI_COLOR_SURFACE, .border = 1, .border_color = CUI_COLOR_BORDER_SUBTLE,
                    .align = CUI_ALIGN_CENTER, .wrap = true) {
                cui_text(ui, "Presets:", .font = CUI_FONT_MEDIUM, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
                if (cui_button(ui, "Recommended", .icon = CUI_ICON_SPARKLES,
                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM, .disabled = busy,
                               .tooltip = "Stage safe privacy, Explorer, Long Paths, and responsiveness tweaks")) {
                    stage_preset(page, TWEAK_PRESET_RECOMMENDED);
                }
                if (cui_button(ui, "Privacy", .icon = CUI_ICON_SHIELD,
                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM, .disabled = busy,
                               .tooltip = "Stage Windows, telemetry service, and browser privacy hardening tweaks")) {
                    stage_preset(page, TWEAK_PRESET_PRIVACY);
                }
                if (cui_button(ui, "Gaming", .icon = CUI_ICON_ROCKET,
                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM, .disabled = busy,
                               .tooltip = "Stage MMCSS priority, Game DVR off, FSE, input, and low-latency tweaks")) {
                    stage_preset(page, TWEAK_PRESET_GAMING);
                }
                if (cui_button(ui, "Minimal", .icon = CUI_ICON_LAYERS,
                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM, .disabled = busy,
                               .tooltip = "Stage clean taskbar, privacy, and low-overhead visuals")) {
                    stage_preset(page, TWEAK_PRESET_MINIMAL);
                }
                if (cui_button(ui, "Windows Defaults", .icon = CUI_ICON_ROTATE_CCW,
                               .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM, .disabled = busy,
                               .tooltip = "Stage reverting all tweaks back to stock Windows defaults")) {
                    stage_preset(page, 0);
                }

                cui_spacer(ui);

                if (page->status.partial_count > 0) {
                    char rf_lbl[48];
                    snprintf(rf_lbl, sizeof rf_lbl, "Reinforce (%zu)###twk-reinforce",
                             page->status.partial_count);
                    cui_push_disabled(ui, busy);
                    if (cui_confirm_button(ui, rf_lbl, .confirm_label = "Confirm Reinforce",
                                           .icon = CUI_ICON_SHIELD, .variant = CUI_BUTTON_SECONDARY,
                                           .size = CUI_SIZE_SM)) {
                        if (tweak_service_request_reinforce(page->service) && page->auto_open_log) {
                            page->drawer_open = true;
                        }
                    }
                    cui_pop_disabled(ui);
                }
                if (page->status.has_backup) {
                    cui_push_disabled(ui, busy);
                    if (cui_confirm_button(ui, "Restore Backup", .confirm_label = "Confirm Restore",
                                           .icon = CUI_ICON_HISTORY, .variant = CUI_BUTTON_GHOST,
                                           .size = CUI_SIZE_SM)) {
                        if (tweak_service_request_restore_backup(page->service) && page->auto_open_log) {
                            page->drawer_open = true;
                        }
                    }
                    cui_pop_disabled(ui);
                }
                char stat_badge[48];
                snprintf(stat_badge, sizeof stat_badge, "%zu / %zu Applied",
                         page->status.applied_count, page->item_count);
                cui_badge(ui, stat_badge,
                          .tone = page->status.applied_count > 0 ? CUI_TONE_ACCENT : CUI_TONE_NEUTRAL,
                          .size = CUI_SIZE_SM);
                cui_badge(ui, page->status.is_admin ? "Admin" : "Standard",
                          .tone = page->status.is_admin ? CUI_TONE_SUCCESS : CUI_TONE_NEUTRAL,
                          .dot = page->status.is_admin, .size = CUI_SIZE_SM);
            }

            /* Explorer / Reboot banners */
            if (page->status.explorer_restart_recommended && !page->explorer_banner_dismissed) {
                cui_row(ui, .width = CUI_FILL, .pad_x = 12, .pad_y = 8, .gap = 10, .radius = 8,
                        .bg = CUI_COLOR_SURFACE_MUTED, .border = 1,
                        .border_color = CUI_COLOR_BORDER_SUBTLE, .align = CUI_ALIGN_CENTER, .wrap = true) {
                    cui_icon(ui, CUI_ICON_REFRESH_CW, 15, CUI_COLOR_INFO);
                    cui_text(ui, "Some Explorer / Taskbar tweaks take effect after restarting Windows Explorer.",
                             .size = 12, .color = CUI_COLOR_TEXT_SECONDARY, .width = CUI_FILL);
                    if (cui_button(ui, "Restart Explorer", .icon = CUI_ICON_REFRESH_CW,
                                   .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                        tweak_service_restart_explorer(page->service);
                    }
                    if (cui_icon_button(ui, CUI_ICON_X, .size = CUI_SIZE_SM, .tooltip = "Dismiss")) {
                        page->explorer_banner_dismissed = true;
                    }
                }
            }
            if (page->status.reboot_recommended && !page->reboot_banner_dismissed) {
                if (!cui_alert(ui, "Restart recommended",
                               .description = "One or more applied system tweaks (e.g. GPU Scheduling or Network Throttling) take full effect after a Windows restart.",
                               .tone = CUI_TONE_WARNING, .dismissible = true)) {
                    page->reboot_banner_dismissed = true;
                }
            }

            /* Staged pending changes action bar */
            if (pending_total > 0) {
                cui_row(ui, .width = CUI_FILL, .pad_x = 12, .pad_y = 8, .gap = 10, .radius = 8,
                        .bg = CUI_COLOR_SURFACE, .border = 1, .border_color = CUI_COLOR_ACCENT,
                        .align = CUI_ALIGN_CENTER, .wrap = true) {
                    cui_icon(ui, CUI_ICON_SLIDERS_HORIZONTAL, 15, CUI_COLOR_ACCENT);
                    char msg[160];
                    snprintf(msg, sizeof msg,
                             "%zu staged change%s (%zu to apply, %zu to revert)%s",
                             pending_total, pending_total == 1 ? "" : "s",
                             pending_apply, pending_revert,
                             pending_needs_admin > 0 ? " · some require Admin" : "");
                    cui_text(ui, msg, .font = CUI_FONT_MEDIUM, .size = 12.5f, .width = CUI_FILL);

                    if (pending_needs_admin > 0 && !page->status.is_admin) {
                        if (cui_button(ui, "Restart as Admin", .icon = CUI_ICON_SHIELD,
                                       .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                            trigger_relaunch_admin(ui, chrome);
                        }
                    }
                    if (cui_button(ui, "Discard", .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                                   .disabled = busy)) {
                        reset_desired_to_live(page);
                    }
                    if (cui_button(ui, "Apply Changes", .icon = CUI_ICON_CHECK,
                                   .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM,
                                   .loading = page->status.apply_busy, .disabled = busy)) {
                        cui_popover_open(ui, "tweak-confirm-apply");
                    }
                    char confirm_desc[192];
                    snprintf(confirm_desc, sizeof confirm_desc,
                             "Commit %zu registry/system change%s? WinKit automatically saves a pre-change backup snapshot before modifying Windows settings.",
                             pending_total, pending_total == 1 ? "" : "s");
                    if (cui_confirm_popover(ui, "tweak-confirm-apply",
                                            .title = "Apply System Tweaks",
                                            .description = confirm_desc,
                                            .confirm_label = "Apply Now")) {
                        apply_staged_changes(page);
                    }
                }
            }

            /* Search & Filter Toolbar */
            cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
                cui_box(ui, .width = CUI_FILL, .min_width = narrow ? 160.0f : 200.0f) {
                    cui_search(ui, "tweak-search", page->filter, sizeof page->filter,
                               .placeholder = "Search tweaks by name, description, or registry key…",
                               .width = CUI_FILL);
                    if (page->focus_search_pending) {
                        cui_set_focus(ui, cui_last_id(ui));
                        page->focus_search_pending = false;
                    }
                }
                static const char *const st_filters[] = { "All", "Applied", "Pending", "Safe Only" };
                cui_segmented(ui, "tweak-state-filter", st_filters, 4, &page->state_filter, .size = CUI_SIZE_SM);
            }

            /* Tweak list */
            if (page->status.scan_busy && !page->status.scan_loaded) {
                cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 10,
                           .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
                    cui_spinner(ui, 24);
                    cui_secondary(ui, "Detecting live Windows registry & power settings…");
                }
            } else {
                size_t shown = 0;
                cui_scroll(ui, .id = "tweak-list-scroll", .width = CUI_FILL, .height = CUI_FILL,
                           .gap = 8, .fade_edges = true) {
                    for (size_t i = 0; i < page->item_count; ++i) {
                        const tweak_def *def = tweak_catalog_get(i);
                        if (!def) continue;
                        if (page->active_category > 0 &&
                            def->category != (tweak_category)(page->active_category - 1)) {
                            continue;
                        }
                        bool pending = is_item_pending(page, i);
                        tweak_state st = page->live_states[i];
                        if (page->state_filter == 1 && st != TWEAK_STATE_APPLIED) continue;
                        if (page->state_filter == 2 && !pending) continue;
                        if (page->state_filter == 3 && def->risk != TWEAK_RISK_SAFE) continue;

                        if (page->filter[0]) {
                            bool match = tweak_str_contains_ci(def->name, page->filter) ||
                                         tweak_str_contains_ci(def->description, page->filter) ||
                                         tweak_str_contains_ci(tweak_category_label(def->category), page->filter);
                            for (size_t k = 0; !match && k < def->op_count; ++k) {
                                if (tweak_str_contains_ci(def->ops[k].subkey, page->filter) ||
                                    tweak_str_contains_ci(def->ops[k].value_name, page->filter)) {
                                    match = true;
                                }
                            }
                            if (!match) continue;
                        }

                        shown++;
                        cui_push_id(ui, def->id);
                        cui_card(ui, .pad = 12, .gap = 6,
                                 .border_color = pending ? CUI_COLOR_ACCENT : CUI_TRANSPARENT) {
                            cui_row(ui, .width = CUI_FILL, .gap = 10, .align = CUI_ALIGN_CENTER) {
                                cui_box(ui, .width = CUI_PX(28), .height = CUI_PX(28), .radius = 7,
                                        .bg = CUI_COLOR_SURFACE_MUTED,
                                        .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
                                    cui_icon(ui, tweak_category_icon(def->category), 14,
                                             pending ? CUI_COLOR_ACCENT : CUI_COLOR_TEXT_SECONDARY);
                                }

                                cui_column(ui, .width = CUI_FILL, .gap = 3) {
                                    cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER, .wrap = true) {
                                        cui_text(ui, def->name, .font = CUI_FONT_MEDIUM, .size = 13);
                                        if (pending) {
                                            cui_badge(ui, page->desired[i] ? "Will Apply" : "Will Revert",
                                                      .tone = CUI_TONE_ACCENT, .size = CUI_SIZE_SM);
                                        } else if (st == TWEAK_STATE_APPLIED) {
                                            cui_badge(ui, "Applied", .tone = CUI_TONE_SUCCESS,
                                                      .dot = true, .size = CUI_SIZE_SM);
                                        } else if (st == TWEAK_STATE_PARTIAL) {
                                            cui_badge(ui, "Partial", .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
                                        }
                                        if (def->risk == TWEAK_RISK_ADVANCED) {
                                            cui_badge(ui, "Advanced", .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
                                        }
                                        if (def->needs_admin) {
                                            cui_badge(ui, "Admin",
                                                      .tone = page->status.is_admin ? CUI_TONE_NEUTRAL : CUI_TONE_INFO,
                                                      .size = CUI_SIZE_SM);
                                        }
                                        if (def->needs_explorer_restart) {
                                            cui_badge(ui, "Explorer", .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                                        }
                                        if (def->needs_reboot) {
                                            cui_badge(ui, "Reboot", .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                                        }
                                    }
                                    cui_text(ui, def->description, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
                                }

                                if (cui_icon_button(ui, CUI_ICON_INFO, .size = CUI_SIZE_SM,
                                                    .tooltip = "Inspect exact Registry keys and revert steps")) {
                                    page->inspector_index = (int)i;
                                    page->inspector_open = true;
                                }

                                bool locked = def->needs_admin && !page->status.is_admin;
                                cui_switch(ui, "##twk-sw", &page->desired[i], .disabled = busy || locked);
                                if (locked) {
                                    cui_tooltip(ui, "Requires running WinKit as Administrator.");
                                }
                            }
                        }
                        cui_pop_id(ui);
                    }

                    if (shown == 0) {
                        cui_column(ui, .width = CUI_FILL, .pad = 32,
                                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
                            cui_empty_state(ui, "No matching tweaks",
                                            .icon = CUI_ICON_FILTER,
                                            .description = "Clear the search bar or switch category/status filters.");
                        }
                    }
                }
            }
        }

        draw_output_drawer(page, ui);
    }

    draw_inspector_sheet(page, ui, narrow);
}

/* ---------------- Command Palette Integration ---------------- */

static void cmd_tweak_rescan(cui_ctx *ui, void *user) {
    (void)ui;
    tweak_page_state *page = user;
    if (page && page->service) tweak_service_request_scan(page->service);
}

static void cmd_tweak_export(cui_ctx *ui, void *user) {
    tweak_page_state *page = user;
    if (page) tweak_page_trigger_export(page, ui, NULL);
}

static void cmd_tweak_import(cui_ctx *ui, void *user) {
    tweak_page_state *page = user;
    if (page) trigger_import_profile(page, ui, NULL);
}

static void cmd_tweak_reinforce(cui_ctx *ui, void *user) {
    (void)ui;
    tweak_page_state *page = user;
    if (page && page->service &&
        tweak_service_request_reinforce(page->service) && page->auto_open_log) {
        page->drawer_open = true;
    }
}

static void cmd_tweak_preset_privacy(cui_ctx *ui, void *user) {
    (void)ui;
    tweak_page_state *page = user;
    if (page) stage_preset(page, TWEAK_PRESET_PRIVACY);
}

static void cmd_tweak_toggle_log(cui_ctx *ui, void *user) {
    (void)ui;
    tweak_page_state *page = user;
    if (page) page->drawer_open = !page->drawer_open;
}

void tweak_page_provide_palette_commands(tweak_page_state *page, app_palette_builder *builder) {
    if (!page || !builder) return;
    app_palette_add(builder, &(app_palette_command){
        .title = "Tweak: Rescan Live Windows Settings",
        .icon = CUI_ICON_REFRESH_CW,
        .group = "Tweak",
        .on_trigger = cmd_tweak_rescan,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Tweak: Stage Privacy Hardening Preset",
        .icon = CUI_ICON_SHIELD,
        .group = "Tweak",
        .on_trigger = cmd_tweak_preset_privacy,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Tweak: Reinforce Active Policies",
        .icon = CUI_ICON_CHECK_CHECK,
        .group = "Tweak",
        .on_trigger = cmd_tweak_reinforce,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Tweak: Export Profile…",
        .icon = CUI_ICON_DOWNLOAD,
        .group = "Tweak",
        .on_trigger = cmd_tweak_export,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Tweak: Import Profile…",
        .icon = CUI_ICON_UPLOAD,
        .group = "Tweak",
        .on_trigger = cmd_tweak_import,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Tweak: Toggle Activity Log",
        .icon = CUI_ICON_TERMINAL,
        .group = "Tweak",
        .on_trigger = cmd_tweak_toggle_log,
        .user = page,
    });
}
