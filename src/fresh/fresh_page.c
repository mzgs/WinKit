#include "fresh_page.h"
#include "winkit_common.h"
#include <cui/cui_app.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FRESH_TERM_TEXT_CAP (256 * 1024)
#define FRESH_TERM_LINE_CAP 4096

enum {
    FRESH_APP_FILTER_ALL = -2,
    FRESH_APP_FILTER_SELECTED = -1,
};

/* ---------------- Helpers ---------------- */

static void refresh_detected_profile(fresh_page_state *page) {
    if (!page) return;
    page->plan.profile = fresh_plan_detect_profile(&page->plan);
}

static void navigate_to(fresh_page_state *page, cui_ctx *ui, const char *slug) {
    if (page && page->navigate_fn && slug) {
        page->navigate_fn(ui, slug, page->navigate_user);
    }
}

static cui_tone step_status_tone(fresh_step_status st) {
    switch (st) {
    case FRESH_STEP_SUCCEEDED: return CUI_TONE_SUCCESS;
    case FRESH_STEP_PARTIAL:
    case FRESH_STEP_CANCELLED: return CUI_TONE_WARNING;
    case FRESH_STEP_FAILED:    return CUI_TONE_DANGER;
    case FRESH_STEP_RUNNING:   return CUI_TONE_INFO;
    default:                   return CUI_TONE_NEUTRAL;
    }
}

static void draw_step_number_pill(cui_ctx *ui, int number, bool enabled) {
    char num[8];
    snprintf(num, sizeof num, "%d", number);
    cui_badge(ui, num,
              .tone = enabled ? CUI_TONE_ACCENT : CUI_TONE_NEUTRAL,
              .solid = enabled,
              .size = CUI_SIZE_SM);
}

static const winget_package *find_installed_pkg(const winget_package_list *list, const char *pkg_id) {
    if (!list || !list->items || !pkg_id || !pkg_id[0]) return NULL;
    for (size_t i = 0; i < list->count; ++i) {
        if (winkit_str_eq_ci(list->items[i].id, pkg_id)) {
            return &list->items[i];
        }
    }
    return NULL;
}

static void draw_icon_texture(cui_ctx *ui, cui_texture tex, const char *fallback_icon, float size) {
    float radius = size >= 26.0f ? 6.0f : 5.0f;
    if (tex) {
        cui_image(ui, tex, .width = CUI_PX(size), .height = CUI_PX(size), .radius = radius);
    } else {
        cui_box(ui, .width = CUI_PX(size), .height = CUI_PX(size),
                .radius = radius, .bg = CUI_COLOR_SURFACE_MUTED,
                .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_icon(ui, fallback_icon ? fallback_icon : CUI_ICON_PACKAGE,
                     size * 0.56f, CUI_COLOR_TEXT_MUTED);
        }
    }
}

static void draw_package_icon(fresh_page_state *page, cui_ctx *ui,
                              const char *pkg_id, const char *name,
                              const char *version, const char *source,
                              const char *homepage_url, const char *fallback_icon,
                              float size) {
    cui_texture tex = page->icons
        ? app_icons_get_discover_url(page->icons, pkg_id, name, version, source, homepage_url)
        : 0;
    draw_icon_texture(ui, tex, fallback_icon, size);
}

static void trigger_start_run(fresh_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    if (!page || !page->service) return;
    if (fresh_plan_total_enabled_steps(&page->plan) == 0) {
        if (chrome && ui) {
            app_chrome_notify(chrome, ui, "Enable at least one setup step before running.", CUI_TONE_INFO);
        }
        return;
    }
    if (fresh_service_start_run(page->service, &page->plan)) {
        if (page->auto_open_log) page->drawer_open = true;
    } else if (chrome && ui) {
        app_chrome_notify(chrome, ui, "Fresh Install setup is already running.", CUI_TONE_INFO);
    }
}

void fresh_page_trigger_export(fresh_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    if (!page || !ui) return;
    char path[1024] = { 0 };
    if (!cui_app_file_dialog(NULL, &(cui_file_dialog_opts){
            .kind = CUI_FILE_SAVE,
            .title = "Export Fresh Install Plan",
            .filter_name = "JSON Plan (*.json)",
            .filter = "json",
            .default_name = page->last_captured_pc ? "my-pc-setup.json" : "winkit-fresh-install.json",
        }, path, sizeof path)) {
        return;
    }

    char *json = fresh_plan_to_json(&page->plan);
    if (!json) {
        if (chrome) app_chrome_notify(chrome, ui, "Could not serialize Fresh Install plan.", CUI_TONE_DANGER);
        return;
    }
    bool ok = tweak_write_utf8_file(path, json);
    free(json);
    if (chrome) {
        app_chrome_notify(chrome, ui,
                          ok ? "Fresh Install plan exported." : "Could not write plan file.",
                          ok ? CUI_TONE_SUCCESS : CUI_TONE_DANGER);
    }
}

static void trigger_import_plan(fresh_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    if (!page || !ui) return;
    char path[1024] = { 0 };
    if (!cui_app_file_dialog(NULL, &(cui_file_dialog_opts){
            .kind = CUI_FILE_OPEN,
            .title = "Import Fresh Install Plan",
            .filter_name = "JSON Plan (*.json)",
            .filter = "json",
        }, path, sizeof path)) {
        return;
    }

    char *json = tweak_read_utf8_file(path);
    if (!json) {
        if (chrome) app_chrome_notify(chrome, ui, "Could not read plan file.", CUI_TONE_DANGER);
        return;
    }

    fresh_plan imported = page->plan;
    size_t matched = 0;
    bool ok = fresh_plan_from_json(json, &imported, &matched);
    free(json);

    if (ok) {
        page->plan = imported;
        page->last_captured_pc = false;
        if (chrome) {
            char msg[144];
            snprintf(msg, sizeof msg,
                     "Imported Fresh Install plan (%zu %s selected). Review and click Run Setup.",
                     matched, matched == 1 ? "package" : "packages");
            app_chrome_notify(chrome, ui, msg, CUI_TONE_SUCCESS);
        }
    } else if (chrome) {
        app_chrome_notify(chrome, ui, "Invalid Fresh Install plan JSON.", CUI_TONE_DANGER);
    }
}

static void apply_capture_this_pc(fresh_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    if (!page) return;
    size_t total_pkgs = fresh_plan_capture_from_system(&page->plan,
                                                       &page->installed_apps,
                                                       page->tweak_states,
                                                       page->tweak_state_count);
    page->last_captured_pc = true;

    size_t rts = fresh_plan_count_selected_runtimes(&page->plan);
    size_t extra = page->plan.extra_app_count;
    size_t pop_apps = fresh_plan_count_selected_apps(&page->plan) - extra;
    size_t preset_count = 0;
    if (page->plan.tweak_presets & TWEAK_PRESET_RECOMMENDED) preset_count++;
    if (page->plan.tweak_presets & TWEAK_PRESET_PRIVACY) preset_count++;
    if (page->plan.tweak_presets & TWEAK_PRESET_GAMING) preset_count++;
    if (page->plan.tweak_presets & TWEAK_PRESET_MINIMAL) preset_count++;

    if (chrome && ui) {
        char msg[240];
        if (total_pkgs > 0 || preset_count > 0) {
            snprintf(msg, sizeof msg,
                     "Captured this PC: %zu runtime%s, %zu popular app%s, %zu custom WinGet app%s, %zu tweak preset%s. Press Ctrl+S to export my-pc-setup.json.",
                     rts, rts == 1 ? "" : "s",
                     pop_apps, pop_apps == 1 ? "" : "s",
                     extra, extra == 1 ? "" : "s",
                     preset_count, preset_count == 1 ? "" : "s");
            app_chrome_notify(chrome, ui, msg, CUI_TONE_SUCCESS);
        } else {
            app_chrome_notify(chrome, ui,
                              "Captured this PC: no WinGet packages or tweak presets matched yet.",
                              CUI_TONE_INFO);
        }
    }
}

void fresh_page_trigger_capture(fresh_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    if (!page) return;
    if (page->status.run_active) {
        if (chrome && ui) {
            app_chrome_notify(chrome, ui,
                              "Wait for the active setup run to finish before capturing.",
                              CUI_TONE_WARNING);
        }
        return;
    }

    if (page->status.winget_scan_loaded && page->status.tweak_scan_loaded &&
        !page->status.winget_scan_busy && !page->status.tweak_scan_busy) {
        page->pending_capture_pc = false;
        apply_capture_this_pc(page, ui, chrome);
        return;
    }

    page->pending_capture_pc = true;
    if (!page->status.scan_busy && page->service) {
        fresh_service_request_scan(page->service);
    }
    if (chrome && ui) {
        app_chrome_notify(chrome, ui,
                          "Scanning installed apps and tweaks to capture this PC…",
                          CUI_TONE_INFO);
    }
}

/* ---------------- Service Sync ---------------- */

static void sync_service_state(fresh_page_state *page, cui_ctx *ui, app_chrome *chrome,
                               bool start_if_needed) {
    if (!page || !page->service) return;

    if (start_if_needed && !page->initial_scan_started && !page->screenshot_mode) {
        page->initial_scan_started = true;
        fresh_service_request_scan(page->service);
    }

    fresh_service_get_status(page->service, &page->status);

    if (page->status.readiness_generation != page->synced_readiness_gen) {
        page->synced_readiness_gen = page->status.readiness_generation;
        page->tweak_state_count =
            fresh_service_copy_tweak_states(page->service, page->tweak_states, TWEAK_MAX_ITEMS);
        fresh_service_copy_bloat_apps(page->service, &page->bloat_apps);
        fresh_service_copy_installed_apps(page->service, &page->installed_apps);
        fresh_service_copy_updates(page->service, &page->updates);
    }

    if (page->pending_capture_pc && !page->status.run_active) {
        if (page->status.winget_scan_loaded && page->status.tweak_scan_loaded &&
            !page->status.winget_scan_busy && !page->status.tweak_scan_busy) {
            page->pending_capture_pc = false;
            apply_capture_this_pc(page, ui, chrome);
        } else if (!page->status.scan_busy && !page->screenshot_mode) {
            fresh_service_request_scan(page->service);
        }
    }

    if (page->status.run_generation != page->synced_run_gen) {
        page->synced_run_gen = page->status.run_generation;
        fresh_service_copy_steps(page->service, page->steps, FRESH_STEP_COUNT);
    }

    char chunk[4096];
    for (int iter = 0; iter < 16; ++iter) {
        size_t got = fresh_service_drain_output(page->service, chunk, sizeof chunk);
        if (got == 0) break;
        if (page->term_text && page->term_lines) {
            cui_terminal_write(&page->term, chunk, (int)got);
            page->has_term_output = true;
        }
    }

    fresh_run_event ev;
    while (fresh_service_pop_event(page->service, &ev)) {
        if (ev.changed_bloat) page->pending_refresh_bloat = true;
        if (ev.changed_tweaks) page->pending_refresh_tweaks = true;
        if (ev.changed_apps) page->pending_refresh_apps = true;
        if (ev.explorer_restart_needed) page->explorer_banner_dismissed = false;
        if (ev.reboot_needed) page->reboot_banner_dismissed = false;

        if (chrome && ui) {
            cui_tone tone = ev.cancelled ? CUI_TONE_WARNING
                          : (ev.had_errors ? CUI_TONE_WARNING : CUI_TONE_SUCCESS);
            app_chrome_notify(chrome, ui, ev.summary, tone);
        }
    }

    if (page->icons && ui) {
        app_icons_poll(page->icons, ui);
    }

    if (ui && fresh_service_is_busy(page->service)) {
        cui_request_wakeup(ui, 0.08f);
    }
}

/* ---------------- Lifecycle ---------------- */

void fresh_page_init(fresh_page_state *page, bool screenshot_mode, const char *backup_dir) {
    if (!page) return;
    memset(page, 0, sizeof *page);
    page->screenshot_mode = screenshot_mode;
    page->auto_open_log = true;
    page->app_filter_mode = FRESH_APP_FILTER_ALL;

    fresh_plan_init_default(&page->plan);
    bloat_app_list_init(&page->bloat_apps);
    winget_package_list_init(&page->installed_apps);
    winget_package_list_init(&page->updates);

    page->term_text = malloc(FRESH_TERM_TEXT_CAP);
    page->term_lines = malloc(FRESH_TERM_LINE_CAP * sizeof *page->term_lines);
    if (page->term_text && page->term_lines) {
        cui_terminal_init(&page->term, page->term_text, FRESH_TERM_TEXT_CAP,
                          page->term_lines, FRESH_TERM_LINE_CAP);
        cui_terminal_printf(&page->term,
                            "\x1b[2mReady. Restore Point, bloat removal, Windows tweaks, and WinGet install logs stream here.\x1b[0m\n");
    }

    page->service = fresh_service_create(backup_dir);
    if (page->service) {
        fresh_service_get_status(page->service, &page->status);
        page->synced_readiness_gen = page->status.readiness_generation;
        page->synced_run_gen = page->status.run_generation;
        fresh_service_copy_steps(page->service, page->steps, FRESH_STEP_COUNT);
    }
}

void fresh_page_set_navigator(fresh_page_state *page, fresh_navigate_fn fn, void *user) {
    if (!page) return;
    page->navigate_fn = fn;
    page->navigate_user = user;
}

void fresh_page_set_icon_cache(fresh_page_state *page, app_icon_cache *icons) {
    if (!page) return;
    page->icons = icons;
}

void fresh_page_set_winget_service(fresh_page_state *page, winget_service *shared_winget) {
    if (!page || !page->service) return;
    fresh_service_set_shared_winget(page->service, shared_winget);
}

void fresh_page_shutdown(fresh_page_state *page) {
    if (!page) return;
    if (page->service) {
        fresh_service_destroy(page->service);
        page->service = NULL;
    }
    bloat_app_list_free(&page->bloat_apps);
    winget_package_list_free(&page->installed_apps);
    winget_package_list_free(&page->updates);
    free(page->term_text);
    free(page->term_lines);
    page->term_text = NULL;
    page->term_lines = NULL;
}

void fresh_page_tick_background(fresh_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    sync_service_state(page, ui, chrome, false);
}

void fresh_page_focus_search(fresh_page_state *page) {
    if (!page) return;
    page->plan.install_apps = true;
    page->focus_search_pending = true;
}

bool fresh_page_consume_changes(fresh_page_state *page,
                                bool *bloat_out, bool *tweaks_out, bool *apps_out) {
    if (!page) return false;
    bool any = page->pending_refresh_bloat || page->pending_refresh_tweaks || page->pending_refresh_apps;
    if (bloat_out) *bloat_out = page->pending_refresh_bloat;
    if (tweaks_out) *tweaks_out = page->pending_refresh_tweaks;
    if (apps_out) *apps_out = page->pending_refresh_apps;
    page->pending_refresh_bloat = false;
    page->pending_refresh_tweaks = false;
    page->pending_refresh_apps = false;
    return any;
}

const char *fresh_page_sidebar_badge(fresh_page_state *page) {
    if (!page) return NULL;
    if (page->status.run_active) {
        size_t cur = page->status.steps_done + 1;
        if (cur > page->status.steps_planned && page->status.steps_planned > 0) {
            cur = page->status.steps_planned;
        }
        snprintf(page->badge_buf, sizeof page->badge_buf, "%zu/%zu",
                 cur, page->status.steps_planned > 0 ? page->status.steps_planned : (size_t)1);
        return page->badge_buf;
    }
    if (page->status.reboot_recommended && !page->reboot_banner_dismissed) {
        snprintf(page->badge_buf, sizeof page->badge_buf, "Reboot");
        return page->badge_buf;
    }
    return NULL;
}

/* ---------------- Tweaks Preview Sheet ---------------- */

static void draw_tweaks_preview_sheet(fresh_page_state *page, cui_ctx *ui, bool narrow) {
    if (!page->preview_tweaks_open) return;
    float sheet_w = narrow ? 320.0f : 460.0f;

    cui_sheet(ui, "Included Windows Tweaks", &page->preview_tweaks_open,
              .side = CUI_SIDE_RIGHT, .size = sheet_w,
              .description = "Tweaks matched by the selected Fresh Install presets.") {
        cui_id_scope(ui, "fresh-tweaks-preview") {
            if (page->plan.tweak_presets == 0) {
                cui_empty_state(ui, "No tweak presets selected",
                                .icon = CUI_ICON_SLIDERS_HORIZONTAL,
                                .description = "Pick one or more presets (Recommended, Privacy, Gaming, Minimal).");
            } else {
                size_t total = tweak_catalog_count();
                cui_scroll(ui, .id = "fresh-tweaks-preview-scroll",
                           .width = CUI_FILL, .height = CUI_FILL, .gap = 8) {
                    for (size_t i = 0; i < total; ++i) {
                        const tweak_def *def = tweak_catalog_get(i);
                        if (!def || (def->presets & page->plan.tweak_presets) == 0) continue;

                        bool applied = (i < page->tweak_state_count &&
                                        page->tweak_states[i] == TWEAK_STATE_APPLIED);
                        bool blocked = def->needs_admin && !page->status.is_admin && !applied;

                        cui_push_id_int(ui, (int)i);
                        cui_card(ui, .pad = 10, .gap = 4) {
                            cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER, .wrap = true) {
                                cui_text(ui, def->name, .font = CUI_FONT_MEDIUM, .size = 12.5f);
                                cui_spacer(ui);
                                if (applied) {
                                    cui_badge(ui, "Applied", .tone = CUI_TONE_SUCCESS, .size = CUI_SIZE_SM);
                                } else if (blocked) {
                                    cui_badge(ui, "Needs Admin", .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
                                } else {
                                    cui_badge(ui, "Will Apply", .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
                                }
                            }
                            cui_text(ui, def->description, .size = 11.5f, .color = CUI_COLOR_TEXT_SECONDARY);
                            cui_row(ui, .gap = 6, .wrap = true) {
                                cui_badge(ui, tweak_category_label(def->category),
                                          .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                                if (def->risk == TWEAK_RISK_ADVANCED) {
                                    cui_badge(ui, "Advanced", .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
                                }
                                if (def->needs_explorer_restart) {
                                    cui_badge(ui, "Explorer Restart", .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                                }
                                if (def->needs_reboot) {
                                    cui_badge(ui, "Reboot", .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                                }
                            }
                        }
                        cui_pop_id(ui);
                    }
                }
            }
        }
    }
}

/* ---------------- Progress Card & Banners ---------------- */

static void draw_banners(fresh_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    if (!page->status.is_admin && !page->admin_banner_dismissed) {
        cui_card(ui, .pad = 10, .gap = 8, .bg = CUI_COLOR_SURFACE_MUTED) {
            cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = narrow) {
                cui_icon(ui, CUI_ICON_SHIELD, 16, CUI_COLOR_WARNING);
                cui_text(ui,
                         "Running as Standard User — elevate to Administrator for System Restore Points, all-user bloat removal, and system-wide tweaks.",
                         .size = 12, .width = CUI_FILL);
                cui_row(ui, .gap = 6, .align = CUI_ALIGN_CENTER) {
                    if (cui_button(ui, "Elevate", .icon = CUI_ICON_SHIELD,
                                   .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                                   .disabled = page->status.run_active)) {
                        app_chrome_relaunch_as_admin(chrome, ui, "fresh-install");
                    }
                    if (cui_icon_button(ui, CUI_ICON_X, .size = CUI_SIZE_SM,
                                        .tooltip = "Dismiss")) {
                        page->admin_banner_dismissed = true;
                    }
                }
            }
        }
    }

    if (page->status.explorer_restart_recommended && !page->explorer_banner_dismissed) {
        cui_card(ui, .pad = 10, .gap = 8, .bg = CUI_COLOR_SURFACE_MUTED) {
            cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = narrow) {
                cui_icon(ui, CUI_ICON_REFRESH_CW, 15, CUI_COLOR_INFO);
                cui_text(ui, "Some UI & taskbar tweaks require restarting Windows Explorer to take effect.",
                         .size = 12, .width = CUI_FILL);
                cui_row(ui, .gap = 6, .align = CUI_ALIGN_CENTER) {
                    if (cui_button(ui, "Restart Explorer", .icon = CUI_ICON_REFRESH_CW,
                                   .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                                   .disabled = page->status.run_active)) {
                        if (fresh_service_restart_explorer(page->service) && chrome) {
                            app_chrome_notify(chrome, ui, "Windows Explorer restarted.", CUI_TONE_SUCCESS);
                        }
                    }
                    if (cui_icon_button(ui, CUI_ICON_X, .size = CUI_SIZE_SM, .tooltip = "Dismiss")) {
                        page->explorer_banner_dismissed = true;
                    }
                }
            }
        }
    }

    if (page->status.reboot_recommended && !page->reboot_banner_dismissed) {
        cui_card(ui, .pad = 10, .gap = 8, .bg = CUI_COLOR_SURFACE_MUTED) {
            cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = narrow) {
                cui_icon(ui, CUI_ICON_TRIANGLE_ALERT, 15, CUI_COLOR_WARNING);
                cui_text(ui, "A Windows restart is recommended to finish applying system tweaks and runtimes.",
                         .size = 12, .width = CUI_FILL);
                if (cui_icon_button(ui, CUI_ICON_X, .size = CUI_SIZE_SM, .tooltip = "Dismiss")) {
                    page->reboot_banner_dismissed = true;
                }
            }
        }
    }
}

static void draw_run_progress_card(fresh_page_state *page, cui_ctx *ui, bool narrow) {
    if (!page->status.run_active && !page->status.run_completed) return;

    bool running = page->status.run_active;
    cui_card(ui, .pad = 12, .gap = 10, .selected = running) {
        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
            if (running) {
                cui_spinner(ui, 15);
                cui_text(ui, page->status.run_cancelling ? "Cancelling Fresh Install Setup…" : "Running Fresh Install Setup…",
                         .font = CUI_FONT_MEDIUM, .size = 13.5f);
            } else if (page->status.run_cancelled) {
                cui_icon(ui, CUI_ICON_TRIANGLE_ALERT, 16, CUI_COLOR_WARNING);
                cui_text(ui, "Fresh Install Setup Cancelled", .font = CUI_FONT_MEDIUM, .size = 13.5f);
                cui_badge(ui, "Cancelled", .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
            } else if (page->status.steps_failed > 0) {
                cui_icon(ui, CUI_ICON_CIRCLE_ALERT, 16, CUI_COLOR_WARNING);
                cui_text(ui, "Fresh Install Completed with Warnings", .font = CUI_FONT_MEDIUM, .size = 13.5f);
                cui_badge(ui, "Check Log", .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
            } else {
                cui_icon(ui, CUI_ICON_CIRCLE_CHECK, 16, CUI_COLOR_SUCCESS);
                cui_text(ui, "Fresh Install Setup Complete", .font = CUI_FONT_MEDIUM, .size = 13.5f);
                cui_badge(ui, "Done", .tone = CUI_TONE_SUCCESS, .size = CUI_SIZE_SM);
            }

            cui_spacer(ui);

            if (!page->drawer_open) {
                if (cui_button(ui, "Show Log", .icon = CUI_ICON_TERMINAL,
                               .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM)) {
                    page->drawer_open = true;
                }
            }
            if (running) {
                if (cui_button(ui, "Cancel", .icon = CUI_ICON_SQUARE,
                               .variant = CUI_BUTTON_DANGER, .size = CUI_SIZE_SM,
                               .disabled = page->status.run_cancelling)) {
                    fresh_service_cancel_run(page->service);
                }
            } else {
                if (cui_button(ui, "Dismiss", .icon = CUI_ICON_X,
                               .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM)) {
                    fresh_service_reset_run_state(page->service);
                }
            }
        }

        cui_progress(ui, page->status.progress,
                     .tone = page->status.run_cancelled ? CUI_TONE_WARNING
                           : (page->status.steps_failed > 0 ? CUI_TONE_WARNING
                              : (running ? CUI_TONE_ACCENT : CUI_TONE_SUCCESS)),
                     .height = 6,
                     .show_value = true,
                     .width = CUI_FILL);

        cui_column(ui, .width = CUI_FILL, .gap = 4) {
            for (int i = 0; i < FRESH_STEP_COUNT; ++i) {
                const fresh_step_progress *sp = &page->steps[i];
                if (!sp->planned) continue;
                cui_push_id_int(ui, i);
                cui_row(ui, .width = CUI_FILL, .pad_x = 8, .pad_y = 5, .gap = 8,
                        .radius = 6, .bg = CUI_COLOR_SURFACE_MUTED,
                        .align = CUI_ALIGN_CENTER, .wrap = narrow) {
                    if (sp->status == FRESH_STEP_RUNNING) {
                        cui_spinner(ui, 13);
                    } else {
                        const char *ic = CUI_ICON_CLOCK;
                        cui_color col = CUI_COLOR_TEXT_MUTED;
                        if (sp->status == FRESH_STEP_SUCCEEDED) { ic = CUI_ICON_CIRCLE_CHECK; col = CUI_COLOR_SUCCESS; }
                        else if (sp->status == FRESH_STEP_SKIPPED) { ic = CUI_ICON_CHECK; col = CUI_COLOR_TEXT_SECONDARY; }
                        else if (sp->status == FRESH_STEP_PARTIAL || sp->status == FRESH_STEP_CANCELLED) { ic = CUI_ICON_TRIANGLE_ALERT; col = CUI_COLOR_WARNING; }
                        else if (sp->status == FRESH_STEP_FAILED) { ic = CUI_ICON_CIRCLE_X; col = CUI_COLOR_DANGER; }
                        cui_icon(ui, ic, 14, col);
                    }
                    cui_text(ui, fresh_step_label(sp->id), .font = CUI_FONT_MEDIUM, .size = 12);
                    if (sp->detail[0]) {
                        cui_text(ui, sp->detail, .size = 11.5f, .color = CUI_COLOR_TEXT_SECONDARY,
                                 .nowrap = !narrow, .width = CUI_FILL);
                    } else {
                        cui_spacer(ui);
                    }
                    cui_badge(ui, fresh_step_status_label(sp->status),
                              .tone = step_status_tone(sp->status), .size = CUI_SIZE_SM);
                }
                cui_pop_id(ui);
            }
        }
    }
}

/* ---------------- Profile Picker & Step Cards ---------------- */

static void draw_profile_section(fresh_page_state *page, cui_ctx *ui, bool narrow) {
    cui_choice choices[FRESH_PROFILE_COUNT];
    for (int i = 0; i < FRESH_PROFILE_COUNT; ++i) {
        const fresh_profile_info *info = fresh_profile_meta((fresh_profile_id)i);
        choices[i] = (cui_choice){
            .title = info->title,
            .description = info->description,
            .icon = info->icon,
            .badge = info->badge,
        };
    }

    int selected_idx = (page->plan.profile >= 0 && page->plan.profile < FRESH_PROFILE_COUNT)
        ? (int)page->plan.profile : -1;

    cui_column(ui, .width = CUI_FILL, .gap = 8) {
        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
            cui_icon(ui, CUI_ICON_ROCKET, 16, CUI_COLOR_ACCENT);
            cui_text(ui, "Setup Profile", .font = CUI_FONT_MEDIUM, .size = 14);
            if (selected_idx < 0) {
                cui_badge(ui, "Custom", .tone = CUI_TONE_VIOLET, .size = CUI_SIZE_SM);
            }
            cui_spacer(ui);
            if (cui_button(ui, "Clear All", .icon = CUI_ICON_X,
                           .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                           .tooltip = "Uncheck all steps to build a custom Fresh Install checklist")) {
                fresh_plan_clear(&page->plan);
            }
        }

        if (cui_radio_cards(ui, "fresh-profile-cards", choices, FRESH_PROFILE_COUNT,
                            &selected_idx, .columns = narrow ? 1 : 2)) {
            if (selected_idx >= 0 && selected_idx < FRESH_PROFILE_COUNT) {
                fresh_plan_apply_profile(&page->plan, (fresh_profile_id)selected_idx);
                page->last_captured_pc = false;
            }
        }
    }
}

static void draw_step1_restore_point(fresh_page_state *page, cui_ctx *ui) {
    cui_card(ui, .pad = 12, .gap = 8) {
        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
            draw_step_number_pill(ui, 1, page->plan.create_restore_point);
            cui_icon(ui, CUI_ICON_HISTORY, 15, CUI_COLOR_ACCENT);
            cui_text(ui, "Safety Backup", .font = CUI_FONT_MEDIUM, .size = 13.5f);
            if (page->plan.create_restore_point) {
                if (page->status.is_admin) {
                    cui_badge(ui, "Ready", .tone = CUI_TONE_SUCCESS, .size = CUI_SIZE_SM);
                } else {
                    cui_badge(ui, "Needs Admin", .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
                }
            } else {
                cui_badge(ui, "Skipped", .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
            }
            cui_spacer(ui);
            if (cui_switch(ui, "##fresh-rp-toggle", &page->plan.create_restore_point)) {
                refresh_detected_profile(page);
            }
        }
        cui_text(ui, "Creates a Windows System Restore Point (\"WinKit Fresh Install Setup\") before removing bloat or changing Registry settings.",
                 .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
    }
}

static void draw_step2_bloat(fresh_page_state *page, cui_ctx *ui) {
    size_t matched = fresh_plan_count_matching_bloat(page->plan.bloat_presets, &page->bloat_apps);
    bool enabled = page->plan.remove_bloat;

    cui_card(ui, .pad = 12, .gap = 10) {
        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
            draw_step_number_pill(ui, 2, enabled && page->plan.bloat_presets != 0);
            cui_icon(ui, CUI_ICON_TRASH_2, 15, CUI_COLOR_ACCENT);
            cui_text(ui, "Remove Preinstalled Bloatware", .font = CUI_FONT_MEDIUM, .size = 13.5f);

            if (page->status.bloat_scan_busy) {
                cui_spinner(ui, 12);
                cui_text(ui, "Scanning…", .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED);
            } else if (page->status.bloat_scan_loaded) {
                if (!enabled || page->plan.bloat_presets == 0) {
                    cui_badge(ui, "Off", .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                } else if (matched == 0) {
                    cui_badge(ui, "Clean (0 found)", .tone = CUI_TONE_SUCCESS, .size = CUI_SIZE_SM);
                } else {
                    char lbl[48];
                    snprintf(lbl, sizeof lbl, "%zu %s to remove", matched, matched == 1 ? "app" : "apps");
                    cui_badge(ui, lbl, .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
                }
            }

            cui_spacer(ui);

            if (page->navigate_fn) {
                if (cui_button(ui, "Open Tweak###fresh-bloat-open-tweak", .icon = CUI_ICON_ARROW_UP_RIGHT,
                               .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM)) {
                    navigate_to(page, ui, "tweak");
                }
            }
            if (cui_switch(ui, "##fresh-bloat-toggle", &page->plan.remove_bloat)) {
                if (page->plan.remove_bloat && page->plan.bloat_presets == 0) {
                    page->plan.bloat_presets = BLOAT_PRESET_DEFAULT;
                }
                refresh_detected_profile(page);
            }
        }

        if (enabled) {
            bool def_on  = (page->plan.bloat_presets & BLOAT_PRESET_DEFAULT) != 0;
            bool oem_on  = (page->plan.bloat_presets & BLOAT_PRESET_OEM) != 0;
            bool xbox_on = (page->plan.bloat_presets & BLOAT_PRESET_XBOX) != 0;

            char def_lbl[64], oem_lbl[64], xbox_lbl[64];
            if (page->status.bloat_scan_loaded) {
                snprintf(def_lbl, sizeof def_lbl, "Default Bloat (%zu)", page->status.bloat_default_count);
                snprintf(oem_lbl, sizeof oem_lbl, "OEM Bloat (%zu)", page->status.bloat_oem_count);
                snprintf(xbox_lbl, sizeof xbox_lbl, "Xbox Apps (%zu)", page->status.bloat_xbox_count);
            } else {
                snprintf(def_lbl, sizeof def_lbl, "Default Bloat");
                snprintf(oem_lbl, sizeof oem_lbl, "OEM Bloat");
                snprintf(xbox_lbl, sizeof xbox_lbl, "Xbox Apps");
            }

            cui_row(ui, .width = CUI_FILL, .gap = 14, .wrap = true, .align = CUI_ALIGN_CENTER) {
                if (cui_checkbox(ui, def_lbl, &def_on,
                                 .description = "Safe Microsoft promos, Bing apps, and sponsored titles")) {
                    if (def_on) page->plan.bloat_presets |= BLOAT_PRESET_DEFAULT;
                    else page->plan.bloat_presets &= ~BLOAT_PRESET_DEFAULT;
                    refresh_detected_profile(page);
                }
                if (cui_checkbox(ui, oem_lbl, &oem_on,
                                 .description = "Vendor utilities (ASUS, Dell, HP, Lenovo, MSI, Acer)")) {
                    if (oem_on) page->plan.bloat_presets |= BLOAT_PRESET_OEM;
                    else page->plan.bloat_presets &= ~BLOAT_PRESET_OEM;
                    refresh_detected_profile(page);
                }
                if (cui_checkbox(ui, xbox_lbl, &xbox_on,
                                 .description = "Xbox GamingApp and Game Bar (keep enabled for Game Pass)")) {
                    if (xbox_on) page->plan.bloat_presets |= BLOAT_PRESET_XBOX;
                    else page->plan.bloat_presets &= ~BLOAT_PRESET_XBOX;
                    refresh_detected_profile(page);
                }
            }

            cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
                if (cui_checkbox(ui, "Deprovision for all users (prevents reinstallation for new accounts)",
                                 &page->plan.deprovision_bloat,
                                 .disabled = !page->status.is_admin)) {
                    refresh_detected_profile(page);
                }
                if (!page->status.is_admin) {
                    cui_badge(ui, "Admin only", .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                }
            }
        }
    }
}

static void draw_step3_tweaks(fresh_page_state *page, cui_ctx *ui) {
    bool enabled = page->plan.apply_tweaks;
    size_t already = 0, admin_skip = 0;
    size_t to_apply = fresh_plan_count_matching_tweaks(page->plan.tweak_presets,
                                                       page->tweak_states,
                                                       page->tweak_state_count,
                                                       page->status.is_admin,
                                                       &already, &admin_skip);

    cui_card(ui, .pad = 12, .gap = 10) {
        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
            draw_step_number_pill(ui, 3, enabled && page->plan.tweak_presets != 0);
            cui_icon(ui, CUI_ICON_SLIDERS_HORIZONTAL, 15, CUI_COLOR_ACCENT);
            cui_text(ui, "Apply Windows Tweaks", .font = CUI_FONT_MEDIUM, .size = 13.5f);

            if (page->status.tweak_scan_busy) {
                cui_spinner(ui, 12);
                cui_text(ui, "Checking…", .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED);
            } else if (!enabled || page->plan.tweak_presets == 0) {
                cui_badge(ui, "Off", .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
            } else if (to_apply == 0 && admin_skip == 0) {
                cui_badge(ui, "Already applied", .tone = CUI_TONE_SUCCESS, .size = CUI_SIZE_SM);
            } else {
                char lbl[48];
                snprintf(lbl, sizeof lbl, "%zu to apply", to_apply);
                cui_badge(ui, lbl, .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
            }

            cui_spacer(ui);

            if (enabled && page->plan.tweak_presets != 0) {
                if (cui_button(ui, "Preview", .icon = CUI_ICON_EYE,
                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                               .tooltip = "Inspect every tweak included in the selected presets")) {
                    page->preview_tweaks_open = true;
                }
            }
            if (page->navigate_fn) {
                if (cui_button(ui, "Open Tweak", .icon = CUI_ICON_ARROW_UP_RIGHT,
                               .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM)) {
                    navigate_to(page, ui, "tweak");
                }
            }
            if (cui_switch(ui, "##fresh-tweak-toggle", &page->plan.apply_tweaks)) {
                if (page->plan.apply_tweaks && page->plan.tweak_presets == 0) {
                    page->plan.tweak_presets = TWEAK_PRESET_RECOMMENDED;
                }
                refresh_detected_profile(page);
            }
        }

        if (enabled) {
            bool rec_on = (page->plan.tweak_presets & TWEAK_PRESET_RECOMMENDED) != 0;
            bool pri_on = (page->plan.tweak_presets & TWEAK_PRESET_PRIVACY) != 0;
            bool gam_on = (page->plan.tweak_presets & TWEAK_PRESET_GAMING) != 0;
            bool min_on = (page->plan.tweak_presets & TWEAK_PRESET_MINIMAL) != 0;

            cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
                if (cui_chip(ui, "Recommended", &rec_on, .icon = CUI_ICON_SPARKLES)) {
                    if (rec_on) page->plan.tweak_presets |= TWEAK_PRESET_RECOMMENDED;
                    else page->plan.tweak_presets &= ~TWEAK_PRESET_RECOMMENDED;
                    refresh_detected_profile(page);
                }
                if (cui_chip(ui, "Privacy", &pri_on, .icon = CUI_ICON_SHIELD)) {
                    if (pri_on) page->plan.tweak_presets |= TWEAK_PRESET_PRIVACY;
                    else page->plan.tweak_presets &= ~TWEAK_PRESET_PRIVACY;
                    refresh_detected_profile(page);
                }
                if (cui_chip(ui, "Gaming", &gam_on, .icon = CUI_ICON_ROCKET)) {
                    if (gam_on) page->plan.tweak_presets |= TWEAK_PRESET_GAMING;
                    else page->plan.tweak_presets &= ~TWEAK_PRESET_GAMING;
                    refresh_detected_profile(page);
                }
                if (cui_chip(ui, "Minimal", &min_on, .icon = CUI_ICON_SLIDERS_HORIZONTAL)) {
                    if (min_on) page->plan.tweak_presets |= TWEAK_PRESET_MINIMAL;
                    else page->plan.tweak_presets &= ~TWEAK_PRESET_MINIMAL;
                    refresh_detected_profile(page);
                }
            }

            char note[220];
            if (page->plan.tweak_presets == 0) {
                snprintf(note, sizeof note, "Select at least one tweak preset above.");
            } else if (admin_skip > 0) {
                snprintf(note, sizeof note,
                         "%zu to apply · %zu already applied · %zu system-wide tweaks skipped without Admin. Backup saved automatically to tweak-backup.json.",
                         to_apply, already, admin_skip);
            } else {
                snprintf(note, sizeof note,
                         "%zu to apply · %zu already applied. Pre-change backup is saved automatically to tweak-backup.json so you can revert anytime.",
                         to_apply, already);
            }
            cui_text(ui, note, .size = 11.5f,
                     .color = admin_skip > 0 ? CUI_COLOR_WARNING : CUI_COLOR_TEXT_SECONDARY);
        }
    }
}

static void draw_step4_runtimes(fresh_page_state *page, cui_ctx *ui) {
    bool enabled = page->plan.install_runtimes;
    size_t rt_need = 0, rt_inst = 0;
    fresh_plan_count_pending_packages(&page->plan, &page->installed_apps,
                                      &rt_need, &rt_inst, NULL, NULL);
    size_t rt_sel = fresh_plan_count_selected_runtimes(&page->plan);

    cui_card(ui, .pad = 12, .gap = 10) {
        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
            draw_step_number_pill(ui, 4, enabled && rt_sel > 0);
            cui_icon(ui, CUI_ICON_LAYERS, 15, CUI_COLOR_ACCENT);
            cui_text(ui, "Essential Runtimes", .font = CUI_FONT_MEDIUM, .size = 13.5f);

            if (page->status.winget_scan_busy) {
                cui_spinner(ui, 12);
                cui_text(ui, "Checking WinGet…", .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED);
            } else if (page->status.winget_avail == WINGET_AVAIL_UNAVAILABLE) {
                cui_badge(ui, "WinGet Unavailable", .tone = CUI_TONE_DANGER, .size = CUI_SIZE_SM);
            } else if (!enabled || rt_sel == 0) {
                cui_badge(ui, "Off", .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
            } else if (rt_need == 0 && rt_inst > 0) {
                cui_badge(ui, "All installed", .tone = CUI_TONE_SUCCESS, .size = CUI_SIZE_SM);
            } else {
                char lbl[64];
                if (rt_inst > 0) {
                    snprintf(lbl, sizeof lbl, "%zu to install (%zu installed)", rt_need, rt_inst);
                } else {
                    snprintf(lbl, sizeof lbl, "%zu selected", rt_sel);
                }
                cui_badge(ui, lbl, .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
            }

            cui_spacer(ui);
            if (cui_switch(ui, "##fresh-rt-toggle", &page->plan.install_runtimes)) {
                refresh_detected_profile(page);
            }
        }

        if (enabled) {
            size_t rt_count = fresh_runtime_count();
            if (rt_count > FRESH_MAX_RUNTIMES) rt_count = FRESH_MAX_RUNTIMES;

            cui_box(ui, .dir = CUI_GRID, .columns = 3, .min_column_width = 250.0f,
                    .gap = 8, .width = CUI_FILL) {
                for (size_t i = 0; i < rt_count; ++i) {
                    const fresh_runtime_entry *rt = fresh_runtime_get(i);
                    if (!rt) continue;
                    const winget_package *inst = find_installed_pkg(&page->installed_apps, rt->id);
                    bool sel = page->plan.selected_runtimes[i];

                    cui_push_id(ui, rt->id);
                    bool clicked = cui_card_begin(ui, &(cui_card_opts){
                        .id = rt->id,
                        .pad = 10.0f,
                        .gap = 6.0f,
                        .radius = 10.0f,
                        .hoverable = true,
                        .selected = sel,
                    });
                    cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                        draw_package_icon(page, ui, rt->id, rt->name,
                                          inst ? inst->version : NULL,
                                          rt->source, rt->homepage_url,
                                          rt->icon ? rt->icon : CUI_ICON_LAYERS, 28.0f);
                        cui_column(ui, .width = CUI_FILL, .gap = 1) {
                            cui_text(ui, rt->name, .font = CUI_FONT_MEDIUM, .size = 12.5f,
                                     .nowrap = true, .width = CUI_FILL);
                            cui_row(ui, .gap = 6, .align = CUI_ALIGN_CENTER) {
                                cui_text(ui, "Runtime", .size = 11, .color = CUI_COLOR_TEXT_MUTED);
                                if (inst) {
                                    cui_badge(ui, "Installed", .tone = CUI_TONE_SUCCESS,
                                              .dot = true, .size = CUI_SIZE_SM);
                                }
                            }
                        }
                        cui_icon(ui, sel ? CUI_ICON_SQUARE_CHECK : CUI_ICON_SQUARE, 16,
                                 sel ? CUI_COLOR_ACCENT : CUI_COLOR_TEXT_MUTED);
                    }
                    cui_text(ui, rt->description, .size = 11.5f, .color = CUI_COLOR_TEXT_SECONDARY);
                    cui_card_end(ui);
                    if (clicked) {
                        page->plan.selected_runtimes[i] = !page->plan.selected_runtimes[i];
                        refresh_detected_profile(page);
                    }
                    cui_pop_id(ui);
                }
            }
        }
    }
}

static void draw_step5_apps(fresh_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    bool enabled = page->plan.install_apps;
    size_t app_need = 0, app_inst = 0;
    fresh_plan_count_pending_packages(&page->plan, &page->installed_apps,
                                      NULL, NULL, &app_need, &app_inst);
    size_t app_sel = fresh_plan_count_selected_apps(&page->plan);

    cui_card(ui, .pad = 12, .gap = 10) {
        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
            draw_step_number_pill(ui, 5, enabled && app_sel > 0);
            cui_icon(ui, CUI_ICON_PACKAGE, 15, CUI_COLOR_ACCENT);
            cui_text(ui, "Essential Apps", .font = CUI_FONT_MEDIUM, .size = 13.5f);

            if (page->status.winget_avail == WINGET_AVAIL_UNAVAILABLE) {
                cui_badge(ui, "WinGet Unavailable", .tone = CUI_TONE_DANGER, .size = CUI_SIZE_SM);
            } else if (!enabled || app_sel == 0) {
                cui_badge(ui, "None selected", .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
            } else if (app_need == 0 && app_inst > 0) {
                cui_badge(ui, "All installed", .tone = CUI_TONE_SUCCESS, .size = CUI_SIZE_SM);
            } else {
                char lbl[64];
                if (app_inst > 0) {
                    snprintf(lbl, sizeof lbl, "%zu to install (%zu installed)", app_need, app_inst);
                } else {
                    snprintf(lbl, sizeof lbl, "%zu selected", app_sel);
                }
                cui_badge(ui, lbl, .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
            }

            cui_spacer(ui);

            if (page->navigate_fn) {
                if (cui_button(ui, "Open Apps", .icon = CUI_ICON_ARROW_UP_RIGHT,
                               .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM)) {
                    navigate_to(page, ui, "apps");
                }
            }
            if (cui_switch(ui, "##fresh-apps-toggle", &page->plan.install_apps)) {
                refresh_detected_profile(page);
            }
        }

        if (enabled) {
            cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = narrow) {
                cui_box(ui, .width = CUI_FILL, .min_width = narrow ? 160.0f : 220.0f) {
                    cui_search(ui, "fresh-apps-search", page->app_search, sizeof page->app_search,
                               .placeholder = "Filter essential apps…", .width = CUI_FILL);
                    if (page->focus_search_pending) {
                        cui_set_focus(ui, cui_last_id(ui));
                        page->focus_search_pending = false;
                    }
                }
                if (cui_checkbox(ui, "Silent install", &page->plan.silent_winget)) {
                    /* silent_winget does not alter preset match */
                }
                if (app_sel > 0) {
                    if (cui_button(ui, "Clear Apps", .icon = CUI_ICON_X,
                                   .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM)) {
                        memset(page->plan.selected_apps, 0, sizeof page->plan.selected_apps);
                        fresh_plan_clear_extra_apps(&page->plan);
                        refresh_detected_profile(page);
                    }
                }
            }

            cui_row(ui, .width = CUI_FILL, .gap = 6, .wrap = true) {
                bool all_on = (page->app_filter_mode == FRESH_APP_FILTER_ALL);
                if (cui_chip(ui, "All", &all_on)) {
                    page->app_filter_mode = FRESH_APP_FILTER_ALL;
                }
                char sel_lbl[32];
                snprintf(sel_lbl, sizeof sel_lbl, "Selected (%zu)", app_sel);
                bool sel_on = (page->app_filter_mode == FRESH_APP_FILTER_SELECTED);
                if (cui_chip(ui, sel_lbl, &sel_on, .icon = CUI_ICON_CHECK)) {
                    page->app_filter_mode = sel_on ? FRESH_APP_FILTER_SELECTED : FRESH_APP_FILTER_ALL;
                }
                for (int c = 0; c < APPS_POPULAR_CAT_COUNT; ++c) {
                    const apps_popular_category_info *cinfo =
                        apps_popular_category_meta((apps_popular_category)c);
                    if (!cinfo) continue;
                    bool on = (page->app_filter_mode == c);
                    if (cui_chip(ui, cinfo->label, &on, .icon = cinfo->icon)) {
                        page->app_filter_mode = on ? c : FRESH_APP_FILTER_ALL;
                    }
                }
            }

            size_t total = apps_popular_count();
            if (total > FRESH_MAX_APPS) total = FRESH_MAX_APPS;
            size_t visible = 0;

            cui_box(ui, .dir = CUI_GRID, .columns = 3, .min_column_width = 240.0f,
                    .gap = 8, .width = CUI_FILL) {
                for (size_t i = 0; i < total; ++i) {
                    const apps_popular_entry *entry = apps_popular_get(i);
                    if (!entry) continue;

                    if (page->app_filter_mode == FRESH_APP_FILTER_SELECTED && !page->plan.selected_apps[i]) {
                        continue;
                    }
                    if (page->app_filter_mode >= 0 && (int)entry->category != page->app_filter_mode) {
                        continue;
                    }
                    if (page->app_search[0] &&
                        !winkit_str_contains_ci(entry->name, page->app_search) &&
                        !winkit_str_contains_ci(entry->id, page->app_search) &&
                        !winkit_str_contains_ci(entry->description, page->app_search)) {
                        continue;
                    }
                    visible++;

                    const winget_package *inst = find_installed_pkg(&page->installed_apps, entry->id);
                    const apps_popular_category_info *cinfo = apps_popular_category_meta(entry->category);
                    const char *cat_label = cinfo ? cinfo->label : "App";
                    const char *cat_icon = cinfo ? cinfo->icon : CUI_ICON_PACKAGE;
                    bool sel = page->plan.selected_apps[i];

                    cui_push_id(ui, entry->id);
                    bool clicked = cui_card_begin(ui, &(cui_card_opts){
                        .id = entry->id,
                        .pad = 10.0f,
                        .gap = 6.0f,
                        .radius = 10.0f,
                        .hoverable = true,
                        .selected = sel,
                    });
                    cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                        draw_package_icon(page, ui, entry->id, entry->name,
                                          inst ? inst->version : NULL,
                                          entry->source, entry->homepage_url,
                                          cat_icon, 28.0f);
                        cui_column(ui, .width = CUI_FILL, .gap = 1) {
                            cui_text(ui, entry->name, .font = CUI_FONT_MEDIUM, .size = 12.5f,
                                     .nowrap = true, .width = CUI_FILL);
                            cui_row(ui, .gap = 6, .align = CUI_ALIGN_CENTER) {
                                cui_text(ui, cat_label, .size = 11, .color = CUI_COLOR_TEXT_MUTED);
                                if (inst) {
                                    cui_badge(ui, "Installed", .tone = CUI_TONE_SUCCESS,
                                              .dot = true, .size = CUI_SIZE_SM);
                                }
                            }
                        }
                        cui_icon(ui, sel ? CUI_ICON_SQUARE_CHECK : CUI_ICON_SQUARE, 16,
                                 sel ? CUI_COLOR_ACCENT : CUI_COLOR_TEXT_MUTED);
                    }
                    cui_text(ui, entry->description, .size = 11.5f, .color = CUI_COLOR_TEXT_SECONDARY);
                    cui_card_end(ui);
                    if (clicked) {
                        page->plan.selected_apps[i] = !page->plan.selected_apps[i];
                        refresh_detected_profile(page);
                    }
                    cui_pop_id(ui);
                }
            }

            if (visible == 0) {
                cui_secondary(ui, "No apps match the current filter.");
            }

            /* Custom WinGet package IDs beyond the curated popular catalog */
            cui_separator(ui);
            cui_column(ui, .width = CUI_FILL, .gap = 8) {
                cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
                    cui_text(ui, "Custom WinGet Package IDs", .font = CUI_FONT_MEDIUM, .size = 12.5f);
                    if (page->plan.extra_app_count > 0) {
                        char ecnt[32];
                        snprintf(ecnt, sizeof ecnt, "%zu / %d",
                                 page->plan.extra_app_count, FRESH_MAX_EXTRA_APPS);
                        cui_badge(ui, ecnt, .tone = CUI_TONE_VIOLET, .size = CUI_SIZE_SM);
                    }
                    cui_spacer(ui);
                    if (page->plan.extra_app_count > 0) {
                        if (cui_button(ui, "Clear Custom", .icon = CUI_ICON_X,
                                       .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM)) {
                            fresh_plan_clear_extra_apps(&page->plan);
                            refresh_detected_profile(page);
                        }
                    }
                }

                cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
                    int add_flags = cui_input(ui, "fresh-custom-app-id",
                                              page->custom_app_id, sizeof page->custom_app_id,
                                              .placeholder = "Add custom WinGet ID (e.g. junegunn.fzf)…",
                                              .size = CUI_SIZE_SM, .width = CUI_FILL);
                    bool add_now = (add_flags & CUI_SUBMITTED) != 0;
                    if (cui_button(ui, "Add", .icon = CUI_ICON_PLUS,
                                   .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                                   .disabled = !page->custom_app_id[0] ||
                                               page->plan.extra_app_count >= FRESH_MAX_EXTRA_APPS)) {
                        add_now = true;
                    }
                    if (add_now && page->custom_app_id[0]) {
                        const char *p = page->custom_app_id;
                        while (*p == ' ' || *p == '\t') ++p;
                        char trimmed[WINGET_ID_MAX];
                        snprintf(trimmed, sizeof trimmed, "%s", p);
                        size_t tlen = strlen(trimmed);
                        while (tlen > 0 && (trimmed[tlen - 1] == ' ' || trimmed[tlen - 1] == '\t')) {
                            trimmed[--tlen] = '\0';
                        }
                        if (fresh_plan_add_extra_app(&page->plan, trimmed)) {
                            page->custom_app_id[0] = '\0';
                            refresh_detected_profile(page);
                        } else if (chrome) {
                            app_chrome_notify(chrome, ui,
                                              "Enter a valid WinGet package ID (limit 64 custom apps).",
                                              CUI_TONE_WARNING);
                        }
                    }
                }

                if (page->plan.extra_app_count > 0) {
                    int remove_idx = -1;
                    cui_row(ui, .width = CUI_FILL, .gap = 6, .wrap = true) {
                        size_t extra_n = page->plan.extra_app_count;
                        if (extra_n > FRESH_MAX_EXTRA_APPS) extra_n = FRESH_MAX_EXTRA_APPS;
                        for (size_t i = 0; i < extra_n; ++i) {
                            const char *eid = page->plan.extra_app_ids[i];
                            if (!eid[0]) continue;
                            bool is_inst = find_installed_pkg(&page->installed_apps, eid) != NULL;
                            cui_push_id_int(ui, (int)i);
                            cui_row(ui, .pad_x = 8, .pad_y = 4, .gap = 6, .radius = 8,
                                    .bg = CUI_COLOR_SURFACE_MUTED, .align = CUI_ALIGN_CENTER) {
                                cui_text(ui, eid, .font = CUI_FONT_MONO, .size = 11.5f);
                                if (is_inst) {
                                    cui_badge(ui, "Installed", .tone = CUI_TONE_SUCCESS,
                                              .dot = true, .size = CUI_SIZE_SM);
                                }
                                if (cui_icon_button(ui, CUI_ICON_X, .size = CUI_SIZE_SM,
                                                    .tooltip = "Remove custom package")) {
                                    remove_idx = (int)i;
                                }
                            }
                            cui_pop_id(ui);
                        }
                    }
                    if (remove_idx >= 0) {
                        fresh_plan_remove_extra_app(&page->plan, (size_t)remove_idx);
                        refresh_detected_profile(page);
                    }
                }
            }
        }
    }
}

static void draw_step6_finish_up(fresh_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    cui_card(ui, .pad = 12, .gap = 10) {
        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
            draw_step_number_pill(ui, 6, page->plan.upgrade_existing_apps);
            cui_icon(ui, CUI_ICON_DOWNLOAD, 15, CUI_COLOR_ACCENT);
            cui_text(ui, "Updates & Post-Setup Checks", .font = CUI_FONT_MEDIUM, .size = 13.5f);

            if (page->status.winget_scan_loaded && page->status.winget_avail == WINGET_AVAIL_READY) {
                if (page->status.winget_updates_count > 0) {
                    char lbl[48];
                    snprintf(lbl, sizeof lbl, "%zu %s available",
                             page->status.winget_updates_count,
                             page->status.winget_updates_count == 1 ? "update" : "updates");
                    cui_badge(ui, lbl, .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
                } else {
                    cui_badge(ui, "Apps up to date", .tone = CUI_TONE_SUCCESS, .size = CUI_SIZE_SM);
                }
            }

            cui_spacer(ui);
            if (cui_switch(ui, "##fresh-upd-toggle", &page->plan.upgrade_existing_apps)) {
                refresh_detected_profile(page);
            }
        }

        cui_text(ui, "Optionally upgrade all outdated WinGet packages during setup, then verify Windows Update, drivers, and activation:",
                 .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);

        cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true) {
            if (page->navigate_fn) {
                if (cui_button(ui, "Check Drivers", .icon = CUI_ICON_CPU,
                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                    navigate_to(page, ui, "drivers");
                }
            }
            if (cui_button(ui, "Windows Update", .icon = CUI_ICON_EXTERNAL_LINK,
                           .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                           .tooltip = "Open Windows Update settings (ms-settings:windowsupdate)")) {
                if (!fresh_service_open_windows_update() && chrome) {
                    app_chrome_notify(chrome, ui, "Could not open Windows Update settings.", CUI_TONE_WARNING);
                }
            }
            if (page->navigate_fn) {
                if (cui_button(ui, "Check Activation", .icon = CUI_ICON_KEY_ROUND,
                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                    navigate_to(page, ui, "activation");
                }
                if (cui_button(ui, "System Info", .icon = CUI_ICON_MONITOR,
                               .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM)) {
                    navigate_to(page, ui, "system-info");
                }
            }
        }
    }
}

/* ---------------- Bottom Sticky Bar & Output Drawer ---------------- */

static void format_plan_summary(const fresh_page_state *page, char *out, size_t cap) {
    if (!page || !out || cap == 0) return;
    out[0] = '\0';
    size_t pos = 0;
    size_t parts = 0;

    if (page->plan.create_restore_point) {
        int n = snprintf(out + pos, cap - pos, "%sRestore Point", parts ? " · " : "");
        if (n > 0 && (size_t)n < cap - pos) pos += (size_t)n;
        parts++;
    }
    if (page->plan.remove_bloat && page->plan.bloat_presets != 0) {
        size_t blt = fresh_plan_count_matching_bloat(page->plan.bloat_presets, &page->bloat_apps);
        int n = page->status.bloat_scan_loaded
            ? snprintf(out + pos, cap - pos, "%s%zu bloat", parts ? " · " : "", blt)
            : snprintf(out + pos, cap - pos, "%sDebloat", parts ? " · " : "");
        if (n > 0 && (size_t)n < cap - pos) pos += (size_t)n;
        parts++;
    }
    if (page->plan.apply_tweaks && page->plan.tweak_presets != 0) {
        size_t twk = fresh_plan_count_matching_tweaks(page->plan.tweak_presets,
                                                      page->tweak_states,
                                                      page->tweak_state_count,
                                                      page->status.is_admin, NULL, NULL);
        int n = snprintf(out + pos, cap - pos, "%s%zu %s",
                         parts ? " · " : "", twk, twk == 1 ? "tweak" : "tweaks");
        if (n > 0 && (size_t)n < cap - pos) pos += (size_t)n;
        parts++;
    }
    if (page->plan.install_runtimes) {
        size_t sel = fresh_plan_count_selected_runtimes(&page->plan);
        if (sel > 0) {
            size_t need = sel;
            if (page->status.winget_scan_loaded) {
                fresh_plan_count_pending_packages(&page->plan, &page->installed_apps,
                                                  &need, NULL, NULL, NULL);
            }
            int n = snprintf(out + pos, cap - pos, "%s%zu %s",
                             parts ? " · " : "", need, need == 1 ? "runtime" : "runtimes");
            if (n > 0 && (size_t)n < cap - pos) pos += (size_t)n;
            parts++;
        }
    }
    if (page->plan.install_apps) {
        size_t sel = fresh_plan_count_selected_apps(&page->plan);
        if (sel > 0) {
            size_t need = sel;
            if (page->status.winget_scan_loaded) {
                fresh_plan_count_pending_packages(&page->plan, &page->installed_apps,
                                                  NULL, NULL, &need, NULL);
            }
            int n = snprintf(out + pos, cap - pos, "%s%zu %s",
                             parts ? " · " : "", need, need == 1 ? "app" : "apps");
            if (n > 0 && (size_t)n < cap - pos) pos += (size_t)n;
            parts++;
        }
    }
    if (page->plan.upgrade_existing_apps) {
        int n = snprintf(out + pos, cap - pos, "%sApp updates", parts ? " · " : "");
        if (n > 0 && (size_t)n < cap - pos) pos += (size_t)n;
        parts++;
    }

    if (parts == 0) {
        snprintf(out, cap, "No setup steps enabled.");
    }
}

static void draw_output_drawer(fresh_page_state *page, cui_ctx *ui, float pad_x) {
    if (!page->drawer_open) return;

    cui_separator(ui);
    cui_column(ui, .width = CUI_FILL, .height = CUI_PX(210),
               .bg = CUI_COLOR_SURFACE_MUTED, .pad_x = pad_x, .pad_y = 8, .gap = 6) {
        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
            if (page->status.run_active) {
                cui_spinner(ui, 13);
                cui_text(ui, "Live Setup Output", .font = CUI_FONT_MEDIUM, .size = 12);
            } else {
                cui_icon(ui, CUI_ICON_TERMINAL, 14, CUI_COLOR_TEXT_SECONDARY);
                cui_text(ui, "Setup Output Log", .font = CUI_FONT_MEDIUM, .size = 12);
            }
            cui_spacer(ui);
            if (page->has_term_output) {
                if (cui_button(ui, "Clear", .icon = CUI_ICON_TRASH_2,
                               .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM)) {
                    cui_terminal_clear(&page->term);
                    page->has_term_output = false;
                }
            }
            if (cui_button(ui, "Hide", .icon = CUI_ICON_CHEVRON_DOWN,
                           .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM)) {
                page->drawer_open = false;
            }
        }

        if (page->term_text && page->term_lines) {
            cui_box(ui, .width = CUI_FILL, .height = CUI_FILL) {
                cui_terminal_result tr = cui_terminal(ui, "fresh-terminal",
                                                      &page->term,
                                                      .height = -1,
                                                      .size = 11.5f,
                                                      .no_input = true);
                if (tr.link) {
                    cui_app_open_url(tr.link);
                }
            }
        }
    }
}

/* ---------------- Main Draw ---------------- */

void fresh_page_draw(fresh_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    if (!page || !ui) return;
    sync_service_state(page, ui, chrome, true);

    float pad_x = narrow ? 14.0f : 22.0f;
    bool running = page->status.run_active;
    size_t enabled_steps = fresh_plan_total_enabled_steps(&page->plan);

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL) {
        /* Top toolbar */
        cui_row(ui, .width = CUI_FILL, .pad_x = pad_x, .pad_y = 8,
                .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = narrow) {
            if (running) {
                cui_spinner(ui, 13);
                char msg[96];
                snprintf(msg, sizeof msg, "Running setup (%zu/%zu steps)…",
                         page->status.steps_done, page->status.steps_planned);
                cui_text(ui, msg, .font = CUI_FONT_MEDIUM, .size = 12.5f, .width = CUI_FILL);
            } else if (page->status.scan_busy) {
                cui_spinner(ui, 13);
                cui_text(ui, "Scanning tweaks, preinstalled bloatware, and installed apps…",
                         .size = 12, .color = CUI_COLOR_TEXT_SECONDARY,
                         .nowrap = !narrow, .width = CUI_FILL);
            } else {
                cui_text(ui, "Guided post-install setup for a fresh Windows PC.",
                         .size = 12, .color = CUI_COLOR_TEXT_SECONDARY,
                         .nowrap = !narrow, .width = CUI_FILL);
            }

            cui_row(ui, .gap = 6, .align = CUI_ALIGN_CENTER) {
                if (narrow) {
                    if (cui_icon_button(ui, CUI_ICON_CAMERA, .size = CUI_SIZE_SM,
                                        .loading = page->pending_capture_pc,
                                        .disabled = running,
                                        .tooltip = "Capture This PC into Setup Plan")) {
                        fresh_page_trigger_capture(page, ui, chrome);
                    }
                    if (cui_icon_button(ui, CUI_ICON_REFRESH_CW, .size = CUI_SIZE_SM,
                                        .disabled = running || page->status.scan_busy,
                                        .tooltip = "Rescan system readiness")) {
                        fresh_service_request_scan(page->service);
                    }
                    if (cui_icon_button(ui, CUI_ICON_UPLOAD, .size = CUI_SIZE_SM,
                                        .disabled = running,
                                        .tooltip = "Import Fresh Install plan JSON")) {
                        trigger_import_plan(page, ui, chrome);
                    }
                    if (cui_icon_button(ui, CUI_ICON_DOWNLOAD, .size = CUI_SIZE_SM,
                                        .tooltip = "Export Fresh Install plan JSON (Ctrl+S)")) {
                        fresh_page_trigger_export(page, ui, chrome);
                    }
                } else {
                    if (cui_button(ui, "Capture This PC", .icon = CUI_ICON_CAMERA,
                                   .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                                   .loading = page->pending_capture_pc,
                                   .disabled = running,
                                   .tooltip = "Snapshot this PC's installed WinGet apps, runtimes, and tweaks into a portable setup plan")) {
                        fresh_page_trigger_capture(page, ui, chrome);
                    }
                    if (cui_button(ui, "Rescan", .icon = CUI_ICON_REFRESH_CW,
                                   .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                                   .loading = page->status.scan_busy,
                                   .disabled = running,
                                   .tooltip = "Re-check tweaks, bloatware, and installed WinGet apps")) {
                        fresh_service_request_scan(page->service);
                    }
                    if (cui_button(ui, "Import", .icon = CUI_ICON_UPLOAD,
                                   .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                                   .disabled = running,
                                   .tooltip = "Load a saved Fresh Install JSON plan")) {
                        trigger_import_plan(page, ui, chrome);
                    }
                    if (cui_button(ui, "Export", .icon = CUI_ICON_DOWNLOAD,
                                   .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                                   .tooltip = "Save this Fresh Install plan to JSON (Ctrl+S)")) {
                        fresh_page_trigger_export(page, ui, chrome);
                    }
                }

                if (cui_button(ui, narrow ? "Log" : "Output Log",
                               .icon = CUI_ICON_TERMINAL,
                               .variant = page->drawer_open ? CUI_BUTTON_SECONDARY : CUI_BUTTON_GHOST,
                               .size = CUI_SIZE_SM,
                               .selected = page->drawer_open)) {
                    page->drawer_open = !page->drawer_open;
                }
            }
        }
        cui_separator(ui);

        /* Main scrollable workflow */
        cui_scroll(ui, .id = "fresh-page-scroll", .width = CUI_FILL, .height = CUI_FILL) {
            cui_column(ui, .width = CUI_FILL, .pad_x = pad_x, .pad_y = 14, .gap = 12) {
                draw_banners(page, ui, chrome, narrow);
                draw_run_progress_card(page, ui, narrow);

                /* Disable plan edits while a setup run is actively executing. */
                cui_push_disabled(ui, running);
                draw_profile_section(page, ui, narrow);
                draw_step1_restore_point(page, ui);
                draw_step2_bloat(page, ui);
                draw_step3_tweaks(page, ui);
                draw_step4_runtimes(page, ui);
                draw_step5_apps(page, ui, chrome, narrow);
                draw_step6_finish_up(page, ui, chrome);
                cui_pop_disabled(ui);
            }
        }

        /* Sticky bottom action bar */
        cui_separator(ui);
        cui_row(ui, .width = CUI_FILL, .pad_x = pad_x, .pad_y = 10,
                .gap = 10, .align = CUI_ALIGN_CENTER, .wrap = narrow,
                .bg = CUI_COLOR_SURFACE) {
            char summary[240];
            format_plan_summary(page, summary, sizeof summary);
            cui_text(ui, summary, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY,
                     .nowrap = !narrow, .width = CUI_FILL);

            cui_row(ui, .gap = 8, .align = CUI_ALIGN_CENTER) {
                if (!running) {
                    if (cui_button(ui, "Reset", .icon = CUI_ICON_ROTATE_CCW,
                                   .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                                   .tooltip = "Reset checklist to Everyday Recommended profile")) {
                        fresh_plan_apply_profile(&page->plan, FRESH_PROFILE_EVERYDAY);
                    }
                    if (cui_button(ui, narrow ? "Run Setup" : "Run Fresh Setup",
                                   .icon = CUI_ICON_ROCKET,
                                   .variant = CUI_BUTTON_PRIMARY,
                                   .disabled = (enabled_steps == 0),
                                   .tooltip = enabled_steps == 0
                                       ? "Enable at least one step above"
                                       : "Execute all enabled Fresh Install steps in order")) {
                        trigger_start_run(page, ui, chrome);
                    }
                } else {
                    if (cui_button(ui, page->status.run_cancelling ? "Cancelling…" : "Cancel Setup",
                                   .icon = CUI_ICON_SQUARE,
                                   .variant = CUI_BUTTON_DANGER,
                                   .disabled = page->status.run_cancelling)) {
                        fresh_service_cancel_run(page->service);
                    }
                }
            }
        }

        draw_output_drawer(page, ui, pad_x);
    }

    draw_tweaks_preview_sheet(page, ui, narrow);
}

/* ---------------- Command Palette Integration ---------------- */

static void cmd_fresh_rescan(cui_ctx *ui, void *user) {
    (void)ui;
    fresh_page_state *page = user;
    if (page && page->service && !page->status.run_active) {
        fresh_service_request_scan(page->service);
    }
}

static void cmd_fresh_profile_everyday(cui_ctx *ui, void *user) {
    (void)ui;
    fresh_page_state *page = user;
    if (page && !page->status.run_active) fresh_plan_apply_profile(&page->plan, FRESH_PROFILE_EVERYDAY);
}

static void cmd_fresh_profile_developer(cui_ctx *ui, void *user) {
    (void)ui;
    fresh_page_state *page = user;
    if (page && !page->status.run_active) fresh_plan_apply_profile(&page->plan, FRESH_PROFILE_DEVELOPER);
}

static void cmd_fresh_profile_gaming(cui_ctx *ui, void *user) {
    (void)ui;
    fresh_page_state *page = user;
    if (page && !page->status.run_active) fresh_plan_apply_profile(&page->plan, FRESH_PROFILE_GAMING);
}

static void cmd_fresh_profile_minimal(cui_ctx *ui, void *user) {
    (void)ui;
    fresh_page_state *page = user;
    if (page && !page->status.run_active) fresh_plan_apply_profile(&page->plan, FRESH_PROFILE_MINIMAL);
}

static void cmd_fresh_toggle_log(cui_ctx *ui, void *user) {
    (void)ui;
    fresh_page_state *page = user;
    if (page) page->drawer_open = !page->drawer_open;
}

static void cmd_fresh_capture_pc(cui_ctx *ui, void *user) {
    (void)ui;
    fresh_page_state *page = user;
    if (page && !page->status.run_active) {
        page->pending_capture_pc = true;
    }
}

static void cmd_fresh_win_update(cui_ctx *ui, void *user) {
    (void)ui;
    (void)user;
    fresh_service_open_windows_update();
}

void fresh_page_provide_palette_commands(fresh_page_state *page, app_palette_builder *builder) {
    if (!page || !builder) return;
    app_palette_add(builder, &(app_palette_command){
        .title = "Fresh Install: Capture This PC into Setup Plan",
        .icon = CUI_ICON_CAMERA,
        .group = "Fresh Install",
        .on_trigger = cmd_fresh_capture_pc,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Fresh Install: Rescan System Readiness",
        .icon = CUI_ICON_REFRESH_CW,
        .group = "Fresh Install",
        .on_trigger = cmd_fresh_rescan,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Fresh Install: Select Everyday Profile",
        .icon = CUI_ICON_SPARKLES,
        .group = "Fresh Install",
        .on_trigger = cmd_fresh_profile_everyday,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Fresh Install: Select Developer Profile",
        .icon = CUI_ICON_CODE,
        .group = "Fresh Install",
        .on_trigger = cmd_fresh_profile_developer,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Fresh Install: Select Gaming Profile",
        .icon = CUI_ICON_ROCKET,
        .group = "Fresh Install",
        .on_trigger = cmd_fresh_profile_gaming,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Fresh Install: Select Privacy & Minimal Profile",
        .icon = CUI_ICON_SHIELD,
        .group = "Fresh Install",
        .on_trigger = cmd_fresh_profile_minimal,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Fresh Install: Toggle Output Log",
        .icon = CUI_ICON_TERMINAL,
        .group = "Fresh Install",
        .on_trigger = cmd_fresh_toggle_log,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Fresh Install: Open Windows Update Settings",
        .icon = CUI_ICON_EXTERNAL_LINK,
        .group = "Fresh Install",
        .on_trigger = cmd_fresh_win_update,
        .user = page,
    });
}
