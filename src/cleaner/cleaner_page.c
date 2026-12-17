#include "cleaner_page.h"
#include "platform.h"
#include <cui/cui_app.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CLEANER_TERM_TEXT_CAP  (192 * 1024)
#define CLEANER_TERM_LINE_CAP  4096

/* ---------------- Helpers ---------------- */

static void apply_safe_selection(cleaner_page_state *page) {
    for (size_t i = 0; i < page->target_count; ++i) {
        const cleaner_target *t = &page->targets[i];
        page->selected[i] = t->default_selected && (!t->needs_admin || page->status.is_admin);
    }
    page->selection_initialized = true;
}

static void trigger_relaunch_admin(cui_ctx *ui, app_chrome *chrome) {
    bool cancelled = false;
    const char *settings_path = chrome ? chrome->cli.settings_path : NULL;
    bool sw = chrome ? chrome->cli.software_renderer : false;
    if (app_relaunch_as_admin("cleaner", settings_path, sw, &cancelled)) {
        cui_app_quit(NULL);
    } else if (chrome && ui) {
        app_chrome_notify(chrome, ui,
                          cancelled ? "Administrator elevation cancelled."
                                    : "Could not restart WinKit as Administrator.",
                          cancelled ? CUI_TONE_INFO : CUI_TONE_DANGER);
    }
}

static const cleaner_target *find_target_by_id(const cleaner_page_state *page, const char *id) {
    if (!page || !id || !id[0]) return NULL;
    for (size_t i = 0; i < page->target_count; ++i) {
        if (cleaner_str_eq_ci(page->targets[i].id, id)) return &page->targets[i];
    }
    return NULL;
}

/* ---------------- Sorting ---------------- */

typedef struct {
    const cleaner_target *targets;
    int col;
    bool desc;
} cleaner_sort_ctx;

static cleaner_sort_ctx g_cln_sort;

static int cmp_target_indices(const void *pa, const void *pb) {
    int ia = *(const int *)pa;
    int ib = *(const int *)pb;
    const cleaner_target *a = &g_cln_sort.targets[ia];
    const cleaner_target *b = &g_cln_sort.targets[ib];
    int cmp = 0;
    switch (g_cln_sort.col) {
    case 0: cmp = _stricmp(a->name, b->name); break;
    case 1: cmp = (int)a->category - (int)b->category; break;
    case 2: cmp = (int)a->risk - (int)b->risk; break;
    case 3:
        if (a->file_count < b->file_count) cmp = -1;
        else if (a->file_count > b->file_count) cmp = 1;
        break;
    case 4:
    default:
        if (a->reclaimable_bytes < b->reclaimable_bytes) cmp = -1;
        else if (a->reclaimable_bytes > b->reclaimable_bytes) cmp = 1;
        break;
    }
    if (cmp == 0) cmp = _stricmp(a->name, b->name);
    return g_cln_sort.desc ? -cmp : cmp;
}

/* ---------------- Service sync ---------------- */

static void sync_service_state(cleaner_page_state *page, cui_ctx *ui, app_chrome *chrome,
                               bool start_if_needed) {
    if (!page || !page->service) return;

    if (start_if_needed && !page->initial_scan_started && !page->screenshot_mode) {
        page->initial_scan_started = true;
        cleaner_service_request_scan(page->service, page->skip_recent_24h);
    }

    cleaner_service_get_status(page->service, &page->status);

    if (page->status.generation != page->synced_generation) {
        page->synced_generation = page->status.generation;
        bool prev_sel[CLEANER_MAX_TARGETS];
        char prev_ids[CLEANER_MAX_TARGETS][48];
        size_t prev_count = page->target_count;
        for (size_t i = 0; i < prev_count; ++i) {
            prev_sel[i] = page->selected[i];
            snprintf(prev_ids[i], sizeof prev_ids[i], "%s", page->targets[i].id);
        }

        page->target_count = cleaner_service_copy_targets(page->service, page->targets, CLEANER_MAX_TARGETS);
        if (!page->selection_initialized) {
            apply_safe_selection(page);
        } else {
            bool next_sel[CLEANER_MAX_TARGETS] = { 0 };
            for (size_t i = 0; i < page->target_count; ++i) {
                next_sel[i] = page->targets[i].default_selected;
                for (size_t j = 0; j < prev_count; ++j) {
                    if (cleaner_str_eq_ci(page->targets[i].id, prev_ids[j])) {
                        next_sel[i] = prev_sel[j];
                        break;
                    }
                }
            }
            memcpy(page->selected, next_sel, sizeof next_sel);
        }
    }

    char chunk[4096];
    for (int iter = 0; iter < 16; ++iter) {
        size_t got = cleaner_service_drain_output(page->service, chunk, sizeof chunk);
        if (got == 0) break;
        if (page->term_text && page->term_lines) {
            cui_terminal_write(&page->term, chunk, (int)got);
            page->has_term_output = true;
        }
    }

    cleaner_event ev;
    while (cleaner_service_pop_event(page->service, &ev)) {
        if (chrome && ui) {
            cui_tone tone = ev.cancelled ? CUI_TONE_WARNING
                          : (ev.is_dry_run ? CUI_TONE_INFO
                          : (ev.had_errors ? CUI_TONE_WARNING : CUI_TONE_SUCCESS));
            app_chrome_notify(chrome, ui, ev.summary, tone);
        }
    }

    if (ui && cleaner_service_is_busy(page->service)) {
        cui_request_wakeup(ui, 0.08f);
    }
}

/* ---------------- Lifecycle ---------------- */

void cleaner_page_init(cleaner_page_state *page, bool screenshot_mode) {
    if (!page) return;
    memset(page, 0, sizeof *page);
    page->screenshot_mode = screenshot_mode;
    page->skip_recent_24h = true;
    page->auto_open_log = true;
    page->sort.column = 4; /* Sort by Reclaimable Size descending */
    page->sort.descending = true;

    page->term_text = malloc(CLEANER_TERM_TEXT_CAP);
    page->term_lines = malloc(CLEANER_TERM_LINE_CAP * sizeof *page->term_lines);
    if (page->term_text && page->term_lines) {
        cui_terminal_init(&page->term, page->term_text, CLEANER_TERM_TEXT_CAP,
                          page->term_lines, CLEANER_TERM_LINE_CAP);
        cui_terminal_printf(&page->term,
                            "\x1b[2mReady. Disk analysis and cleanup progress stream here.\x1b[0m\n");
    }

    page->service = cleaner_service_create();
    if (page->service) {
        cleaner_service_get_status(page->service, &page->status);
        page->target_count = cleaner_service_copy_targets(page->service, page->targets, CLEANER_MAX_TARGETS);
        page->synced_generation = page->status.generation;
        apply_safe_selection(page);
    }
}

void cleaner_page_shutdown(cleaner_page_state *page) {
    if (!page) return;
    if (page->service) {
        cleaner_service_destroy(page->service);
        page->service = NULL;
    }
    free(page->term_text);
    free(page->term_lines);
    page->term_text = NULL;
    page->term_lines = NULL;
}

void cleaner_page_tick_background(cleaner_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    sync_service_state(page, ui, chrome, false);
}

void cleaner_page_focus_search(cleaner_page_state *page) {
    if (page) page->focus_search_pending = true;
}

const char *cleaner_page_sidebar_badge(cleaner_page_state *page) {
    if (!page || !page->status.scan_loaded) return NULL;
    if (cleaner_format_badge_bytes(page->status.total_reclaimable_bytes,
                                   page->badge_buf, sizeof page->badge_buf)) {
        return page->badge_buf;
    }
    return NULL;
}

/* ---------------- UI Subsections ---------------- */

static void draw_summary_strip(cleaner_page_state *page, cui_ctx *ui, bool narrow,
                               size_t sel_count, uint64_t sel_bytes) {
    char total_sz[32], sel_sz[32], freed_sz[32], free_sz[32], drv_total[32];
    cleaner_format_bytes(page->status.total_reclaimable_bytes, total_sz, sizeof total_sz);
    cleaner_format_bytes(sel_bytes, sel_sz, sizeof sel_sz);
    cleaner_format_bytes(page->status.session_freed_bytes, freed_sz, sizeof freed_sz);
    cleaner_format_bytes(page->status.sys_drive.free_bytes, free_sz, sizeof free_sz);
    cleaner_format_bytes(page->status.sys_drive.total_bytes, drv_total, sizeof drv_total);

    if (narrow) {
        cui_card(ui, .pad = 10, .gap = 6) {
            cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER, .wrap = true) {
                char buf[64];
                snprintf(buf, sizeof buf, "Reclaimable: %s", page->status.scan_loaded ? total_sz : "—");
                cui_badge(ui, buf, .tone = page->status.total_reclaimable_bytes > 0 ? CUI_TONE_ACCENT : CUI_TONE_NEUTRAL,
                          .size = CUI_SIZE_SM);
                snprintf(buf, sizeof buf, "Selected: %s (%zu)", sel_sz, sel_count);
                cui_badge(ui, buf, .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
                if (page->status.session_freed_bytes > 0) {
                    snprintf(buf, sizeof buf, "Freed: %s", freed_sz);
                    cui_badge(ui, buf, .tone = CUI_TONE_SUCCESS, .size = CUI_SIZE_SM);
                }
            }
        }
        return;
    }

    cui_box(ui, .dir = CUI_GRID, .columns = 3, .min_column_width = 190.0f, .gap = 10) {
        /* Card 1: Reclaimable Space */
        cui_card(ui, .pad = 10, .gap = 4) {
            cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
                cui_icon(ui, CUI_ICON_SPARKLES, 15, CUI_COLOR_ACCENT);
                cui_text(ui, "Reclaimable Space", .font = CUI_FONT_MEDIUM, .size = 13, .nowrap = true);
                cui_spacer(ui);
                if (page->status.scan_busy) cui_spinner(ui, 13);
            }
            cui_text(ui, page->status.scan_loaded ? total_sz
                         : (page->status.scan_busy ? "Scanning…" : "Not analyzed"),
                     .font = CUI_FONT_DISPLAY, .size = 20, .tabular = true, .nowrap = true);
            char meta[96];
            if (page->status.scan_loaded) {
                snprintf(meta, sizeof meta, "Selected: %s (%zu target%s)",
                         sel_sz, sel_count, sel_count == 1 ? "" : "s");
            } else if (page->status.scan_busy) {
                snprintf(meta, sizeof meta, "Measuring temp folders and caches…");
            } else {
                snprintf(meta, sizeof meta, "Click Analyze to scan reclaimable space.");
            }
            cui_text(ui, meta, .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
        }

        /* Card 2: Freed This Session */
        cui_card(ui, .pad = 10, .gap = 4) {
            cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
                cui_icon(ui, CUI_ICON_CIRCLE_CHECK, 15, CUI_COLOR_SUCCESS);
                cui_text(ui, "Freed This Session", .font = CUI_FONT_MEDIUM, .size = 13, .nowrap = true);
                cui_spacer(ui);
                if (page->status.clean_busy) cui_spinner(ui, 13);
            }
            cui_text(ui, freed_sz, .font = CUI_FONT_DISPLAY, .size = 20, .tabular = true, .nowrap = true);
            char meta[96];
            if (page->status.session_deleted_files > 0) {
                snprintf(meta, sizeof meta, "%llu files removed · %llu locked skipped",
                         (unsigned long long)page->status.session_deleted_files,
                         (unsigned long long)page->status.session_skipped_files);
            } else {
                snprintf(meta, sizeof meta, "Dry run previews without deleting files.");
            }
            cui_text(ui, meta, .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
        }

        /* Card 3: System Drive */
        cui_card(ui, .pad = 10, .gap = 5) {
            cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
                cui_icon(ui, CUI_ICON_DATABASE, 15, CUI_COLOR_TEXT_SECONDARY);
                char drv_title[48];
                snprintf(drv_title, sizeof drv_title, "System Drive (%s)",
                         page->status.sys_drive.valid ? page->status.sys_drive.drive_label : "C:");
                cui_text(ui, drv_title, .font = CUI_FONT_MEDIUM, .size = 13, .nowrap = true);
                cui_spacer(ui);
                cui_badge(ui, page->status.is_admin ? "Admin" : "Standard",
                          .tone = page->status.is_admin ? CUI_TONE_SUCCESS : CUI_TONE_NEUTRAL,
                          .dot = page->status.is_admin, .size = CUI_SIZE_SM);
            }
            if (page->status.sys_drive.valid && page->status.sys_drive.total_bytes > 0) {
                float pct = (float)((double)page->status.sys_drive.used_bytes /
                                    (double)page->status.sys_drive.total_bytes);
                cui_tone bar_tone = pct >= 0.90f ? CUI_TONE_DANGER
                                  : (pct >= 0.78f ? CUI_TONE_WARNING : CUI_TONE_ACCENT);
                cui_progress(ui, pct, .width = CUI_FILL, .height = 6, .tone = bar_tone);
                char meta[96];
                snprintf(meta, sizeof meta, "%s free of %s", free_sz, drv_total);
                cui_text(ui, meta, .size = 11.5f, .color = CUI_COLOR_TEXT_SECONDARY,
                         .tabular = true, .nowrap = true);
            } else {
                cui_muted(ui, "Disk space unavailable.");
            }
        }
    }
}

static void draw_inspector_sheet(cleaner_page_state *page, cui_ctx *ui, bool narrow) {
    if (!page->inspector_open) return;
    const cleaner_target *t = find_target_by_id(page, page->inspector_target_id);
    const char *title = t ? t->name : "Target Details";
    float sheet_w = narrow ? 310.0f : 420.0f;

    cui_sheet(ui, title, &page->inspector_open, .side = CUI_SIDE_RIGHT, .size = sheet_w) {
        cui_id_scope(ui, "cleaner-inspector") {
            if (!t) {
                cui_empty_state(ui, "Target not found", .icon = CUI_ICON_SPARKLES);
            } else {
                cui_scroll(ui, .id = "cleaner-insp-scroll", .width = CUI_FILL, .height = CUI_FILL, .gap = 12) {
                    cui_row(ui, .width = CUI_FILL, .gap = 6, .wrap = true, .align = CUI_ALIGN_CENTER) {
                        cui_badge(ui, cleaner_category_label(t->category),
                                  .icon = cleaner_category_icon(t->category),
                                  .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                        cui_badge(ui, cleaner_risk_label(t->risk),
                                  .tone = t->risk == CLEANER_RISK_SAFE ? CUI_TONE_SUCCESS : CUI_TONE_WARNING,
                                  .size = CUI_SIZE_SM);
                        if (t->needs_admin) {
                            cui_badge(ui, "Admin", .icon = CUI_ICON_SHIELD,
                                      .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
                        }
                    }

                    cui_text(ui, t->description, .size = 12.5f, .color = CUI_COLOR_TEXT_SECONDARY);

                    cui_card(ui, .pad = 12, .gap = 6) {
                        cui_label(ui, "Analysis Summary");
                        char sz[32];
                        cleaner_format_bytes(t->reclaimable_bytes, sz, sizeof sz);
                        cui_row(ui, .width = CUI_FILL, .gap = 8) {
                            cui_text(ui, "Reclaimable", .size = 12, .color = CUI_COLOR_TEXT_MUTED, .width = CUI_PX(110));
                            cui_text(ui, t->kind == CLEANER_KIND_COMMAND ? "Command utility" : sz,
                                     .font = CUI_FONT_MEDIUM, .size = 12, .tabular = true);
                        }
                        if (t->kind != CLEANER_KIND_COMMAND) {
                            char fbuf[48];
                            snprintf(fbuf, sizeof fbuf, "%llu", (unsigned long long)t->file_count);
                            cui_row(ui, .width = CUI_FILL, .gap = 8) {
                                cui_text(ui, "Files / Items", .size = 12, .color = CUI_COLOR_TEXT_MUTED, .width = CUI_PX(110));
                                cui_text(ui, fbuf, .font = CUI_FONT_MEDIUM, .size = 12, .tabular = true);
                            }
                        }
                        if (t->file_pattern[0]) {
                            cui_row(ui, .width = CUI_FILL, .gap = 8) {
                                cui_text(ui, "Pattern", .size = 12, .color = CUI_COLOR_TEXT_MUTED, .width = CUI_PX(110));
                                cui_code(ui, t->file_pattern);
                            }
                        }
                        if (t->status_note[0]) {
                            cui_row(ui, .width = CUI_FILL, .gap = 8) {
                                cui_text(ui, "Status", .size = 12, .color = CUI_COLOR_TEXT_MUTED, .width = CUI_PX(110));
                                cui_text(ui, t->status_note, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY, .width = CUI_FILL);
                            }
                        }
                    }

                    if (t->kind == CLEANER_KIND_COMMAND) {
                        cui_card(ui, .pad = 12, .gap = 6) {
                            cui_label(ui, "System Command");
                            cui_text(ui, t->command, .font = CUI_FONT_MONO, .size = 11.5f,
                                     .color = CUI_COLOR_TEXT_SECONDARY);
                        }
                    } else if (t->kind == CLEANER_KIND_DIRS) {
                        cui_card(ui, .pad = 12, .gap = 8) {
                            cui_label(ui, "Target Folders");
                            if (t->path_count == 0) {
                                cui_muted(ui, "No matching folders detected on this PC.");
                            } else {
                                for (size_t i = 0; i < t->path_count; ++i) {
                                    cui_push_id_int(ui, (int)i);
                                    cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                                        cui_text(ui, t->paths[i], .font = CUI_FONT_MONO, .size = 11,
                                                 .color = CUI_COLOR_TEXT_SECONDARY, .width = CUI_FILL);
                                        if (cui_icon_button(ui, CUI_ICON_FOLDER_OPEN, .size = CUI_SIZE_SM,
                                                            .tooltip = "Open folder in Explorer")) {
                                            cui_app_open_url(t->paths[i]);
                                        }
                                    }
                                    cui_pop_id(ui);
                                }
                            }
                        }
                    }

                    if (t->respect_recent_filter) {
                        cui_alert(ui, "Active-file protection",
                                  .description = "Locked files and (when enabled) files modified within the last 24 hours are skipped automatically.",
                                  .tone = CUI_TONE_INFO);
                    }
                }
            }
        }
    }
}

static void draw_output_drawer(cleaner_page_state *page, cui_ctx *ui) {
    bool busy = page->status.scan_busy || page->status.clean_busy;
    if (!page->drawer_open && !busy && !page->has_term_output) return;

    cui_vec2 vp = cui_viewport_size(ui);
    cui_separator(ui);
    cui_column(ui, .width = CUI_FILL, .bg = CUI_COLOR_SURFACE_MUTED) {
        cui_row(ui, .width = CUI_FILL, .pad_x = 12, .pad_y = 6,
                .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
            if (cui_icon_button(ui, page->drawer_open ? CUI_ICON_CHEVRON_DOWN : CUI_ICON_CHEVRON_UP,
                                .size = CUI_SIZE_SM,
                                .tooltip = page->drawer_open ? "Collapse output log" : "Expand output log")) {
                page->drawer_open = !page->drawer_open;
            }

            if (busy) {
                cui_spinner(ui, 14);
                char summary[160];
                if (page->status.clean_busy) {
                    snprintf(summary, sizeof summary, "%s: %s (%zu/%zu)…",
                             page->status.clean_dry_run ? "Dry run" : "Cleaning",
                             page->status.active_target_name[0] ? page->status.active_target_name : "Working",
                             page->status.clean_done_count + 1 <= page->status.clean_total_count
                                 ? page->status.clean_done_count + 1 : page->status.clean_total_count,
                             page->status.clean_total_count);
                } else {
                    snprintf(summary, sizeof summary, "Analyzing: %s…",
                             page->status.active_target_name[0] ? page->status.active_target_name : "Scanning");
                }
                cui_text(ui, summary, .font = CUI_FONT_MEDIUM, .size = 12, .nowrap = true);
                if (vp.x >= 600.0f) {
                    if (page->status.clean_busy && page->status.clean_total_count > 0) {
                        float frac = (float)page->status.clean_done_count /
                                     (float)page->status.clean_total_count;
                        cui_progress(ui, frac, .width = CUI_PX(96), .height = 5);
                    } else {
                        cui_progress(ui, 0.0f, .indeterminate = true, .width = CUI_PX(84), .height = 5);
                    }
                }
            } else {
                cui_icon(ui, CUI_ICON_TERMINAL, 14, CUI_COLOR_TEXT_SECONDARY);
                cui_text(ui, "Cleaner output log", .font = CUI_FONT_MEDIUM, .size = 12, .nowrap = true);
            }

            cui_spacer(ui);

            if (busy) {
                if (cui_button(ui, "Cancel", .variant = CUI_BUTTON_DANGER, .size = CUI_SIZE_SM,
                               .icon = CUI_ICON_X)) {
                    cleaner_service_cancel(page->service);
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
            float body_h = fmaxf(140.0f, fminf(vp.y * 0.28f, 230.0f));
            cui_box(ui, .width = CUI_FILL, .height = CUI_PX(body_h), .pad = 6) {
                cui_terminal_result tr = cui_terminal(ui, "cleaner-terminal",
                                                      &page->term, .height = -1,
                                                      .size = 12, .no_input = true);
                if (tr.link) cui_app_open_url(tr.link);
            }
        }
    }
}

/* ---------------- Main Cleaner Page Draw ---------------- */

void cleaner_page_draw(cleaner_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    if (!page || !ui) return;
    sync_service_state(page, ui, chrome, true);

    float pad_x = narrow ? 14.0f : 22.0f;
    bool busy = page->status.scan_busy || page->status.clean_busy;

    /* Compute selection stats */
    size_t sel_count = 0;
    uint64_t sel_bytes = 0;
    size_t sel_needs_admin = 0;
    for (size_t i = 0; i < page->target_count; ++i) {
        if (page->selected[i]) {
            sel_count++;
            sel_bytes += page->targets[i].reclaimable_bytes;
            if (page->targets[i].needs_admin && !page->status.is_admin) sel_needs_admin++;
        }
    }

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL) {
        /* Top category filter tabs + Analyze + Options + Log */
        cui_row(ui, .width = CUI_FILL, .pad_x = pad_x, .pad_y = 8,
                .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
            static const char *const cat_tabs[CLEANER_CAT_COUNT + 1] = {
                "All", "System", "Caches", "Browsers", "Apps"
            };
            static const char *const cat_icons[CLEANER_CAT_COUNT + 1] = {
                CUI_ICON_SPARKLES, CUI_ICON_SERVER, CUI_ICON_LAYERS, CUI_ICON_GLOBE, CUI_ICON_PACKAGE
            };
            cui_box(ui, .width = CUI_FILL, .min_width = narrow ? 150.0f : 240.0f) {
                if (narrow) {
                    cui_select(ui, "cleaner-cat-select", cat_tabs, CLEANER_CAT_COUNT + 1,
                               &page->active_category, .icons = cat_icons, .width = CUI_FILL);
                } else {
                    cui_tabs(ui, "cleaner-cat-tabs", cat_tabs, CLEANER_CAT_COUNT + 1,
                             &page->active_category, .variant = CUI_TABS_PILL, .icons = cat_icons);
                }
            }

            cui_row(ui, .gap = 6, .align = CUI_ALIGN_CENTER) {
                if (narrow) {
                    if (cui_icon_button(ui, CUI_ICON_REFRESH_CW, .size = CUI_SIZE_SM,
                                        .loading = page->status.scan_busy,
                                        .disabled = page->status.clean_busy,
                                        .tooltip = "Analyze reclaimable space")) {
                        cleaner_service_request_scan(page->service, page->skip_recent_24h);
                    }
                } else {
                    if (cui_button(ui, "Analyze", .icon = CUI_ICON_REFRESH_CW,
                                   .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                                   .loading = page->status.scan_busy,
                                   .disabled = page->status.clean_busy,
                                   .tooltip = "Scan all cleanup targets without deleting files")) {
                        cleaner_service_request_scan(page->service, page->skip_recent_24h);
                    }
                }

                if (cui_icon_button(ui, CUI_ICON_SLIDERS_HORIZONTAL, .size = CUI_SIZE_SM,
                                    .tooltip = "Cleaner options")) {
                    cui_popover_toggle(ui, "cleaner-options-popover");
                }
                cui_popover(ui, "cleaner-options-popover", .placement = CUI_PLACE_BOTTOM_END,
                            .width = 300, .pad = 14, .gap = 10) {
                    cui_label(ui, "Cleaner options");
                    if (cui_switch(ui, "Skip temp files newer than 24h", &page->skip_recent_24h,
                                   .description = "Avoid deleting recently written temporary files from active installers")) {
                        if (!busy) cleaner_service_request_scan(page->service, page->skip_recent_24h);
                    }
                    cui_switch(ui, "Auto-open output log", &page->auto_open_log,
                               .description = "Show the live output drawer when cleaning starts");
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
                                        .selected = page->drawer_open,
                                        .tooltip = "Toggle cleaner output log")) {
                        page->drawer_open = !page->drawer_open;
                    }
                } else {
                    if (cui_button(ui, "Log###cln-log-btn", .icon = CUI_ICON_TERMINAL,
                                   .variant = page->drawer_open ? CUI_BUTTON_SECONDARY : CUI_BUTTON_GHOST,
                                   .size = CUI_SIZE_SM, .selected = page->drawer_open,
                                   .tooltip = "Toggle live cleaner output log")) {
                        page->drawer_open = !page->drawer_open;
                    }
                }
            }
        }
        cui_separator(ui);

        /* Body */
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .pad_x = pad_x, .pad_top = 12, .pad_bottom = 12, .gap = 10) {
            draw_summary_strip(page, ui, narrow, sel_count, sel_bytes);

            if (sel_needs_admin > 0 && !page->status.is_admin) {
                cui_row(ui, .width = CUI_FILL, .pad_x = 12, .pad_y = 8, .gap = 10, .radius = 8,
                        .bg = CUI_COLOR_SURFACE_MUTED, .border = 1,
                        .border_color = CUI_COLOR_BORDER_SUBTLE, .align = CUI_ALIGN_CENTER, .wrap = true) {
                    cui_icon(ui, CUI_ICON_SHIELD, 15, CUI_COLOR_WARNING);
                    char msg[160];
                    snprintf(msg, sizeof msg,
                             "%zu selected target%s require Administrator rights (Windows Temp, Update Cache, DISM).",
                             sel_needs_admin, sel_needs_admin == 1 ? "" : "s");
                    cui_text(ui, msg, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY, .width = CUI_FILL);
                    if (cui_button(ui, "Restart as Administrator", .icon = CUI_ICON_SHIELD,
                                   .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM)) {
                        trigger_relaunch_admin(ui, chrome);
                    }
                }
            }

            /* Toolbar */
            cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
                cui_box(ui, .width = CUI_FILL, .min_width = narrow ? 160.0f : 200.0f) {
                    cui_search(ui, "cleaner-search", page->filter, sizeof page->filter,
                               .placeholder = "Filter cleanup targets by name, folder, or category…",
                               .width = CUI_FILL);
                    if (page->focus_search_pending) {
                        cui_set_focus(ui, cui_last_id(ui));
                        page->focus_search_pending = false;
                    }
                }

                if (cui_button(ui, "Safe Defaults", .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                               .disabled = busy)) {
                    apply_safe_selection(page);
                }
                if (cui_button(ui, "Select All", .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                               .disabled = busy)) {
                    for (size_t i = 0; i < page->target_count; ++i) page->selected[i] = true;
                }
                if (cui_button(ui, "Clear", .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                               .disabled = busy || sel_count == 0)) {
                    memset(page->selected, 0, sizeof page->selected);
                }

                if (cui_button(ui, "Dry Run", .icon = CUI_ICON_EYE,
                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                               .disabled = busy || sel_count == 0,
                               .tooltip = "Preview what would be cleaned without deleting any files")) {
                    if (cleaner_service_request_clean(page->service, page->selected,
                                                      page->target_count, true, page->skip_recent_24h)) {
                        page->drawer_open = true;
                    }
                }

                char clean_btn[64];
                if (sel_count > 0) {
                    char sz[32];
                    cleaner_format_bytes(sel_bytes, sz, sizeof sz);
                    snprintf(clean_btn, sizeof clean_btn, "Clean (%zu · %s)###cln-run", sel_count, sz);
                } else {
                    snprintf(clean_btn, sizeof clean_btn, "Clean Selected###cln-run");
                }
                if (cui_button(ui, clean_btn, .icon = CUI_ICON_SPARKLES,
                               .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM,
                               .disabled = busy || sel_count == 0,
                               .loading = page->status.clean_busy && !page->status.clean_dry_run)) {
                    cui_popover_open(ui, "cleaner-confirm-clean");
                }
                char confirm_desc[192];
                char sel_sz[32];
                cleaner_format_bytes(sel_bytes, sel_sz, sizeof sel_sz);
                snprintf(confirm_desc, sizeof confirm_desc,
                         "Permanently clean %zu selected target%s (~%s)? Locked or in-use files will be safely skipped.",
                         sel_count, sel_count == 1 ? "" : "s", sel_sz);
                if (cui_confirm_popover(ui, "cleaner-confirm-clean",
                                        .title = "Confirm Disk Cleanup",
                                        .description = confirm_desc,
                                        .confirm_label = "Clean Now",
                                        .danger = true)) {
                    if (cleaner_service_request_clean(page->service, page->selected,
                                                      page->target_count, false, page->skip_recent_24h)) {
                        if (page->auto_open_log) page->drawer_open = true;
                    }
                }
            }

            /* Build filtered & sorted rows */
            size_t view_count = 0;
            for (size_t i = 0; i < page->target_count; ++i) {
                const cleaner_target *t = &page->targets[i];
                if (page->active_category > 0 &&
                    t->category != (cleaner_category)(page->active_category - 1)) {
                    continue;
                }
                if (page->filter[0]) {
                    bool match = cleaner_str_contains_ci(t->name, page->filter) ||
                                 cleaner_str_contains_ci(t->description, page->filter) ||
                                 cleaner_str_contains_ci(cleaner_category_label(t->category), page->filter);
                    for (size_t p = 0; !match && p < t->path_count; ++p) {
                        if (cleaner_str_contains_ci(t->paths[p], page->filter)) match = true;
                    }
                    if (!match) continue;
                }
                page->view_indices[view_count++] = (int)i;
            }

            if (view_count > 1) {
                g_cln_sort.targets = page->targets;
                g_cln_sort.col = page->sort.column;
                g_cln_sort.desc = page->sort.descending;
                qsort(page->view_indices, view_count, sizeof(int), cmp_target_indices);
            }
            for (size_t r = 0; r < view_count; ++r) {
                page->view_sel[r] = page->selected[page->view_indices[r]];
            }

            if (view_count == 0) {
                cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                           .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
                    cui_empty_state(ui, "No matching cleanup targets",
                                    .icon = CUI_ICON_FILTER,
                                    .description = "Clear the search filter or switch categories to see all targets.");
                }
            } else {
                static const cui_grid_column cols[] = {
                    { "Target",      280, CUI_TEXT_LEFT, true,  false, 0 },
                    { "Category",    105, CUI_TEXT_LEFT, true,  false, 2 },
                    { "Safety",      125, CUI_TEXT_LEFT, true,  false, 2 },
                    { "Files",        85, CUI_TEXT_END,  true,  false, 3 },
                    { "Reclaimable", 110, CUI_TEXT_END,  true,  false, 1 },
                    { "Actions",      84, CUI_TEXT_END,  false, true,  0 },
                };

                int first = 0, last = 0;
                if (cui_data_grid_begin(ui, "cleaner-targets-grid", cols, 6, (int)view_count,
                                        &first, &last, .height = CUI_FILL, .row_height = 46,
                                        .striped = true, .selected = page->view_sel,
                                        .sort = &page->sort)) {
                    for (int r = first; r < last; ++r) {
                        const cleaner_target *t = &page->targets[page->view_indices[r]];
                        cui_data_grid_row(ui, r);

                        /* Col 0: Target */
                        cui_data_grid_cell(ui);
                        cui_icon(ui, cleaner_category_icon(t->category), 16, CUI_COLOR_TEXT_SECONDARY);
                        cui_column(ui, .width = CUI_FILL, .gap = 1) {
                            cui_text(ui, t->name, .font = CUI_FONT_MEDIUM, .size = 12,
                                     .nowrap = true, .width = CUI_FILL);
                            cui_text(ui, t->status_note[0] ? t->status_note : t->description,
                                     .size = 11, .color = CUI_COLOR_TEXT_MUTED,
                                     .nowrap = true, .width = CUI_FILL);
                        }

                        /* Col 1: Category */
                        cui_data_grid_cell(ui);
                        cui_badge(ui, cleaner_category_label(t->category),
                                  .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);

                        /* Col 2: Safety & Admin */
                        cui_data_grid_cell(ui);
                        cui_row(ui, .gap = 4, .align = CUI_ALIGN_CENTER) {
                            cui_badge(ui, cleaner_risk_label(t->risk),
                                      .tone = t->risk == CLEANER_RISK_SAFE ? CUI_TONE_SUCCESS : CUI_TONE_WARNING,
                                      .size = CUI_SIZE_SM);
                            if (t->needs_admin) {
                                cui_badge(ui, "Admin", .tone = page->status.is_admin ? CUI_TONE_NEUTRAL : CUI_TONE_INFO,
                                          .size = CUI_SIZE_SM);
                            }
                        }

                        /* Col 3: Files */
                        cui_data_grid_cell(ui);
                        cui_spacer(ui);
                        if (t->kind == CLEANER_KIND_COMMAND) {
                            cui_text(ui, "Cmd", .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
                        } else if (!t->scanned) {
                            cui_text(ui, "—", .size = 12, .color = CUI_COLOR_TEXT_MUTED);
                        } else {
                            char fbuf[32];
                            snprintf(fbuf, sizeof fbuf, "%llu", (unsigned long long)t->file_count);
                            cui_text(ui, fbuf, .size = 12, .tabular = true,
                                     .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
                        }

                        /* Col 4: Reclaimable */
                        cui_data_grid_cell(ui);
                        cui_spacer(ui);
                        if (t->kind == CLEANER_KIND_COMMAND) {
                            cui_text(ui, "On run", .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
                        } else if (!t->scanned) {
                            cui_text(ui, "—", .size = 12, .color = CUI_COLOR_TEXT_MUTED);
                        } else {
                            char sz[32];
                            cleaner_format_bytes(t->reclaimable_bytes, sz, sizeof sz);
                            cui_text(ui, sz, .font = t->reclaimable_bytes > 0 ? CUI_FONT_MEDIUM : CUI_FONT_BODY,
                                     .size = 12, .tabular = true,
                                     .color = t->reclaimable_bytes > 0 ? CUI_COLOR_ACCENT : CUI_COLOR_TEXT_MUTED,
                                     .nowrap = true);
                        }

                        /* Col 5: Actions */
                        cui_data_grid_cell(ui);
                        cui_push_id(ui, t->id);
                        cui_spacer(ui);
                        if (t->kind == CLEANER_KIND_DIRS && t->path_count > 0 && t->available) {
                            if (cui_icon_button(ui, CUI_ICON_FOLDER_OPEN, .size = CUI_SIZE_SM,
                                                .tooltip = "Open folder in Explorer")) {
                                cui_app_open_url(t->paths[0]);
                            }
                        }
                        if (cui_icon_button(ui, CUI_ICON_INFO, .size = CUI_SIZE_SM,
                                            .tooltip = "Inspect target paths and details")) {
                            snprintf(page->inspector_target_id, sizeof page->inspector_target_id, "%s", t->id);
                            page->inspector_open = true;
                        }
                        cui_pop_id(ui);
                    }
                    cui_data_grid_end(ui);
                }

                for (size_t r = 0; r < view_count; ++r) {
                    page->selected[page->view_indices[r]] = page->view_sel[r];
                }
            }
        }

        draw_output_drawer(page, ui);
    }

    draw_inspector_sheet(page, ui, narrow);
}

/* ---------------- Command Palette Integration ---------------- */

static void cmd_cleaner_analyze(cui_ctx *ui, void *user) {
    (void)ui;
    cleaner_page_state *page = user;
    if (page && page->service && !page->status.clean_busy) {
        cleaner_service_request_scan(page->service, page->skip_recent_24h);
    }
}

static void cmd_cleaner_safe_defaults(cui_ctx *ui, void *user) {
    (void)ui;
    cleaner_page_state *page = user;
    if (page) apply_safe_selection(page);
}

static void cmd_cleaner_toggle_log(cui_ctx *ui, void *user) {
    (void)ui;
    cleaner_page_state *page = user;
    if (page) page->drawer_open = !page->drawer_open;
}

void cleaner_page_provide_palette_commands(cleaner_page_state *page, app_palette_builder *builder) {
    if (!page || !builder) return;
    app_palette_add(builder, &(app_palette_command){
        .title = "Cleaner: Analyze Reclaimable Space",
        .icon = CUI_ICON_REFRESH_CW,
        .group = "Cleaner",
        .on_trigger = cmd_cleaner_analyze,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Cleaner: Select Safe Defaults",
        .icon = CUI_ICON_CHECK_CHECK,
        .group = "Cleaner",
        .on_trigger = cmd_cleaner_safe_defaults,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Cleaner: Toggle Output Log",
        .icon = CUI_ICON_TERMINAL,
        .group = "Cleaner",
        .on_trigger = cmd_cleaner_toggle_log,
        .user = page,
    });
}
