#include "repair_page.h"
#include "winkit_common.h"
#include <cui/cui_app.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define REPAIR_TERM_TEXT_CAP  (256 * 1024)
#define REPAIR_TERM_LINE_CAP  4096

/* ---------------- Helpers ---------------- */

static cui_tone risk_tone(repair_risk risk) {
    switch (risk) {
    case REPAIR_RISK_SAFE:       return CUI_TONE_SUCCESS;
    case REPAIR_RISK_MODERATE:   return CUI_TONE_INFO;
    case REPAIR_RISK_DISRUPTIVE: return CUI_TONE_WARNING;
    default:                     return CUI_TONE_NEUTRAL;
    }
}

static cui_tone run_state_tone(repair_run_state st) {
    switch (st) {
    case REPAIR_RUN_OK:        return CUI_TONE_SUCCESS;
    case REPAIR_RUN_FAILED:    return CUI_TONE_DANGER;
    case REPAIR_RUN_CANCELLED: return CUI_TONE_WARNING;
    case REPAIR_RUN_RUNNING:
    case REPAIR_RUN_QUEUED:    return CUI_TONE_INFO;
    default:                   return CUI_TONE_NEUTRAL;
    }
}

static const char *run_state_label(repair_run_state st) {
    switch (st) {
    case REPAIR_RUN_QUEUED:    return "Queued";
    case REPAIR_RUN_RUNNING:   return "Running";
    case REPAIR_RUN_OK:        return "Completed";
    case REPAIR_RUN_FAILED:    return "Failed";
    case REPAIR_RUN_CANCELLED: return "Cancelled";
    default:                   return "";
    }
}

static void enqueue_task_ui(repair_page_state *page, repair_task_id task_id,
                            cui_ctx *ui, app_chrome *chrome) {
    if (!page || !page->service) return;
    if (repair_service_enqueue_task(page->service, task_id, NULL)) {
        if (page->auto_open_log) page->drawer_open = true;
    } else if (chrome && ui) {
        app_chrome_notify(chrome, ui, "That repair task is already queued or running.", CUI_TONE_INFO);
    }
}

/* ---------------- Sorting Restore Points ---------------- */

typedef struct {
    const repair_restore_point *items;
    int col;
    bool desc;
} rp_sort_ctx;

static rp_sort_ctx g_rp_sort;

static int cmp_rp_indices(const void *pa, const void *pb) {
    int ia = *(const int *)pa;
    int ib = *(const int *)pb;
    const repair_restore_point *a = &g_rp_sort.items[ia];
    const repair_restore_point *b = &g_rp_sort.items[ib];
    int cmp = 0;
    switch (g_rp_sort.col) {
    case 0: /* Sequence # */
        if (a->sequence_number < b->sequence_number) cmp = -1;
        else if (a->sequence_number > b->sequence_number) cmp = 1;
        break;
    case 1: /* Description */
        cmp = winkit_str_cmp_ci(a->description, b->description);
        break;
    case 2: /* Type */
        cmp = winkit_str_cmp_ci(repair_rp_type_label(a->restore_point_type),
                                repair_rp_type_label(b->restore_point_type));
        break;
    case 3: /* Created */
    default:
        cmp = strcmp(a->created_display, b->created_display);
        break;
    }
    if (cmp == 0) {
        if (a->sequence_number < b->sequence_number) cmp = -1;
        else if (a->sequence_number > b->sequence_number) cmp = 1;
    }
    return g_rp_sort.desc ? -cmp : cmp;
}

/* ---------------- Service sync ---------------- */

static void sync_service_state(repair_page_state *page, cui_ctx *ui, app_chrome *chrome,
                               bool start_rp_if_needed) {
    if (!page || !page->service) return;

    if (start_rp_if_needed && !page->initial_rp_scan_started && !page->screenshot_mode) {
        page->initial_rp_scan_started = true;
        repair_service_request_rp_scan(page->service);
    }

    repair_service_get_status(page->service, &page->status);

    if (page->status.rp_generation != page->synced_rp_gen) {
        page->synced_rp_gen = page->status.rp_generation;
        repair_service_copy_restore_points(page->service, &page->restore_points);
    }

    if (page->status.queue_generation != page->synced_queue_gen) {
        page->synced_queue_gen = page->status.queue_generation;
        page->job_count = repair_service_copy_jobs(page->service, page->jobs, REPAIR_MAX_JOBS);
    }

    char chunk[4096];
    for (int iter = 0; iter < 16; ++iter) {
        size_t got = repair_service_drain_output(page->service, chunk, sizeof chunk);
        if (got == 0) break;
        if (page->term_text && page->term_lines) {
            cui_terminal_write(&page->term, chunk, (int)got);
            page->has_term_output = true;
        }
    }

    repair_job ev;
    while (repair_service_pop_event(page->service, &ev)) {
        if (ev.status == REPAIR_JOB_SUCCEEDED && ev.recommends_reboot) {
            page->reboot_banner_dismissed = false;
        }
        if (chrome && ui) {
            char msg[240];
            cui_tone tone = CUI_TONE_SUCCESS;
            if (ev.status == REPAIR_JOB_SUCCEEDED) {
                snprintf(msg, sizeof msg, "%s completed.", ev.name);
            } else if (ev.status == REPAIR_JOB_CANCELLED) {
                snprintf(msg, sizeof msg, "%s cancelled.", ev.name);
                tone = CUI_TONE_WARNING;
            } else {
                snprintf(msg, sizeof msg, "%s failed: %s",
                         ev.name, ev.error[0] ? ev.error : "See log for details.");
                tone = CUI_TONE_DANGER;
            }
            app_chrome_notify(chrome, ui, msg, tone);
        }
    }

    if (ui && repair_service_is_busy(page->service)) {
        cui_request_wakeup(ui, 0.08f);
    }
}

/* ---------------- Lifecycle ---------------- */

void repair_page_init(repair_page_state *page, bool screenshot_mode) {
    if (!page) return;
    memset(page, 0, sizeof *page);
    page->screenshot_mode = screenshot_mode;
    page->auto_open_log = true;
    page->rp_sort.column = 0;
    page->rp_sort.descending = true;
    snprintf(page->rp_new_desc, sizeof page->rp_new_desc, "WinKit Manual Restore Point");
    repair_rp_list_init(&page->restore_points);

    page->term_text = malloc(REPAIR_TERM_TEXT_CAP);
    page->term_lines = malloc(REPAIR_TERM_LINE_CAP * sizeof *page->term_lines);
    if (page->term_text && page->term_lines) {
        cui_terminal_init(&page->term, page->term_text, REPAIR_TERM_TEXT_CAP,
                          page->term_lines, REPAIR_TERM_LINE_CAP);
        cui_terminal_printf(&page->term,
                            "\x1b[2mReady. SFC, DISM, Windows Update, Network, and Restore Point logs stream here.\x1b[0m\n");
    }

    page->service = repair_service_create();
    if (page->service) {
        repair_service_get_status(page->service, &page->status);
        page->synced_rp_gen = page->status.rp_generation;
        page->synced_queue_gen = page->status.queue_generation;
    }
}

void repair_page_shutdown(repair_page_state *page) {
    if (!page) return;
    if (page->service) {
        repair_service_destroy(page->service);
        page->service = NULL;
    }
    repair_rp_list_free(&page->restore_points);
    free(page->rp_view_indices);
    page->rp_view_indices = NULL;
    page->rp_view_cap = 0;
    free(page->term_text);
    free(page->term_lines);
    page->term_text = NULL;
    page->term_lines = NULL;
}

void repair_page_tick_background(repair_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    sync_service_state(page, ui, chrome, false);
}

void repair_page_focus_search(repair_page_state *page) {
    if (page) page->focus_search_pending = true;
}

const char *repair_page_sidebar_badge(repair_page_state *page) {
    if (!page) return NULL;
    size_t active = page->status.queued_count + (page->status.queue_running ? 1 : 0);
    if (active > 0) {
        snprintf(page->badge_buf, sizeof page->badge_buf, "%zu", active);
        return page->badge_buf;
    }
    if (page->status.reboot_recommended && !page->reboot_banner_dismissed) {
        snprintf(page->badge_buf, sizeof page->badge_buf, "Reboot");
        return page->badge_buf;
    }
    return NULL;
}

/* ---------------- Output & Queue Drawer ---------------- */

static void draw_job_queue_list(repair_page_state *page, cui_ctx *ui) {
    if (page->job_count == 0) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_muted(ui, "No repair jobs queued yet.");
        }
        return;
    }
    cui_scroll(ui, .id = "repair-jobs-scroll", .width = CUI_FILL, .height = CUI_FILL, .gap = 4) {
        for (size_t i = page->job_count; i > 0; --i) {
            const repair_job *j = &page->jobs[i - 1];
            cui_push_id_int(ui, (int)j->job_id);
            cui_row(ui, .width = CUI_FILL, .pad_x = 8, .pad_y = 6, .gap = 8,
                    .radius = 6, .bg = CUI_COLOR_SURFACE, .align = CUI_ALIGN_CENTER) {
                if (j->status == REPAIR_JOB_RUNNING) {
                    cui_spinner(ui, 13);
                } else {
                    const char *ic = CUI_ICON_CLOCK;
                    cui_color col = CUI_COLOR_TEXT_MUTED;
                    if (j->status == REPAIR_JOB_SUCCEEDED) { ic = CUI_ICON_CIRCLE_CHECK; col = CUI_COLOR_SUCCESS; }
                    else if (j->status == REPAIR_JOB_FAILED) { ic = CUI_ICON_CIRCLE_X; col = CUI_COLOR_DANGER; }
                    else if (j->status == REPAIR_JOB_CANCELLED) { ic = CUI_ICON_X; col = CUI_COLOR_WARNING; }
                    cui_icon(ui, ic, 14, col);
                }
                cui_column(ui, .width = CUI_FILL, .gap = 1) {
                    cui_text(ui, j->name, .font = CUI_FONT_MEDIUM, .size = 11.5f,
                             .nowrap = true, .width = CUI_FILL);
                    if (j->error[0]) {
                        cui_text(ui, j->error, .size = 10.5f, .color = CUI_COLOR_DANGER,
                                 .nowrap = true, .width = CUI_FILL);
                    } else if (j->description[0]) {
                        cui_text(ui, j->description, .size = 10.5f, .color = CUI_COLOR_TEXT_MUTED,
                                 .nowrap = true, .width = CUI_FILL);
                    }
                }
                if (j->status == REPAIR_JOB_FAILED || j->status == REPAIR_JOB_CANCELLED) {
                    if (cui_icon_button(ui, CUI_ICON_ROTATE_CCW, .size = CUI_SIZE_SM,
                                        .tooltip = "Retry job")) {
                        repair_service_retry_job(page->service, j->job_id);
                    }
                }
                if (j->status != REPAIR_JOB_RUNNING) {
                    if (cui_icon_button(ui, CUI_ICON_X, .size = CUI_SIZE_SM,
                                        .tooltip = "Remove from list")) {
                        repair_service_remove_job(page->service, j->job_id);
                    }
                }
            }
            cui_pop_id(ui);
        }
    }
}

static void draw_output_drawer(repair_page_state *page, cui_ctx *ui, bool narrow) {
    bool busy = page->status.queue_running || page->status.queued_count > 0;
    if (!page->drawer_open && !busy && !page->has_term_output && page->job_count == 0) return;

    cui_vec2 vp = cui_viewport_size(ui);
    cui_separator(ui);
    cui_column(ui, .width = CUI_FILL, .bg = CUI_COLOR_SURFACE_MUTED) {
        cui_row(ui, .width = CUI_FILL, .pad_x = 12, .pad_y = 6,
                .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
            if (cui_icon_button(ui, page->drawer_open ? CUI_ICON_CHEVRON_DOWN : CUI_ICON_CHEVRON_UP,
                                .size = CUI_SIZE_SM,
                                .tooltip = page->drawer_open ? "Collapse repair log" : "Expand repair log")) {
                page->drawer_open = !page->drawer_open;
            }

            if (busy) {
                cui_spinner(ui, 14);
                const char *active_name = "Repair task";
                for (size_t i = 0; i < page->job_count; ++i) {
                    if (page->jobs[i].status == REPAIR_JOB_RUNNING) {
                        active_name = page->jobs[i].name;
                        break;
                    }
                }
                char summary[160];
                if (page->status.queued_count > 0) {
                    snprintf(summary, sizeof summary, "Running: %s (+%zu queued)",
                             active_name, page->status.queued_count);
                } else {
                    snprintf(summary, sizeof summary, "Running: %s…", active_name);
                }
                cui_text(ui, summary, .font = CUI_FONT_MEDIUM, .size = 12, .nowrap = true);
                if (vp.x >= 600.0f) {
                    cui_progress(ui, 0.0f, .indeterminate = true, .width = CUI_PX(84), .height = 5);
                }
            } else {
                cui_icon(ui, CUI_ICON_TERMINAL, 14, CUI_COLOR_TEXT_SECONDARY);
                cui_text(ui, "Repair output & queue", .font = CUI_FONT_MEDIUM, .size = 12, .nowrap = true);
            }

            cui_spacer(ui);

            if (busy) {
                if (cui_button(ui, "Cancel", .variant = CUI_BUTTON_DANGER, .size = CUI_SIZE_SM,
                               .icon = CUI_ICON_X)) {
                    repair_service_cancel_all(page->service);
                }
            }
            if (page->drawer_open && page->job_count > 0 && !busy) {
                if (cui_button(ui, "Clear Jobs", .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM)) {
                    repair_service_clear_finished(page->service);
                }
            }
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
            float body_h = fmaxf(150.0f, fminf(vp.y * 0.30f, 240.0f));
            if (narrow) {
                cui_column(ui, .width = CUI_FILL, .height = CUI_PX(body_h), .pad = 6, .gap = 6) {
                    static const char *const tabs[] = { "Output", "Queue" };
                    cui_segmented(ui, "repair-drawer-tab", tabs, 2, &page->drawer_narrow_tab,
                                  .size = CUI_SIZE_SM);
                    if (page->drawer_narrow_tab == 0) {
                        cui_terminal_result tr = cui_terminal(ui, "repair-terminal",
                                                              &page->term, .height = -1,
                                                              .size = 12, .no_input = true);
                        if (tr.link) cui_app_open_url(tr.link);
                    } else {
                        draw_job_queue_list(page, ui);
                    }
                }
            } else {
                cui_row(ui, .width = CUI_FILL, .height = CUI_PX(body_h), .pad = 6, .gap = 8,
                        .align = CUI_ALIGN_STRETCH) {
                    cui_box(ui, .width = CUI_FILL, .height = CUI_FILL) {
                        cui_terminal_result tr = cui_terminal(ui, "repair-terminal",
                                                              &page->term, .height = -1,
                                                              .size = 12, .no_input = true);
                        if (tr.link) cui_app_open_url(tr.link);
                    }
                    cui_separator(ui);
                    cui_column(ui, .width = CUI_PX(280), .height = CUI_FILL, .gap = 4) {
                        cui_text(ui, "Job Queue", .font = CUI_FONT_MEDIUM, .size = 11.5f,
                                 .color = CUI_COLOR_TEXT_SECONDARY);
                        draw_job_queue_list(page, ui);
                    }
                }
            }
        }
    }
}

/* ---------------- Tab 0: System Repair ---------------- */

static void draw_repair_task_card(repair_page_state *page, cui_ctx *ui, app_chrome *chrome,
                                  const repair_task_def *def) {
    repair_run_state rstate = page->status.task_states[def->id];
    const char *rnote = page->status.task_notes[def->id];
    bool active = (rstate == REPAIR_RUN_RUNNING || rstate == REPAIR_RUN_QUEUED);
    bool locked_admin = def->needs_admin && !page->status.is_admin;

    cui_push_id(ui, def->slug);
    cui_card(ui, .pad = 12, .gap = 8) {
        cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER, .wrap = true) {
            cui_icon(ui, repair_category_icon(def->category), 15, CUI_COLOR_ACCENT);
            cui_text(ui, def->name, .font = CUI_FONT_MEDIUM, .size = 13);
            cui_spacer(ui);
            cui_badge(ui, repair_risk_label(def->risk), .tone = risk_tone(def->risk),
                      .size = CUI_SIZE_SM);
            if (def->needs_admin) {
                cui_badge(ui, "Admin", .icon = CUI_ICON_SHIELD,
                          .tone = page->status.is_admin ? CUI_TONE_NEUTRAL : CUI_TONE_INFO,
                          .size = CUI_SIZE_SM);
            }
            if (rstate != REPAIR_RUN_NONE) {
                cui_badge(ui, run_state_label(rstate), .tone = run_state_tone(rstate),
                          .dot = true, .size = CUI_SIZE_SM);
            }
        }

        cui_text(ui, def->description, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);

        cui_box(ui, .width = CUI_FILL, .pad_x = 8, .pad_y = 5, .radius = 6,
                .bg = CUI_COLOR_SURFACE_MUTED) {
            cui_text(ui, def->command_preview, .font = CUI_FONT_MONO, .size = 11,
                     .color = CUI_COLOR_TEXT_SECONDARY);
        }

        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
            cui_row(ui, .gap = 6, .align = CUI_ALIGN_CENTER) {
                cui_icon(ui, CUI_ICON_CLOCK, 12, CUI_COLOR_TEXT_MUTED);
                cui_text(ui, def->duration_hint, .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED);
                if (def->recommends_reboot) {
                    cui_text(ui, "· Reboot recommended", .size = 11.5f, .color = CUI_COLOR_WARNING);
                }
            }
            cui_spacer(ui);

            if (rnote && rnote[0] && rstate == REPAIR_RUN_FAILED) {
                cui_text(ui, rnote, .size = 11, .color = CUI_COLOR_DANGER, .nowrap = true);
            }

            char confirm_id[64];
            snprintf(confirm_id, sizeof confirm_id, "rpr-confirm-%s", def->slug);
            const char *btn_label = active ? "Running…" : "Run";
            if (cui_button(ui, btn_label, .icon = CUI_ICON_PLAY,
                           .variant = def->id == REPAIR_TASK_FULL_INTEGRITY
                               ? CUI_BUTTON_PRIMARY : CUI_BUTTON_SECONDARY,
                           .size = CUI_SIZE_SM,
                           .loading = active,
                           .disabled = locked_admin,
                           .tooltip = locked_admin ? "Restart WinKit as Administrator to run this repair"
                                                   : def->command_preview)) {
                if (def->needs_confirm) {
                    cui_popover_open(ui, confirm_id);
                } else {
                    enqueue_task_ui(page, def->id, ui, chrome);
                }
            }

            if (def->needs_confirm) {
                char cdesc[256];
                snprintf(cdesc, sizeof cdesc, "%s%s",
                         def->description,
                         def->recommends_reboot ? " A Windows restart is recommended afterward." : "");
                if (cui_confirm_popover(ui, confirm_id,
                                        .title = def->name,
                                        .description = cdesc,
                                        .confirm_label = "Run Repair",
                                        .danger = (def->risk == REPAIR_RISK_DISRUPTIVE))) {
                    enqueue_task_ui(page, def->id, ui, chrome);
                }
            }
        }
    }
    cui_pop_id(ui);
}

static void draw_system_repair_tab(repair_page_state *page, cui_ctx *ui, app_chrome *chrome,
                                   bool narrow, float pad_x) {
    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
               .pad_x = pad_x, .pad_top = 12, .pad_bottom = 12, .gap = 10) {
        if (!page->status.is_admin) {
            cui_row(ui, .width = CUI_FILL, .pad_x = 12, .pad_y = 8, .gap = 10, .radius = 8,
                    .bg = CUI_COLOR_SURFACE_MUTED, .border = 1,
                    .border_color = CUI_COLOR_BORDER_SUBTLE, .align = CUI_ALIGN_CENTER, .wrap = true) {
                cui_icon(ui, CUI_ICON_SHIELD, 15, CUI_COLOR_WARNING);
                cui_text(ui, "SFC, DISM, CHKDSK, Print Spooler, Windows Time, Windows Update, and Winsock resets require Administrator privileges.",
                         .size = 12, .color = CUI_COLOR_TEXT_SECONDARY, .width = CUI_FILL);
                if (cui_button(ui, "Restart as Administrator", .icon = CUI_ICON_SHIELD,
                               .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM)) {
                    app_chrome_relaunch_as_admin(chrome, ui, "repair");
                }
            }
        }

        /* Filter bar */
        cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
            static const char *const cat_labels[REPAIR_CAT_COUNT + 1] = {
                "All Categories", "System Integrity", "Windows Update", "Network Stack", "Shell & System"
            };
            static const char *const cat_icons[REPAIR_CAT_COUNT + 1] = {
                CUI_ICON_LIST_CHECKS, CUI_ICON_SHIELD, CUI_ICON_REFRESH_CW, CUI_ICON_WIFI, CUI_ICON_SETTINGS
            };
            cui_select(ui, "repair-cat-select", cat_labels, REPAIR_CAT_COUNT + 1,
                       &page->active_category, .icons = cat_icons, .width = CUI_PX(176));

            cui_box(ui, .width = CUI_FILL, .min_width = 160.0f) {
                cui_search(ui, "repair-search", page->repair_filter, sizeof page->repair_filter,
                           .placeholder = "Filter repair tools (sfc, dism, chkdsk, icon, spooler, store, time, dns)…",
                           .width = CUI_FILL);
                if (page->focus_search_pending) {
                    cui_set_focus(ui, cui_last_id(ui));
                    page->focus_search_pending = false;
                }
            }
        }

        cui_scroll(ui, .id = "repair-tasks-scroll", .width = CUI_FILL, .height = CUI_FILL, .gap = 14) {
            size_t total_shown = 0;
            for (int cat = 0; cat < REPAIR_CAT_COUNT; ++cat) {
                if (page->active_category > 0 && (page->active_category - 1) != cat) continue;

                const repair_task_def *matches[REPAIR_TASK_COUNT];
                size_t match_count = 0;
                for (size_t i = 0; i < repair_task_count(); ++i) {
                    const repair_task_def *def = repair_task_get(i);
                    if (!def || (int)def->category != cat) continue;
                    if (page->repair_filter[0]) {
                        bool ok = winkit_str_contains_ci(def->name, page->repair_filter) ||
                                  winkit_str_contains_ci(def->description, page->repair_filter) ||
                                  winkit_str_contains_ci(def->command_preview, page->repair_filter) ||
                                  winkit_str_contains_ci(repair_category_label(def->category), page->repair_filter);
                        if (!ok) continue;
                    }
                    matches[match_count++] = def;
                }
                if (match_count == 0) continue;
                total_shown += match_count;

                cui_column(ui, .width = CUI_FILL, .gap = 8) {
                    cui_row(ui, .gap = 6, .align = CUI_ALIGN_CENTER) {
                        cui_icon(ui, repair_category_icon((repair_category)cat), 15,
                                 CUI_COLOR_TEXT_SECONDARY);
                        cui_label(ui, repair_category_label((repair_category)cat));
                    }
                    cui_box(ui, .dir = CUI_GRID, .columns = narrow ? 1 : 2,
                            .min_column_width = narrow ? 220.0f : 290.0f, .gap = 10) {
                        for (size_t m = 0; m < match_count; ++m) {
                            draw_repair_task_card(page, ui, chrome, matches[m]);
                        }
                    }
                }
            }

            if (total_shown == 0) {
                cui_empty_state(ui, "No matching repair tools",
                                .icon = CUI_ICON_FILTER,
                                .description = "Clear the search filter or switch categories.");
            }
        }
    }
}

/* ---------------- Tab 1: Restore Points Manager ---------------- */

static void draw_restore_points_tab(repair_page_state *page, cui_ctx *ui, app_chrome *chrome,
                                    bool narrow, float pad_x) {
    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
               .pad_x = pad_x, .pad_top = 12, .pad_bottom = 12, .gap = 10) {
        /* Summary cards */
        if (!narrow) {
            cui_box(ui, .dir = CUI_GRID, .columns = 3, .min_column_width = 190.0f, .gap = 10) {
                /* Card 1: Restore Points Count */
                cui_card(ui, .pad = 10, .gap = 4) {
                    cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
                        cui_icon(ui, CUI_ICON_HISTORY, 15, CUI_COLOR_ACCENT);
                        cui_text(ui, "Restore Points", .font = CUI_FONT_MEDIUM, .size = 13, .nowrap = true);
                        cui_spacer(ui);
                        if (page->status.rp_busy) cui_spinner(ui, 13);
                    }
                    char cnt[32];
                    if (!page->status.is_admin) snprintf(cnt, sizeof cnt, "Admin required");
                    else if (!page->status.rp_loaded) snprintf(cnt, sizeof cnt, "Scanning…");
                    else snprintf(cnt, sizeof cnt, "%zu", page->restore_points.count);
                    cui_text(ui, cnt, .font = CUI_FONT_DISPLAY, .size = 20, .tabular = true, .nowrap = true);
                    char meta[128];
                    if (page->restore_points.count > 0) {
                        snprintf(meta, sizeof meta, "Latest: %s",
                                 page->restore_points.items[0].created_display);
                    } else if (!page->status.is_admin) {
                        snprintf(meta, sizeof meta, "Elevate to view, create, or delete points.");
                    } else {
                        snprintf(meta, sizeof meta, "Create a point before major system changes.");
                    }
                    cui_text(ui, meta, .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
                }

                /* Card 2: Shadow Storage / Protection */
                cui_card(ui, .pad = 10, .gap = 4) {
                    cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
                        cui_icon(ui, CUI_ICON_SHIELD, 15, CUI_COLOR_SUCCESS);
                        char stitle[48];
                        snprintf(stitle, sizeof stitle, "System Protection (%s)",
                                 page->status.protection.drive_label[0] ? page->status.protection.drive_label : "C:");
                        cui_text(ui, stitle, .font = CUI_FONT_MEDIUM, .size = 13, .nowrap = true);
                    }
                    const char *used_val = page->status.protection.has_shadow_storage &&
                                           page->status.protection.used_text[0]
                        ? page->status.protection.used_text
                        : (page->status.is_admin ? "No storage used" : "—");
                    cui_text(ui, used_val, .font = CUI_FONT_DISPLAY, .size = 18,
                             .tabular = true, .nowrap = true);
                    char pmeta[128];
                    if (page->status.protection.max_text[0]) {
                        snprintf(pmeta, sizeof pmeta, "Max quota: %s", page->status.protection.max_text);
                    } else {
                        snprintf(pmeta, sizeof pmeta, "Configure quota in System Protection.");
                    }
                    cui_text(ui, pmeta, .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
                }

                /* Card 3: Native Windows Tools */
                cui_card(ui, .pad = 10, .gap = 6) {
                    cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
                        cui_icon(ui, CUI_ICON_ROTATE_CCW, 15, CUI_COLOR_TEXT_SECONDARY);
                        cui_text(ui, "Windows Restore Tools", .font = CUI_FONT_MEDIUM, .size = 13, .nowrap = true);
                    }
                    cui_row(ui, .gap = 6, .wrap = true) {
                        if (cui_button(ui, "Restore Wizard", .icon = CUI_ICON_EXTERNAL_LINK,
                                       .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                                       .tooltip = "Launch Windows System Restore (rstrui.exe)")) {
                            if (!repair_launch_rstrui() && chrome) {
                                app_chrome_notify(chrome, ui, "Could not launch rstrui.exe.", CUI_TONE_DANGER);
                            }
                        }
                        if (cui_button(ui, "Protection…", .icon = CUI_ICON_SETTINGS,
                                       .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                                       .tooltip = "Open Windows System Protection settings")) {
                            if (!repair_launch_protection_settings() && chrome) {
                                app_chrome_notify(chrome, ui, "Could not open System Protection settings.", CUI_TONE_DANGER);
                            }
                        }
                    }
                }
            }
        }

        if (!page->status.is_admin) {
            cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                       .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER, .gap = 12) {
                cui_empty_state(ui, "Administrator Privileges Required",
                                .icon = CUI_ICON_SHIELD,
                                .description = "Windows restricts listing, creating, and deleting System Restore Points to elevated Administrator sessions.");
                if (cui_button(ui, "Restart as Administrator", .icon = CUI_ICON_SHIELD,
                               .variant = CUI_BUTTON_PRIMARY)) {
                    app_chrome_relaunch_as_admin(chrome, ui, "repair");
                }
            }
        } else {
            /* Create Restore Point Card */
            cui_card(ui, .pad = 10, .gap = 8) {
                char cmd_probe[512];
                bool desc_valid = winkit_build_restore_point_cmd(page->rp_new_desc, cmd_probe, sizeof cmd_probe);
                cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = narrow) {
                    cui_box(ui, .width = CUI_FILL, .min_width = 180.0f) {
                        int flags = cui_input(ui, "rp-create-desc", page->rp_new_desc,
                                              sizeof page->rp_new_desc,
                                              .placeholder = "Restore point description (e.g. Before BIOS Update)…",
                                              .icon = CUI_ICON_HISTORY,
                                              .error = (!desc_valid && page->rp_new_desc[0])
                                                  ? "Use letters, digits, spaces, - _ . ( ) only (max 96 chars)."
                                                  : NULL,
                                              .width = CUI_FILL);
                        if ((flags & CUI_SUBMITTED) && desc_valid) {
                            if (repair_service_enqueue_create_rp(page->service, page->rp_new_desc, NULL)) {
                                if (page->auto_open_log) page->drawer_open = true;
                            }
                        }
                    }
                    if (cui_button(ui, "Create Restore Point", .icon = CUI_ICON_PLUS,
                                   .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM,
                                   .disabled = !desc_valid,
                                   .tooltip = "Create a Windows System Restore Point now")) {
                        if (repair_service_enqueue_create_rp(page->service, page->rp_new_desc, NULL)) {
                            if (page->auto_open_log) page->drawer_open = true;
                        }
                    }
                }
            }

            if (page->status.rp_error[0]) {
                cui_alert(ui, "Could not query restore points",
                          .description = page->status.rp_error, .tone = CUI_TONE_WARNING);
            }

            /* Filter bar */
            cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
                cui_box(ui, .width = CUI_FILL, .min_width = 160.0f) {
                    cui_search(ui, "rp-search", page->rp_filter, sizeof page->rp_filter,
                               .placeholder = "Filter restore points by description, type, or date…",
                               .width = CUI_FILL);
                    if (page->focus_search_pending) {
                        cui_set_focus(ui, cui_last_id(ui));
                        page->focus_search_pending = false;
                    }
                }
                if (narrow) {
                    if (cui_button(ui, "Restore Wizard", .icon = CUI_ICON_EXTERNAL_LINK,
                                   .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM)) {
                        repair_launch_rstrui();
                    }
                }
            }

            /* Build filtered & sorted restore points */
            if (page->restore_points.count > page->rp_view_cap) {
                size_t ncap = page->restore_points.count;
                int *next = realloc(page->rp_view_indices, ncap * sizeof(int));
                if (next) {
                    page->rp_view_indices = next;
                    page->rp_view_cap = ncap;
                }
            }

            size_t vcount = 0;
            if (page->rp_view_indices) {
                for (size_t i = 0; i < page->restore_points.count && i < page->rp_view_cap; ++i) {
                    const repair_restore_point *rp = &page->restore_points.items[i];
                    if (page->rp_filter[0]) {
                        char seq_s[16];
                        snprintf(seq_s, sizeof seq_s, "%u", (unsigned)rp->sequence_number);
                        bool match = winkit_str_contains_ci(rp->description, page->rp_filter) ||
                                     winkit_str_contains_ci(rp->created_display, page->rp_filter) ||
                                     winkit_str_contains_ci(repair_rp_type_label(rp->restore_point_type), page->rp_filter) ||
                                     winkit_str_contains_ci(seq_s, page->rp_filter);
                        if (!match) continue;
                    }
                    page->rp_view_indices[vcount++] = (int)i;
                }
                if (vcount > 1) {
                    g_rp_sort.items = page->restore_points.items;
                    g_rp_sort.col = page->rp_sort.column;
                    g_rp_sort.desc = page->rp_sort.descending;
                    qsort(page->rp_view_indices, vcount, sizeof(int), cmp_rp_indices);
                }
            }

            if (vcount == 0) {
                cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                           .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
                    if (page->status.rp_busy) {
                        cui_spinner(ui, 24);
                        cui_muted(ui, "Loading System Restore Points…");
                    } else {
                        cui_empty_state(ui, page->rp_filter[0] ? "No matching restore points"
                                                               : "No System Restore Points found",
                                        .icon = CUI_ICON_HISTORY,
                                        .description = page->rp_filter[0]
                                            ? "Clear the search filter to show all restore points."
                                            : "Create one above or enable System Protection on your Windows drive.");
                    }
                }
            } else {
                static const cui_grid_column cols[] = {
                    { "#",           64, CUI_TEXT_LEFT, true,  false, 2 },
                    { "Description", 280, CUI_TEXT_LEFT, true, false, 0 },
                    { "Type",        145, CUI_TEXT_LEFT, true, false, 2 },
                    { "Created",     150, CUI_TEXT_LEFT, true, false, 1 },
                    { "Actions",      76, CUI_TEXT_END,  false, true, 0 },
                };

                int first = 0, last = 0;
                if (cui_data_grid_begin(ui, "repair-rp-grid", cols, 5, (int)vcount,
                                        &first, &last, .height = CUI_FILL, .row_height = 42,
                                        .striped = true, .sort = &page->rp_sort)) {
                    for (int r = first; r < last; ++r) {
                        const repair_restore_point *rp =
                            &page->restore_points.items[page->rp_view_indices[r]];
                        cui_data_grid_row(ui, r);

                        /* Col 0: # */
                        cui_data_grid_cell(ui);
                        char seq_s[16];
                        snprintf(seq_s, sizeof seq_s, "#%u", (unsigned)rp->sequence_number);
                        cui_text(ui, seq_s, .font = CUI_FONT_MONO, .size = 11.5f,
                                 .color = CUI_COLOR_TEXT_MUTED, .tabular = true, .nowrap = true);

                        /* Col 1: Description */
                        cui_data_grid_cell(ui);
                        cui_text(ui, rp->description, .font = CUI_FONT_MEDIUM, .size = 12,
                                 .nowrap = true, .width = CUI_FILL);

                        /* Col 2: Type */
                        cui_data_grid_cell(ui);
                        cui_badge(ui, repair_rp_type_label(rp->restore_point_type),
                                  .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);

                        /* Col 3: Created */
                        cui_data_grid_cell(ui);
                        cui_text(ui, rp->created_display, .size = 12, .tabular = true,
                                 .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);

                        /* Col 4: Actions */
                        cui_data_grid_cell(ui);
                        cui_push_id_int(ui, (int)rp->sequence_number);
                        cui_spacer(ui);
                        if (cui_icon_button(ui, CUI_ICON_TRASH_2, .size = CUI_SIZE_SM,
                                            .tooltip = "Delete this restore point")) {
                            page->pending_delete_seq = rp->sequence_number;
                            snprintf(page->pending_delete_desc, sizeof page->pending_delete_desc,
                                     "%s", rp->description);
                            snprintf(page->pending_delete_date, sizeof page->pending_delete_date,
                                     "%s", rp->created_display);
                            page->delete_rp_confirm_open = true;
                        }
                        cui_pop_id(ui);
                    }
                    cui_data_grid_end(ui);
                }
            }
        }
    }

    if (page->delete_rp_confirm_open) {
        cui_dialog(ui, "Delete Restore Point", &page->delete_rp_confirm_open, .width = 430) {
            cui_column(ui, .gap = 10) {
                char msg[320];
                snprintf(msg, sizeof msg,
                         "Permanently delete System Restore Point #%u (\"%s\", created %s)? This cannot be undone.",
                         (unsigned)page->pending_delete_seq,
                         page->pending_delete_desc,
                         page->pending_delete_date);
                cui_text(ui, msg, .size = 13);
                cui_dialog_footer(ui) {
                    if (cui_button(ui, "Cancel", .variant = CUI_BUTTON_GHOST)) {
                        page->delete_rp_confirm_open = false;
                    }
                    if (cui_button(ui, "Delete Restore Point", .icon = CUI_ICON_TRASH_2,
                                   .variant = CUI_BUTTON_DANGER)) {
                        if (repair_service_enqueue_delete_rp(page->service,
                                                             page->pending_delete_seq,
                                                             page->pending_delete_desc, NULL)) {
                            if (page->auto_open_log) page->drawer_open = true;
                        }
                        page->delete_rp_confirm_open = false;
                    }
                }
            }
        }
    }
}

/* ---------------- Main Repair Page Draw ---------------- */

void repair_page_draw(repair_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    if (!page || !ui) return;
    sync_service_state(page, ui, chrome, page->active_tab == REPAIR_TAB_RESTORE_POINTS);

    float pad_x = narrow ? 14.0f : 22.0f;

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL) {
        /* Top tab bar + Refresh + Log */
        cui_row(ui, .width = CUI_FILL, .pad_x = pad_x, .pad_y = 8,
                .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
            char rp_tab_label[40];
            if (page->status.rp_loaded && page->status.is_admin) {
                snprintf(rp_tab_label, sizeof rp_tab_label, "Restore Points (%zu)",
                         page->restore_points.count);
            } else {
                snprintf(rp_tab_label, sizeof rp_tab_label, "Restore Points");
            }
            const char *tab_labels[REPAIR_TAB_COUNT] = { "System Repair", rp_tab_label };
            static const char *const tab_icons[REPAIR_TAB_COUNT] = {
                CUI_ICON_SHIELD, CUI_ICON_HISTORY
            };

            cui_box(ui, .width = CUI_FILL, .min_width = narrow ? 180.0f : 260.0f) {
                cui_tabs(ui, "repair-tabs", tab_labels, REPAIR_TAB_COUNT,
                         &page->active_tab, .variant = CUI_TABS_PILL, .icons = tab_icons);
            }

            cui_row(ui, .gap = 6, .align = CUI_ALIGN_CENTER) {
                if (page->active_tab == REPAIR_TAB_RESTORE_POINTS) {
                    if (narrow) {
                        if (cui_icon_button(ui, CUI_ICON_REFRESH_CW, .size = CUI_SIZE_SM,
                                            .loading = page->status.rp_busy,
                                            .tooltip = "Refresh System Restore Points")) {
                            repair_service_request_rp_scan(page->service);
                        }
                    } else {
                        if (cui_button(ui, "Refresh", .icon = CUI_ICON_REFRESH_CW,
                                       .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                                       .loading = page->status.rp_busy,
                                       .tooltip = "Reload System Restore Points & Shadow Storage")) {
                            repair_service_request_rp_scan(page->service);
                        }
                    }
                }

                if (narrow) {
                    if (cui_icon_button(ui, CUI_ICON_TERMINAL, .size = CUI_SIZE_SM,
                                        .selected = page->drawer_open,
                                        .tooltip = "Toggle repair output log")) {
                        page->drawer_open = !page->drawer_open;
                    }
                } else {
                    if (cui_button(ui, "Log###rpr-log-btn", .icon = CUI_ICON_TERMINAL,
                                   .variant = page->drawer_open ? CUI_BUTTON_SECONDARY : CUI_BUTTON_GHOST,
                                   .size = CUI_SIZE_SM, .selected = page->drawer_open,
                                   .tooltip = "Toggle live repair output log")) {
                        page->drawer_open = !page->drawer_open;
                    }
                }
            }
        }
        cui_separator(ui);

        if (page->status.reboot_recommended && !page->reboot_banner_dismissed) {
            cui_box(ui, .width = CUI_FILL, .pad_x = pad_x, .pad_top = 10) {
                if (!cui_alert(ui, "Restart recommended",
                               .description = "Network stack or Windows Update reset completed. Restart Windows to finalize changes.",
                               .tone = CUI_TONE_WARNING, .dismissible = true)) {
                    page->reboot_banner_dismissed = true;
                }
            }
        }

        if (page->active_tab == REPAIR_TAB_RESTORE_POINTS) {
            draw_restore_points_tab(page, ui, chrome, narrow, pad_x);
        } else {
            draw_system_repair_tab(page, ui, chrome, narrow, pad_x);
        }

        draw_output_drawer(page, ui, narrow);
    }
}

/* ---------------- Command Palette Integration ---------------- */

static void cmd_repair_sfc(cui_ctx *ui, void *user) {
    repair_page_state *page = user;
    if (page && page->service && page->status.is_admin) {
        page->active_tab = REPAIR_TAB_SYSTEM;
        enqueue_task_ui(page, REPAIR_TASK_SFC_SCANNOW, ui, NULL);
    }
}

static void cmd_repair_dism(cui_ctx *ui, void *user) {
    repair_page_state *page = user;
    if (page && page->service && page->status.is_admin) {
        page->active_tab = REPAIR_TAB_SYSTEM;
        enqueue_task_ui(page, REPAIR_TASK_DISM_RESTORE, ui, NULL);
    }
}

static void cmd_repair_flush_dns(cui_ctx *ui, void *user) {
    repair_page_state *page = user;
    if (page && page->service) {
        page->active_tab = REPAIR_TAB_SYSTEM;
        enqueue_task_ui(page, REPAIR_TASK_NET_FLUSH_DNS, ui, NULL);
    }
}

static void cmd_repair_icon_cache(cui_ctx *ui, void *user) {
    repair_page_state *page = user;
    if (page && page->service) {
        page->active_tab = REPAIR_TAB_SYSTEM;
        enqueue_task_ui(page, REPAIR_TASK_ICON_THUMB_CACHE, ui, NULL);
    }
}

static void cmd_repair_store_cache(cui_ctx *ui, void *user) {
    repair_page_state *page = user;
    if (page && page->service) {
        page->active_tab = REPAIR_TAB_SYSTEM;
        enqueue_task_ui(page, REPAIR_TASK_STORE_CACHE, ui, NULL);
    }
}

static void cmd_repair_time_sync(cui_ctx *ui, void *user) {
    repair_page_state *page = user;
    if (page && page->service && page->status.is_admin) {
        page->active_tab = REPAIR_TAB_SYSTEM;
        enqueue_task_ui(page, REPAIR_TASK_TIME_SYNC, ui, NULL);
    }
}

static void cmd_repair_chkdsk(cui_ctx *ui, void *user) {
    repair_page_state *page = user;
    if (page && page->service && page->status.is_admin) {
        page->active_tab = REPAIR_TAB_SYSTEM;
        enqueue_task_ui(page, REPAIR_TASK_CHKDSK_CHECK, ui, NULL);
    }
}

static void cmd_repair_restore_points(cui_ctx *ui, void *user) {
    (void)ui;
    repair_page_state *page = user;
    if (page) {
        page->active_tab = REPAIR_TAB_RESTORE_POINTS;
        if (page->service && !page->screenshot_mode) {
            repair_service_request_rp_scan(page->service);
        }
    }
}

static void cmd_repair_toggle_log(cui_ctx *ui, void *user) {
    (void)ui;
    repair_page_state *page = user;
    if (page) page->drawer_open = !page->drawer_open;
}

void repair_page_provide_palette_commands(repair_page_state *page, app_palette_builder *builder) {
    if (!page || !builder) return;
    app_palette_add(builder, &(app_palette_command){
        .title = "Repair: Run System File Checker (sfc /scannow)",
        .icon = CUI_ICON_SHIELD,
        .group = "Repair",
        .on_trigger = cmd_repair_sfc,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Repair: Run DISM /RestoreHealth",
        .icon = CUI_ICON_SHIELD,
        .group = "Repair",
        .on_trigger = cmd_repair_dism,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Repair: Flush DNS Resolver Cache",
        .icon = CUI_ICON_WIFI,
        .group = "Repair",
        .on_trigger = cmd_repair_flush_dns,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Repair: Rebuild Icon & Thumbnail Cache",
        .icon = CUI_ICON_IMAGE,
        .group = "Repair",
        .on_trigger = cmd_repair_icon_cache,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Repair: Reset Microsoft Store & WinGet Cache",
        .icon = CUI_ICON_REFRESH_CW,
        .group = "Repair",
        .on_trigger = cmd_repair_store_cache,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Repair: Force Windows Time (NTP) Sync",
        .icon = CUI_ICON_CLOCK,
        .group = "Repair",
        .on_trigger = cmd_repair_time_sync,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Repair: Check System Drive Integrity (CHKDSK)",
        .icon = CUI_ICON_DATABASE,
        .group = "Repair",
        .on_trigger = cmd_repair_chkdsk,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Repair: Manage System Restore Points",
        .icon = CUI_ICON_HISTORY,
        .group = "Repair",
        .on_trigger = cmd_repair_restore_points,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Repair: Toggle Output Log Drawer",
        .icon = CUI_ICON_TERMINAL,
        .group = "Repair",
        .on_trigger = cmd_repair_toggle_log,
        .user = page,
    });
}
