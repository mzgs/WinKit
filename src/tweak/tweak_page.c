#include "tweak_page.h"
#include <cui/cui_app.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- Helpers ---------------- */

static const char *category_card_title(tweak_category cat) {
    switch (cat) {
    case TWEAK_CAT_PRIVACY:     return "Privacy & Telemetry";
    case TWEAK_CAT_AI:          return "AI Features";
    case TWEAK_CAT_UI:          return "UI & Explorer";
    case TWEAK_CAT_PERFORMANCE: return "Performance & System";
    case TWEAK_CAT_GAMING:      return "Gaming & Input";
    case TWEAK_CAT_NETWORK:     return "Network & Updates";
    default:                    return tweak_category_label(cat);
    }
}

static const char *category_description(tweak_category cat) {
    switch (cat) {
    case TWEAK_CAT_PRIVACY:
        return "Telemetry, diagnostic services, advertising IDs, suggested content, and app/browser tracking controls.";
    case TWEAK_CAT_AI:
        return "Windows Copilot, Recall, Click to Do, AI Fabric service, and built-in Edge, Paint, and Notepad AI.";
    case TWEAK_CAT_UI:
        return "File Explorer layout, classic context menus, taskbar icons, Snap Assist, and visual UI tweaks.";
    case TWEAK_CAT_PERFORMANCE:
        return "Menu delays, startup and shutdown responsiveness, power plan, NTFS timestamps, and background services.";
    case TWEAK_CAT_GAMING:
        return "Game Mode, MMCSS GPU priority, Game DVR capture, pointer precision, HAGS, and VBS settings.";
    case TWEAK_CAT_NETWORK:
        return "Windows Update reboot & driver policies, Store auto-updates, Delivery Optimization, and SMBv1.";
    default:
        return "Windows system and registry tweaks.";
    }
}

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

static bool tweak_matches_query(const tweak_def *def, const char *query) {
    if (!def) return false;
    if (!query || !query[0]) return true;
    if (tweak_str_contains_ci(def->name, query) ||
        tweak_str_contains_ci(def->description, query) ||
        tweak_str_contains_ci(tweak_category_label(def->category), query) ||
        tweak_str_contains_ci(category_card_title(def->category), query)) {
        return true;
    }
    for (size_t k = 0; k < def->op_count; ++k) {
        if (tweak_str_contains_ci(def->ops[k].subkey, query) ||
            tweak_str_contains_ci(def->ops[k].value_name, query)) {
            return true;
        }
    }
    return false;
}

static void format_tweak_tooltip(const tweak_page_state *page, size_t idx,
                                 const tweak_def *def, bool pending, bool locked,
                                 char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!def) return;

    const char *prefix = "";
    if (locked) {
        prefix = "[Requires Admin] ";
    } else if (pending) {
        prefix = page->desired[idx] ? "[Will Apply] " : "[Will Revert] ";
    } else if (page->live_states[idx] == TWEAK_STATE_PARTIAL) {
        prefix = "[Partially Applied] ";
    }

    char tags[96] = { 0 };
    size_t tpos = 0;
    if (def->risk == TWEAK_RISK_ADVANCED) {
        tpos += (size_t)snprintf(tags + tpos, sizeof tags - tpos, "%sAdvanced", tpos ? " · " : "");
    }
    if (def->needs_admin && !locked) {
        tpos += (size_t)snprintf(tags + tpos, sizeof tags - tpos, "%sAdmin", tpos ? " · " : "");
    }
    if (def->needs_explorer_restart) {
        tpos += (size_t)snprintf(tags + tpos, sizeof tags - tpos, "%sExplorer restart", tpos ? " · " : "");
    }
    if (def->needs_reboot) {
        tpos += (size_t)snprintf(tags + tpos, sizeof tags - tpos, "%sReboot", tpos ? " · " : "");
    }

    if (tpos > 0) {
        snprintf(out, cap, "%s%s (%s · Right-click for keys)", prefix, def->description, tags);
    } else {
        snprintf(out, cap, "%s%s (Right-click for keys)", prefix, def->description);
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
        if (tweak_service_drain_output(page->service, chunk, sizeof chunk) == 0) break;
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
    page->inspector_index = -1;
    page->item_count = tweak_catalog_count();
    if (page->item_count > TWEAK_MAX_ITEMS) page->item_count = TWEAK_MAX_ITEMS;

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
                            tweak_service_request_apply(page->service, mask, vals, page->item_count, false);
                        }
                        cui_pop_disabled(ui);
                    }
                }
            }
        }
    }
}

/* ---------------- Category Card ---------------- */

static void draw_category_card(tweak_page_state *page, cui_ctx *ui,
                               tweak_category cat, const size_t *items, size_t count,
                               bool busy) {
    if (!page || !ui || !items || count == 0) return;

    size_t applied_in_cat = 0;
    size_t pending_in_cat = 0;
    size_t admin_in_cat = 0;
    for (size_t k = 0; k < count; ++k) {
        size_t idx = items[k];
        const tweak_def *def = tweak_catalog_get(idx);
        if (!def) continue;
        if (page->live_states[idx] == TWEAK_STATE_APPLIED) applied_in_cat++;
        if (is_item_pending(page, idx)) pending_in_cat++;
        if (def->needs_admin) admin_in_cat++;
    }

    cui_push_id_int(ui, (int)cat);
    cui_card(ui, .width = CUI_FILL, .pad_x = 12, .pad_y = 14, .gap = 8, .radius = 10,
             .border_color = pending_in_cat > 0 ? CUI_COLOR_ACCENT : CUI_TRANSPARENT) {
        /* Card header: [Icon] Title [(?)] */
        cui_row(ui, .width = CUI_FILL, .pad_x = 6, .gap = 6,
                .align = CUI_ALIGN_CENTER, .wrap = true) {
            cui_row(ui, .gap = 8, .align = CUI_ALIGN_CENTER) {
                cui_icon(ui, tweak_category_icon(cat), 17, CUI_COLOR_FOREGROUND);
                cui_row(ui, .gap = 2, .align = CUI_ALIGN_CENTER) {
                    cui_text(ui, category_card_title(cat), .font = CUI_FONT_MEDIUM, .size = 15.0f);
                    if (cui_icon_button(ui, CUI_ICON_CIRCLE_HELP, .variant = CUI_BUTTON_GHOST,
                                        .size = CUI_SIZE_SM, .color = CUI_COLOR_TEXT_MUTED,
                                        .tooltip = category_description(cat))) {
                        cui_popover_toggle(ui, "cat-help-pop");
                    }
                    cui_popover(ui, "cat-help-pop", .placement = CUI_PLACE_BOTTOM_START,
                                .width = 290, .pad = 12, .gap = 8) {
                        cui_label(ui, category_card_title(cat));
                        cui_text(ui, category_description(cat), .size = 12,
                                 .color = CUI_COLOR_TEXT_SECONDARY);
                        char summary[128];
                        if (pending_in_cat > 0) {
                            snprintf(summary, sizeof summary,
                                     "%zu / %zu applied · %zu staged · %zu require Admin",
                                     applied_in_cat, count, pending_in_cat, admin_in_cat);
                        } else {
                            snprintf(summary, sizeof summary,
                                     "%zu / %zu applied · %zu require Admin",
                                     applied_in_cat, count, admin_in_cat);
                        }
                        cui_text(ui, summary, .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED);
                        cui_separator(ui);
                        cui_row(ui, .width = CUI_FILL, .gap = 6, .wrap = true) {
                            if (cui_button(ui, "Check Recommended", .variant = CUI_BUTTON_SECONDARY,
                                           .size = CUI_SIZE_SM, .disabled = busy)) {
                                for (size_t k = 0; k < count; ++k) {
                                    size_t idx = items[k];
                                    const tweak_def *def = tweak_catalog_get(idx);
                                    if (!def) continue;
                                    if (def->needs_admin && !page->status.is_admin) continue;
                                    if (def->presets & TWEAK_PRESET_RECOMMENDED) {
                                        page->desired[idx] = true;
                                        page->desired_initialized = true;
                                    }
                                }
                                cui_popover_close(ui, "cat-help-pop");
                            }
                            if (cui_button(ui, "Uncheck All", .variant = CUI_BUTTON_GHOST,
                                           .size = CUI_SIZE_SM, .disabled = busy)) {
                                for (size_t k = 0; k < count; ++k) {
                                    size_t idx = items[k];
                                    const tweak_def *def = tweak_catalog_get(idx);
                                    if (!def) continue;
                                    if (def->needs_admin && !page->status.is_admin) continue;
                                    page->desired[idx] = false;
                                    page->desired_initialized = true;
                                }
                                cui_popover_close(ui, "cat-help-pop");
                            }
                            if (pending_in_cat > 0) {
                                if (cui_button(ui, "Discard Category", .variant = CUI_BUTTON_GHOST,
                                               .size = CUI_SIZE_SM, .disabled = busy)) {
                                    for (size_t k = 0; k < count; ++k) {
                                        size_t idx = items[k];
                                        page->desired[idx] = (page->live_states[idx] == TWEAK_STATE_APPLIED);
                                    }
                                    cui_popover_close(ui, "cat-help-pop");
                                }
                            }
                        }
                    }
                }
            }
            if (pending_in_cat > 0) {
                cui_spacer(ui);
                char pbuf[24];
                snprintf(pbuf, sizeof pbuf, "%zu staged", pending_in_cat);
                cui_badge(ui, pbuf, .tone = CUI_TONE_ACCENT, .size = CUI_SIZE_SM);
            }
        }

        /* Compact checkbox list */
        cui_column(ui, .width = CUI_FILL, .gap = 3) {
            for (size_t k = 0; k < count; ++k) {
                size_t idx = items[k];
                const tweak_def *def = tweak_catalog_get(idx);
                if (!def) continue;
                bool pending = is_item_pending(page, idx);
                bool locked = def->needs_admin && !page->status.is_admin;
                tweak_state st = page->live_states[idx];

                cui_push_id(ui, def->id);
                cui_box(ui, .width = CUI_FILL, .pad_x = 6, .pad_y = 4, .radius = 6,
                        .bg = pending ? CUI_COLOR_ACCENT_SUBTLE : CUI_TRANSPARENT) {
                    cui_checkbox(ui, def->name, &page->desired[idx], .disabled = busy || locked);
                    char tip[256];
                    format_tweak_tooltip(page, idx, def, pending, locked, tip, sizeof tip);
                    cui_tooltip(ui, tip);
                    cui_context_menu(ui, "tweak-ctx") {
                        if (cui_menu_item(ui, "Inspect Registry Keys…", .icon = CUI_ICON_INFO)) {
                            page->inspector_index = (int)idx;
                            page->inspector_open = true;
                        }
                        if (st == TWEAK_STATE_APPLIED || st == TWEAK_STATE_PARTIAL) {
                            if (cui_menu_item(ui, "Revert to Windows Default",
                                              .icon = CUI_ICON_ROTATE_CCW,
                                              .disabled = busy || locked)) {
                                bool mask[TWEAK_MAX_ITEMS] = { 0 };
                                bool vals[TWEAK_MAX_ITEMS] = { 0 };
                                mask[idx] = true;
                                vals[idx] = false;
                                tweak_service_request_apply(page->service, mask, vals,
                                                            page->item_count, false);
                            }
                        }
                    }
                }
                cui_pop_id(ui);
            }
        }
    }
    cui_pop_id(ui);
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
        /* Single compact toolbar: Search + Status + Actions (no category filters) */
        cui_row(ui, .width = CUI_FILL, .pad_x = pad_x, .pad_y = 10,
                .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
            cui_box(ui, .width = CUI_FILL, .min_width = narrow ? 150.0f : 220.0f) {
                cui_search(ui, "tweak-search", page->filter, sizeof page->filter,
                           .placeholder = "Search tweaks by name, description, or registry key…",
                           .width = CUI_FILL);
                if (page->focus_search_pending) {
                    cui_set_focus(ui, cui_last_id(ui));
                    page->focus_search_pending = false;
                }
            }

            cui_row(ui, .gap = 6, .align = CUI_ALIGN_CENTER, .wrap = true) {
                char stat_badge[48];
                snprintf(stat_badge, sizeof stat_badge, "%zu / %zu Applied",
                         page->status.applied_count, page->item_count);
                cui_badge(ui, stat_badge,
                          .tone = page->status.applied_count > 0 ? CUI_TONE_ACCENT : CUI_TONE_NEUTRAL,
                          .size = CUI_SIZE_SM);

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
                    char rf_opt_lbl[72];
                    if (page->status.partial_count > 0) {
                        snprintf(rf_opt_lbl, sizeof rf_opt_lbl,
                                 "Reinforce Active Policies (%zu partial)###twk-reinforce-opt",
                                 page->status.partial_count);
                    } else {
                        snprintf(rf_opt_lbl, sizeof rf_opt_lbl,
                                 "Reinforce Active Policies###twk-reinforce-opt");
                    }
                    if (cui_confirm_button(ui, rf_opt_lbl, .confirm_label = "Confirm Reinforce",
                                           .icon = CUI_ICON_SHIELD, .variant = CUI_BUTTON_SECONDARY,
                                           .size = CUI_SIZE_SM)) {
                        cui_popover_close(ui, "tweak-options-popover");
                        tweak_service_request_reinforce(page->service);
                    }
                    cui_pop_disabled(ui);
                    cui_push_disabled(ui, busy || !page->status.has_backup);
                    if (cui_confirm_button(ui, "Restore Backup", .confirm_label = "Confirm Restore",
                                           .icon = CUI_ICON_HISTORY, .variant = CUI_BUTTON_SECONDARY,
                                           .size = CUI_SIZE_SM)) {
                        cui_popover_close(ui, "tweak-options-popover");
                        tweak_service_request_restore_backup(page->service);
                    }
                    cui_pop_disabled(ui);
                }
            }
        }
        cui_separator(ui);

        /* Body */
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .pad_x = pad_x, .pad_top = 12, .pad_bottom = 12, .gap = 10) {
            /* Standard-user elevation banner */
            if (!page->status.is_admin && !page->admin_banner_dismissed) {
                cui_row(ui, .width = CUI_FILL, .pad_x = 12, .pad_y = 7, .gap = 10, .radius = 8,
                        .bg = CUI_COLOR_SURFACE_MUTED, .border = 1,
                        .border_color = CUI_COLOR_BORDER_SUBTLE, .align = CUI_ALIGN_CENTER, .wrap = true) {
                    cui_icon(ui, CUI_ICON_SHIELD, 15, CUI_COLOR_WARNING);
                    cui_text(ui, "Running as Standard User — system-wide tweaks are locked until elevated.",
                             .size = 12, .color = CUI_COLOR_TEXT_SECONDARY, .width = CUI_FILL);
                    if (cui_button(ui, "Elevate", .icon = CUI_ICON_SHIELD,
                                   .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                        app_chrome_relaunch_as_admin(chrome, ui, "tweak");
                    }
                    if (cui_icon_button(ui, CUI_ICON_X, .size = CUI_SIZE_SM, .tooltip = "Dismiss")) {
                        page->admin_banner_dismissed = true;
                    }
                }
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
                            app_chrome_relaunch_as_admin(chrome, ui, "tweak");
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

            /* Category cards masonry grid */
            if (page->status.scan_busy && !page->status.scan_loaded) {
                cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 10,
                           .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
                    cui_spinner(ui, 24);
                    cui_secondary(ui, "Detecting live Windows registry & power settings…");
                }
            } else {
                size_t cat_items[TWEAK_CAT_COUNT][TWEAK_MAX_ITEMS];
                size_t cat_counts[TWEAK_CAT_COUNT] = { 0 };
                size_t total_shown = 0;

                for (size_t i = 0; i < page->item_count; ++i) {
                    const tweak_def *def = tweak_catalog_get(i);
                    if (!def || def->category < 0 || def->category >= TWEAK_CAT_COUNT) continue;
                    if (!tweak_matches_query(def, page->filter)) continue;
                    size_t c = (size_t)def->category;
                    cat_items[c][cat_counts[c]++] = i;
                    total_shown++;
                }

                size_t visible_cats = 0;
                for (int c = 0; c < TWEAK_CAT_COUNT; ++c) {
                    if (cat_counts[c] > 0) visible_cats++;
                }

                cui_id wrap_id = cui_make_id(ui, "tweak-grid-wrap");
                float avail_w = cui_get_rect(ui, wrap_id).w;
                if (avail_w < 1.0f) {
                    avail_w = cui_viewport_size(ui).x - (narrow ? 0.0f : 220.0f) - pad_x * 2.0f;
                }
                int num_cols = 1;
                if (avail_w >= 820.0f) num_cols = 3;
                else if (avail_w >= 580.0f) num_cols = 2;
                if (visible_cats > 0 && (int)visible_cats < num_cols) {
                    num_cols = (int)visible_cats;
                }

                /* Balanced staggered masonry distribution across columns */
                static const tweak_category k_cat_order[TWEAK_CAT_COUNT] = {
                    TWEAK_CAT_PRIVACY,
                    TWEAK_CAT_AI,
                    TWEAK_CAT_GAMING,
                    TWEAK_CAT_PERFORMANCE,
                    TWEAK_CAT_UI,
                    TWEAK_CAT_NETWORK,
                };
                tweak_category col_cats[3][TWEAK_CAT_COUNT];
                size_t col_cat_counts[3] = { 0 };
                size_t col_weights[3] = { 0 };

                for (int oi = 0; oi < TWEAK_CAT_COUNT; ++oi) {
                    tweak_category cat = k_cat_order[oi];
                    if (cat_counts[cat] == 0) continue;
                    int best_col = 0;
                    for (int col = 1; col < num_cols; ++col) {
                        if (col_weights[col] < col_weights[best_col]) {
                            best_col = col;
                        }
                    }
                    col_cats[best_col][col_cat_counts[best_col]++] = cat;
                    col_weights[best_col] += cat_counts[cat] + 3;
                }

                cui_box(ui, .id = "tweak-grid-wrap", .width = CUI_FILL, .height = CUI_FILL) {
                    cui_scroll(ui, .id = "tweak-list-scroll", .width = CUI_FILL, .height = CUI_FILL,
                               .gap = 12, .fade_edges = true) {
                        if (total_shown == 0) {
                            cui_column(ui, .width = CUI_FILL, .pad = 32,
                                       .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
                                if (cui_empty_state(ui, "No matching tweaks",
                                                    .icon = CUI_ICON_SEARCH,
                                                    .description = "No tweaks matched your search query.",
                                                    .action = page->filter[0] ? "Clear Search" : NULL)) {
                                    page->filter[0] = '\0';
                                }
                            }
                        } else {
                            cui_row(ui, .width = CUI_FILL, .gap = 14, .align = CUI_ALIGN_START) {
                                for (int col = 0; col < num_cols; ++col) {
                                    cui_column(ui, .width = CUI_FILL, .gap = 14) {
                                        for (size_t ci = 0; ci < col_cat_counts[col]; ++ci) {
                                            tweak_category cat = col_cats[col][ci];
                                            draw_category_card(page, ui, cat,
                                                               cat_items[cat], cat_counts[cat],
                                                               busy);
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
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
    if (page && page->service) {
        tweak_service_request_reinforce(page->service);
    }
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
}
