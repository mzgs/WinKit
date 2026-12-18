#include "cleaner_page.h"
#include "winkit_common.h"
#include <cui/cui_app.h>
#include <ctype.h>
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

static const cleaner_target *find_target_by_id(const cleaner_page_state *page, const char *id) {
    if (!page || !id || !id[0]) return NULL;
    for (size_t i = 0; i < page->target_count; ++i) {
        if (cleaner_str_eq_ci(page->targets[i].id, id)) return &page->targets[i];
    }
    return NULL;
}

static void refresh_drives(cleaner_page_state *page) {
    if (!page) return;
    page->drive_count = cleaner_enumerate_drives(page->drives, CLEANER_ANALYZER_MAX_DRIVES);
    page->drives_loaded = true;
    if (page->selected_drive < 0 || (size_t)page->selected_drive >= page->drive_count) {
        page->selected_drive = 0;
        /* Prefer system drive if present */
        if (page->status.sys_drive.valid && page->status.sys_drive.drive_label[0]) {
            for (size_t i = 0; i < page->drive_count; ++i) {
                if (tolower((unsigned char)page->drives[i].root[0]) ==
                    tolower((unsigned char)page->status.sys_drive.drive_label[0])) {
                    page->selected_drive = (int)i;
                    break;
                }
            }
        }
    }
}

static void reload_analyzer_node(cleaner_page_state *page, int node_idx) {
    if (!page || !page->analyzer) return;
    page->current_node = node_idx;
    if (!cleaner_analyzer_service_copy_children(page->analyzer, node_idx,
                                                &page->analyzer_entries,
                                                &page->current_node_info)) {
        page->analyzer_entries.count = 0;
        memset(&page->current_node_info, 0, sizeof page->current_node_info);
    }
    (void)cleaner_analyzer_service_get_breadcrumbs(page->analyzer, node_idx, &page->breadcrumbs);
}

static void analyzer_navigate_to(cleaner_page_state *page, int next_node, bool record_history) {
    if (!page || next_node < 0 || next_node == page->current_node) return;
    if (record_history && page->current_node_info.valid) {
        if (page->nav_history_count < CLEANER_ANALYZER_HISTORY_MAX) {
            page->nav_history[page->nav_history_count++] = page->current_node;
        } else {
            memmove(page->nav_history, page->nav_history + 1,
                    (CLEANER_ANALYZER_HISTORY_MAX - 1) * sizeof(int));
            page->nav_history[CLEANER_ANALYZER_HISTORY_MAX - 1] = page->current_node;
        }
    }
    page->analyzer_filter[0] = '\0';
    reload_analyzer_node(page, next_node);
}

static void analyzer_start_scan(cleaner_page_state *page, const char *root_path) {
    if (!page || !page->analyzer || !root_path || !root_path[0]) return;
    if (cleaner_analyzer_service_request_scan(page->analyzer, root_path)) {
        page->nav_history_count = 0;
        page->current_node = 0;
        page->analyzer_filter[0] = '\0';
    }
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

typedef struct {
    const cleaner_analyzer_entry *entries;
    int col;
    bool desc;
} analyzer_sort_ctx;

static analyzer_sort_ctx g_an_sort;

static int cmp_analyzer_indices(const void *pa, const void *pb) {
    int ia = *(const int *)pa;
    int ib = *(const int *)pb;
    const cleaner_analyzer_entry *a = &g_an_sort.entries[ia];
    const cleaner_analyzer_entry *b = &g_an_sort.entries[ib];
    int cmp = 0;
    switch (g_an_sort.col) {
    case 0: /* Name */
        if (a->is_dir != b->is_dir) cmp = a->is_dir ? -1 : 1;
        else cmp = _stricmp(a->name, b->name);
        break;
    case 1: /* Share */
    case 2: /* Size */
    default:
        if (a->size_bytes < b->size_bytes) cmp = -1;
        else if (a->size_bytes > b->size_bytes) cmp = 1;
        break;
    case 3: /* Items */
        if (a->file_count < b->file_count) cmp = -1;
        else if (a->file_count > b->file_count) cmp = 1;
        break;
    }
    if (cmp == 0) cmp = _stricmp(a->name, b->name);
    return g_an_sort.desc ? -cmp : cmp;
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

    if (page->analyzer) {
        cleaner_analyzer_service_get_status(page->analyzer, &page->analyzer_status);
        if (page->analyzer_status.generation != page->synced_analyzer_gen) {
            page->synced_analyzer_gen = page->analyzer_status.generation;
            if (page->analyzer_status.scan_loaded) {
                page->top_file_count = cleaner_analyzer_service_copy_top_files(
                    page->analyzer, page->top_files, CLEANER_ANALYZER_TOP_FILES);
                reload_analyzer_node(page, page->current_node);
                if (!page->current_node_info.valid) {
                    page->nav_history_count = 0;
                    reload_analyzer_node(page, 0);
                }
            }
            if (page->analyzer_status.error[0] && chrome && ui) {
                app_chrome_notify(chrome, ui, page->analyzer_status.error, CUI_TONE_DANGER);
            }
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

    bool any_busy = cleaner_service_is_busy(page->service) ||
                    (page->analyzer && cleaner_analyzer_service_is_busy(page->analyzer));
    if (ui && any_busy) {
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
    page->analyzer_sort.column = 2; /* Sort by Folder/File Size descending */
    page->analyzer_sort.descending = true;
    page->pending_recycle_node = -1;
    cleaner_analyzer_entry_list_init(&page->analyzer_entries);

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

    page->analyzer = cleaner_analyzer_service_create();
    if (page->analyzer) {
        cleaner_analyzer_service_get_status(page->analyzer, &page->analyzer_status);
        page->synced_analyzer_gen = page->analyzer_status.generation;
    }
    refresh_drives(page);
}

void cleaner_page_shutdown(cleaner_page_state *page) {
    if (!page) return;
    if (page->analyzer) {
        cleaner_analyzer_service_destroy(page->analyzer);
        page->analyzer = NULL;
    }
    if (page->service) {
        cleaner_service_destroy(page->service);
        page->service = NULL;
    }
    cleaner_analyzer_entry_list_free(&page->analyzer_entries);
    free(page->analyzer_view_indices);
    page->analyzer_view_indices = NULL;
    page->analyzer_view_cap = 0;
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

void cleaner_page_open_analyzer(cleaner_page_state *page, const char *root_path) {
    if (!page) return;
    page->active_tab = CLEANER_TAB_ANALYZER;
    if (!page->drives_loaded) refresh_drives(page);
    if (root_path && root_path[0] && !page->screenshot_mode) {
        analyzer_start_scan(page, root_path);
    }
}

/* ---------------- Cleanup Targets Subsections ---------------- */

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
                if (cui_icon_button(ui, CUI_ICON_CHART_PIE, .size = CUI_SIZE_SM,
                                    .tooltip = "Explore folder sizes in Disk Analyzer")) {
                    page->active_tab = CLEANER_TAB_ANALYZER;
                }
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
                                    cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
                                        cui_text(ui, t->paths[i], .font = CUI_FONT_MONO, .size = 11,
                                                 .color = CUI_COLOR_TEXT_SECONDARY, .width = CUI_FILL);
                                        if (cui_icon_button(ui, CUI_ICON_CHART_PIE, .size = CUI_SIZE_SM,
                                                            .tooltip = "Analyze folder in Disk Analyzer")) {
                                            page->inspector_open = false;
                                            cleaner_page_open_analyzer(page, t->paths[i]);
                                        }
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

static void draw_targets_tab(cleaner_page_state *page, cui_ctx *ui, app_chrome *chrome,
                             bool narrow, float pad_x) {
    bool busy = page->status.scan_busy || page->status.clean_busy;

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
                    app_chrome_relaunch_as_admin(chrome, ui, "cleaner");
                }
            }
        }

        /* Toolbar: category filter + search + bulk selection + actions */
        cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
            static const char *const cat_tabs[CLEANER_CAT_COUNT + 1] = {
                "All", "System", "Caches", "Browsers", "Apps"
            };
            static const char *const cat_icons[CLEANER_CAT_COUNT + 1] = {
                CUI_ICON_SPARKLES, CUI_ICON_SERVER, CUI_ICON_LAYERS, CUI_ICON_GLOBE, CUI_ICON_PACKAGE
            };
            cui_select(ui, "cleaner-cat-select", cat_tabs, CLEANER_CAT_COUNT + 1,
                       &page->active_category, .icons = cat_icons, .width = CUI_PX(128));

            cui_box(ui, .width = CUI_FILL, .min_width = narrow ? 150.0f : 180.0f) {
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
}

/* ---------------- Disk Space Analyzer Tab ---------------- */

static void draw_analyzer_breakdown(cleaner_page_state *page, cui_ctx *ui, bool narrow) {
    if (!page->current_node_info.valid || page->analyzer_entries.count == 0) return;

    /* Pick up to 8 largest entries for the visual breakdown */
    enum { MAX_VIZ = 8 };
    int top_idx[MAX_VIZ];
    size_t top_n = 0;
    for (size_t i = 0; i < page->analyzer_entries.count; ++i) {
        uint64_t sz = page->analyzer_entries.items[i].size_bytes;
        if (sz == 0) continue;
        size_t pos = top_n;
        while (pos > 0 && page->analyzer_entries.items[top_idx[pos - 1]].size_bytes < sz) {
            if (pos < MAX_VIZ) top_idx[pos] = top_idx[pos - 1];
            pos--;
        }
        if (pos < MAX_VIZ) {
            top_idx[pos] = (int)i;
            if (top_n < MAX_VIZ) top_n++;
        }
    }
    if (top_n == 0) return;

    uint64_t top_sum = 0;
    uint64_t max_sz = page->analyzer_entries.items[top_idx[0]].size_bytes;
    double unit_div = 1024.0 * 1024.0;
    const char *unit_fmt = "%.1f MB";
    if (max_sz >= 1024ULL * 1024ULL * 1024ULL) {
        unit_div = 1024.0 * 1024.0 * 1024.0;
        unit_fmt = "%.2f GB";
    } else if (max_sz < 1024ULL * 1024ULL) {
        unit_div = 1024.0;
        unit_fmt = "%.1f KB";
    }

    cui_viz_item viz[MAX_VIZ + 1];
    int viz_node_map[MAX_VIZ + 1];
    int viz_count = 0;
    for (size_t i = 0; i < top_n; ++i) {
        const cleaner_analyzer_entry *e = &page->analyzer_entries.items[top_idx[i]];
        top_sum += e->size_bytes;
        viz[viz_count] = (cui_viz_item){
            .label = e->name,
            .value = (float)((double)e->size_bytes / unit_div),
            .color = CUI_COLOR_SERIES((int)i),
        };
        viz_node_map[viz_count] = e->is_dir ? e->tree_node_index : -1;
        viz_count++;
    }
    if (page->current_node_info.size_bytes > top_sum &&
        page->analyzer_entries.count > top_n) {
        uint64_t other = page->current_node_info.size_bytes - top_sum;
        if (other > 0) {
            viz[viz_count] = (cui_viz_item){
                .label = "Other items",
                .value = (float)((double)other / unit_div),
                .color = CUI_COLOR_TEXT_MUTED,
            };
            viz_node_map[viz_count] = -1;
            viz_count++;
        }
    }

    cui_card(ui, .pad = 12, .gap = 8) {
        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
            cui_icon(ui, CUI_ICON_FOLDER_OPEN, 15, CUI_COLOR_ACCENT);
            char total_sz[32];
            cleaner_format_bytes(page->current_node_info.size_bytes, total_sz, sizeof total_sz);
            char title[192];
            snprintf(title, sizeof title, "%s — %s", page->current_node_info.name, total_sz);
            cui_text(ui, title, .font = CUI_FONT_MEDIUM, .size = 13, .tabular = true, .nowrap = true);

            char meta[96];
            snprintf(meta, sizeof meta, "%llu files · %llu folders",
                     (unsigned long long)page->current_node_info.file_count,
                     (unsigned long long)page->current_node_info.dir_count);
            cui_text(ui, meta, .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED, .tabular = true, .nowrap = true);
            cui_spacer(ui);

            static const char *const viz_modes[] = { "Bar", "Treemap" };
            cui_segmented(ui, "analyzer-viz-mode", viz_modes, 2, &page->analyzer_viz_mode,
                          .size = CUI_SIZE_SM);
        }

        int clicked = -1;
        if (page->analyzer_viz_mode == 1) {
            clicked = cui_treemap(ui, "analyzer-treemap", viz, viz_count,
                                  .width = CUI_FILL, .height = narrow ? 110.0f : 138.0f,
                                  .format = unit_fmt);
        } else {
            clicked = cui_split_bar(ui, "analyzer-split-bar", viz, viz_count,
                                    .width = CUI_FILL, .height = 14.0f,
                                    .format = unit_fmt, .no_legend = narrow);
        }
        if (clicked >= 0 && clicked < viz_count && viz_node_map[clicked] >= 0) {
            analyzer_navigate_to(page, viz_node_map[clicked], true);
        }
    }
}

static void draw_analyzer_tab(cleaner_page_state *page, cui_ctx *ui, app_chrome *chrome,
                              bool narrow, float pad_x) {
    if (!page->drives_loaded) refresh_drives(page);
    bool scanning = page->analyzer_status.scan_busy;

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
               .pad_x = pad_x, .pad_top = 12, .pad_bottom = 12, .gap = 10) {
        /* Source selector bar: drives + browse + scan/cancel */
        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
            const char *drive_labels[CLEANER_ANALYZER_MAX_DRIVES];
            char drive_bufs[CLEANER_ANALYZER_MAX_DRIVES][96];
            for (size_t i = 0; i < page->drive_count; ++i) {
                char used_s[24], tot_s[24];
                cleaner_format_bytes(page->drives[i].used_bytes, used_s, sizeof used_s);
                cleaner_format_bytes(page->drives[i].total_bytes, tot_s, sizeof tot_s);
                snprintf(drive_bufs[i], sizeof drive_bufs[i], "%s · %s / %s",
                         page->drives[i].label, used_s, tot_s);
                drive_labels[i] = drive_bufs[i];
            }

            if (page->drive_count > 0) {
                cui_select(ui, "analyzer-drive-select", drive_labels, (int)page->drive_count,
                           &page->selected_drive, .width = narrow ? CUI_FILL : CUI_PX(240));
                if (cui_button(ui, "Scan Drive", .icon = CUI_ICON_SEARCH,
                               .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM,
                               .loading = scanning)) {
                    if (page->selected_drive >= 0 && (size_t)page->selected_drive < page->drive_count) {
                        analyzer_start_scan(page, page->drives[page->selected_drive].root);
                    }
                }
            }

            if (cui_button(ui, "Choose Folder…", .icon = CUI_ICON_FOLDER_OPEN,
                           .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                char picked[CLEANER_ANALYZER_PATH_MAX] = { 0 };
                if (cui_app_file_dialog(NULL, &(cui_file_dialog_opts){
                        .kind = CUI_FILE_FOLDER,
                        .title = "Select Folder to Analyze",
                    }, picked, sizeof picked)) {
                    analyzer_start_scan(page, picked);
                }
            }

            if (!narrow && cui_viewport_size(ui).x >= 1080.0f) {
                for (int q = 0; q < 3; ++q) {
                    char qlabel[32], qpath[CLEANER_ANALYZER_PATH_MAX];
                    if (cleaner_get_quick_folder(q, qlabel, sizeof qlabel, qpath, sizeof qpath)) {
                        cui_push_id_int(ui, q);
                        if (cui_button(ui, qlabel, .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                                       .tooltip = qpath)) {
                            analyzer_start_scan(page, qpath);
                        }
                        cui_pop_id(ui);
                    }
                }
            }

            cui_spacer(ui);

            if (scanning) {
                if (cui_button(ui, "Cancel", .icon = CUI_ICON_X,
                               .variant = CUI_BUTTON_DANGER, .size = CUI_SIZE_SM)) {
                    cleaner_analyzer_service_cancel(page->analyzer);
                }
            } else if (page->analyzer_status.scan_loaded && page->analyzer_status.root_path[0]) {
                if (cui_button(ui, "Rescan", .icon = CUI_ICON_REFRESH_CW,
                               .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                               .tooltip = "Rescan current root folder")) {
                    analyzer_start_scan(page, page->analyzer_status.root_path);
                }
            }
        }

        /* Live scanning progress card */
        if (scanning) {
            cui_card(ui, .pad = 12, .gap = 6) {
                cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                    cui_spinner(ui, 15);
                    char hdr[192];
                    char sz[32];
                    cleaner_format_bytes(page->analyzer_status.scanned_bytes, sz, sizeof sz);
                    snprintf(hdr, sizeof hdr, "Scanning %s — %s across %llu files, %llu folders",
                             page->analyzer_status.root_path, sz,
                             (unsigned long long)page->analyzer_status.scanned_files,
                             (unsigned long long)page->analyzer_status.scanned_dirs);
                    cui_text(ui, hdr, .font = CUI_FONT_MEDIUM, .size = 12.5f,
                             .tabular = true, .nowrap = true, .width = CUI_FILL);
                }
                cui_progress(ui, 0.0f, .indeterminate = true, .width = CUI_FILL, .height = 5);
                if (page->analyzer_status.current_scan_path[0]) {
                    cui_text(ui, page->analyzer_status.current_scan_path,
                             .font = CUI_FONT_MONO, .size = 11,
                             .color = CUI_COLOR_TEXT_MUTED, .nowrap = true, .width = CUI_FILL);
                }
            }
        }

        if (!page->analyzer_status.scan_loaded) {
            if (!scanning) {
                cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                           .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER, .gap = 14) {
                    cui_empty_state(ui, "Analyze Disk Space by Folder",
                                    .icon = CUI_ICON_CHART_PIE,
                                    .description = "Scan any drive or folder to find the biggest space hogs, drill down through subfolders, and safely recycle unwanted large files.");
                    cui_row(ui, .gap = 8, .wrap = true, .justify = CUI_JUSTIFY_CENTER) {
                        if (page->drive_count > 0) {
                            char btn[64];
                            snprintf(btn, sizeof btn, "Scan %s", page->drives[page->selected_drive].root);
                            if (cui_button(ui, btn, .icon = CUI_ICON_DATABASE,
                                           .variant = CUI_BUTTON_PRIMARY)) {
                                analyzer_start_scan(page, page->drives[page->selected_drive].root);
                            }
                        }
                        for (int q = 0; q < 3; ++q) {
                            char qlabel[32], qpath[CLEANER_ANALYZER_PATH_MAX];
                            if (cleaner_get_quick_folder(q, qlabel, sizeof qlabel, qpath, sizeof qpath)) {
                                char qbtn[48];
                                snprintf(qbtn, sizeof qbtn, "Scan %s", qlabel);
                                if (cui_button(ui, qbtn, .icon = CUI_ICON_FOLDER,
                                               .variant = CUI_BUTTON_SECONDARY)) {
                                    analyzer_start_scan(page, qpath);
                                }
                            }
                        }
                    }
                }
            }
        } else {
            /* Partial / truncated / denied notice */
            if (page->analyzer_status.cancelled || page->analyzer_status.truncated) {
                char msg[160];
                snprintf(msg, sizeof msg, "%s Sizes shown reflect scanned folders only.",
                         page->analyzer_status.cancelled
                             ? "Scan was cancelled early."
                             : "Folder cap reached on a very large tree.");
                cui_alert(ui, "Partial scan results", .description = msg, .tone = CUI_TONE_WARNING);
            }

            /* Navigation bar: Back, Up, Path Breadcrumb, View Mode */
            cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER, .wrap = narrow) {
                if (cui_icon_button(ui, CUI_ICON_ARROW_LEFT, .size = CUI_SIZE_SM,
                                    .disabled = page->nav_history_count == 0,
                                    .tooltip = "Go back to previous folder")) {
                    int prev = page->nav_history[--page->nav_history_count];
                    analyzer_navigate_to(page, prev, false);
                }
                if (cui_icon_button(ui, CUI_ICON_ARROW_UP, .size = CUI_SIZE_SM,
                                    .disabled = !page->current_node_info.valid ||
                                                page->current_node_info.parent_index < 0,
                                    .tooltip = "Go to parent folder")) {
                    analyzer_navigate_to(page, page->current_node_info.parent_index, true);
                }

                const char *seg_ptrs[CLEANER_ANALYZER_MAX_BREADCRUMBS];
                for (size_t i = 0; i < page->breadcrumbs.count; ++i) {
                    seg_ptrs[i] = page->breadcrumbs.labels[i];
                }
                cui_box(ui, .width = CUI_FILL, .min_width = 160.0f) {
                    cui_path_bar_result pbr = cui_path_bar(
                        ui, "analyzer-path-bar", seg_ptrs, (int)page->breadcrumbs.count,
                        .icon = CUI_ICON_DATABASE,
                        .text = page->current_node_info.full_path,
                        .size = CUI_SIZE_SM,
                        .width = CUI_FILL);
                    if (pbr.clicked >= 0 && (size_t)pbr.clicked < page->breadcrumbs.count) {
                        analyzer_navigate_to(page, page->breadcrumbs.node_indices[pbr.clicked], true);
                    }
                    if (pbr.submitted && pbr.submitted[0]) {
                        int existing = cleaner_analyzer_service_find_path(page->analyzer, pbr.submitted);
                        if (existing >= 0) {
                            analyzer_navigate_to(page, existing, true);
                        } else {
                            analyzer_start_scan(page, pbr.submitted);
                        }
                    }
                }

                if (page->current_node_info.valid) {
                    if (cui_icon_button(ui, CUI_ICON_FOLDER_OPEN, .size = CUI_SIZE_SM,
                                        .tooltip = "Open current folder in Explorer")) {
                        cleaner_analyzer_reveal_in_explorer(page->current_node_info.full_path, true);
                    }
                }

                static const char *const view_modes[] = { "Drilldown", "Largest Files" };
                cui_segmented(ui, "analyzer-view-mode", view_modes, 2, &page->analyzer_view_mode,
                              .size = CUI_SIZE_SM);
            }

            if (page->analyzer_view_mode == 0) {
                /* Visual breakdown card */
                draw_analyzer_breakdown(page, ui, narrow);

                /* Filter bar for current folder */
                cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
                    cui_box(ui, .width = CUI_FILL, .min_width = 160.0f) {
                        cui_search(ui, "analyzer-search", page->analyzer_filter,
                                   sizeof page->analyzer_filter,
                                   .placeholder = "Filter folders and files in current directory…",
                                   .width = CUI_FILL);
                        if (page->focus_search_pending) {
                            cui_set_focus(ui, cui_last_id(ui));
                            page->focus_search_pending = false;
                        }
                    }
                    cui_checkbox(ui, "Folders only", &page->analyzer_dirs_only);
                    if (page->analyzer_status.denied_dirs > 0 && !page->status.is_admin) {
                        char dmsg[64];
                        snprintf(dmsg, sizeof dmsg, "%llu restricted",
                                 (unsigned long long)page->analyzer_status.denied_dirs);
                        cui_badge(ui, dmsg, .icon = CUI_ICON_LOCK,
                                  .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                    }
                }

                /* Filter & sort entries */
                if (page->analyzer_entries.count > page->analyzer_view_cap) {
                    size_t ncap = page->analyzer_entries.count;
                    int *next = realloc(page->analyzer_view_indices, ncap * sizeof(int));
                    if (next) {
                        page->analyzer_view_indices = next;
                        page->analyzer_view_cap = ncap;
                    }
                }

                size_t vcount = 0;
                if (page->analyzer_view_indices) {
                    for (size_t i = 0; i < page->analyzer_entries.count && i < page->analyzer_view_cap; ++i) {
                        const cleaner_analyzer_entry *e = &page->analyzer_entries.items[i];
                        if (page->analyzer_dirs_only && !e->is_dir) continue;
                        if (page->analyzer_filter[0] &&
                            !cleaner_str_contains_ci(e->name, page->analyzer_filter)) {
                            continue;
                        }
                        page->analyzer_view_indices[vcount++] = (int)i;
                    }
                    if (vcount > 1) {
                        g_an_sort.entries = page->analyzer_entries.items;
                        g_an_sort.col = page->analyzer_sort.column;
                        g_an_sort.desc = page->analyzer_sort.descending;
                        qsort(page->analyzer_view_indices, vcount, sizeof(int), cmp_analyzer_indices);
                    }
                }

                if (vcount == 0) {
                    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                               .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
                        cui_empty_state(ui, page->analyzer_filter[0] ? "No matching items" : "Folder is empty",
                                        .icon = CUI_ICON_FOLDER,
                                        .description = page->analyzer_filter[0]
                                            ? "Clear the filter to see all files and subfolders."
                                            : "No accessible files or subfolders were found here.");
                    }
                } else {
                    static const cui_grid_column cols[] = {
                        { "Name",     260, CUI_TEXT_LEFT, true,  false, 0 },
                        { "Share",    130, CUI_TEXT_LEFT, true,  false, 2 },
                        { "Size",     100, CUI_TEXT_END,  true,  false, 1 },
                        { "Items",    100, CUI_TEXT_END,  true,  false, 3 },
                        { "Actions",  108, CUI_TEXT_END,  false, true,  0 },
                    };

                    int drill_target = -1;
                    int first = 0, last = 0;
                    if (cui_data_grid_begin(ui, "analyzer-entries-grid", cols, 5, (int)vcount,
                                            &first, &last, .height = CUI_FILL, .row_height = 42,
                                            .striped = true, .sort = &page->analyzer_sort)) {
                        for (int r = first; r < last; ++r) {
                            const cleaner_analyzer_entry *e =
                                &page->analyzer_entries.items[page->analyzer_view_indices[r]];
                            bool row_clicked = cui_data_grid_row(ui, r);
                            if (row_clicked && e->is_dir && e->tree_node_index >= 0) {
                                drill_target = e->tree_node_index;
                            }

                            /* Col 0: Name */
                            cui_data_grid_cell(ui);
                            cui_icon(ui, e->is_dir ? CUI_ICON_FOLDER : CUI_ICON_FILE, 15,
                                     e->is_dir ? CUI_COLOR_ACCENT : CUI_COLOR_TEXT_SECONDARY);
                            cui_text(ui, e->name,
                                     .font = e->is_dir ? CUI_FONT_MEDIUM : CUI_FONT_BODY,
                                     .size = 12, .nowrap = true, .width = CUI_FILL);
                            if (e->access_denied) {
                                cui_badge(ui, "Locked", .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                            }

                            /* Col 1: Share */
                            cui_data_grid_cell(ui);
                            float frac = e->share_percent / 100.0f;
                            if (frac < 0.0f) frac = 0.0f;
                            if (frac > 1.0f) frac = 1.0f;
                            cui_tone st = frac >= 0.45f ? CUI_TONE_WARNING
                                        : (frac >= 0.20f ? CUI_TONE_ACCENT : CUI_TONE_INFO);
                            cui_progress(ui, frac, .width = CUI_PX(62), .height = 5, .tone = st);
                            char pct_buf[16];
                            snprintf(pct_buf, sizeof pct_buf, "%.1f%%", e->share_percent);
                            cui_text(ui, pct_buf, .size = 11.5f, .tabular = true,
                                     .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);

                            /* Col 2: Size */
                            cui_data_grid_cell(ui);
                            cui_spacer(ui);
                            char sz_buf[32];
                            cleaner_format_bytes(e->size_bytes, sz_buf, sizeof sz_buf);
                            cui_text(ui, sz_buf, .font = CUI_FONT_MEDIUM, .size = 12,
                                     .tabular = true,
                                     .color = e->size_bytes >= (1024ULL * 1024ULL * 1024ULL)
                                         ? CUI_COLOR_ACCENT : CUI_COLOR_FOREGROUND,
                                     .nowrap = true);

                            /* Col 3: Items */
                            cui_data_grid_cell(ui);
                            cui_spacer(ui);
                            if (e->is_dir) {
                                char ibuf[48];
                                snprintf(ibuf, sizeof ibuf, "%llu files",
                                         (unsigned long long)e->file_count);
                                cui_text(ui, ibuf, .size = 11.5f, .tabular = true,
                                         .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
                            } else {
                                cui_text(ui, "File", .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED,
                                         .nowrap = true);
                            }

                            /* Col 4: Actions */
                            cui_data_grid_cell(ui);
                            cui_push_id_int(ui, r);
                            cui_spacer(ui);
                            if (e->is_dir && e->tree_node_index >= 0) {
                                if (cui_icon_button(ui, CUI_ICON_CHEVRON_RIGHT, .size = CUI_SIZE_SM,
                                                    .tooltip = "Open folder breakdown")) {
                                    drill_target = e->tree_node_index;
                                }
                            }
                            if (cui_icon_button(ui, CUI_ICON_FOLDER_OPEN, .size = CUI_SIZE_SM,
                                                .tooltip = e->is_dir ? "Open folder in Explorer"
                                                                     : "Reveal file in Explorer")) {
                                cleaner_analyzer_reveal_in_explorer(e->full_path, e->is_dir);
                            }
                            if (e->can_recycle) {
                                if (cui_icon_button(ui, CUI_ICON_TRASH_2, .size = CUI_SIZE_SM,
                                                    .tooltip = "Move to Recycle Bin")) {
                                    snprintf(page->pending_recycle_path,
                                             sizeof page->pending_recycle_path, "%s", e->full_path);
                                    snprintf(page->pending_recycle_name,
                                             sizeof page->pending_recycle_name, "%s", e->name);
                                    page->pending_recycle_node = e->tree_node_index;
                                    page->pending_recycle_size = e->size_bytes;
                                    page->pending_recycle_is_dir = e->is_dir;
                                    page->recycle_confirm_open = true;
                                }
                            }
                            cui_pop_id(ui);
                        }
                        cui_data_grid_end(ui);
                    }

                    if (drill_target >= 0) {
                        analyzer_navigate_to(page, drill_target, true);
                    }
                }
            } else {
                /* Largest Files view */
                cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                    cui_box(ui, .width = CUI_FILL, .min_width = 160.0f) {
                        cui_search(ui, "analyzer-large-search", page->analyzer_filter,
                                   sizeof page->analyzer_filter,
                                   .placeholder = "Filter largest files by name or path…",
                                   .width = CUI_FILL);
                        if (page->focus_search_pending) {
                            cui_set_focus(ui, cui_last_id(ui));
                            page->focus_search_pending = false;
                        }
                    }
                }

                int lf_indices[CLEANER_ANALYZER_TOP_FILES];
                size_t lf_count = 0;
                for (size_t i = 0; i < page->top_file_count; ++i) {
                    if (page->analyzer_filter[0] &&
                        !cleaner_str_contains_ci(page->top_files[i].name, page->analyzer_filter) &&
                        !cleaner_str_contains_ci(page->top_files[i].path, page->analyzer_filter)) {
                        continue;
                    }
                    lf_indices[lf_count++] = (int)i;
                }

                if (lf_count == 0) {
                    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                               .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
                        cui_empty_state(ui, "No large files recorded",
                                        .icon = CUI_ICON_FILE,
                                        .description = "Scan a drive or folder to list the largest individual files.");
                    }
                } else {
                    static const cui_grid_column cols[] = {
                        { "File",    360, CUI_TEXT_LEFT, false, false, 0 },
                        { "Size",    110, CUI_TEXT_END,  false, false, 1 },
                        { "Actions", 104, CUI_TEXT_END,  false, true,  0 },
                    };

                    int first = 0, last = 0;
                    if (cui_data_grid_begin(ui, "analyzer-top-files-grid", cols, 3, (int)lf_count,
                                            &first, &last, .height = CUI_FILL, .row_height = 46,
                                            .striped = true)) {
                        for (int r = first; r < last; ++r) {
                            const cleaner_large_file *lf = &page->top_files[lf_indices[r]];
                            cui_data_grid_row(ui, r);

                            cui_data_grid_cell(ui);
                            cui_icon(ui, CUI_ICON_FILE, 15, CUI_COLOR_TEXT_SECONDARY);
                            cui_column(ui, .width = CUI_FILL, .gap = 1) {
                                cui_text(ui, lf->name, .font = CUI_FONT_MEDIUM, .size = 12,
                                         .nowrap = true, .width = CUI_FILL);
                                cui_text(ui, lf->path, .font = CUI_FONT_MONO, .size = 10.5f,
                                         .color = CUI_COLOR_TEXT_MUTED, .nowrap = true,
                                         .width = CUI_FILL);
                            }

                            cui_data_grid_cell(ui);
                            cui_spacer(ui);
                            char sz[32];
                            cleaner_format_bytes(lf->size_bytes, sz, sizeof sz);
                            cui_text(ui, sz, .font = CUI_FONT_MEDIUM, .size = 12,
                                     .tabular = true, .color = CUI_COLOR_ACCENT, .nowrap = true);

                            cui_data_grid_cell(ui);
                            cui_push_id_int(ui, r);
                            cui_spacer(ui);
                            if (cui_icon_button(ui, CUI_ICON_FOLDER_OPEN, .size = CUI_SIZE_SM,
                                                .tooltip = "Reveal file in Explorer")) {
                                cleaner_analyzer_reveal_in_explorer(lf->path, false);
                            }
                            if (cleaner_is_safe_recycle_path(lf->path)) {
                                if (cui_icon_button(ui, CUI_ICON_TRASH_2, .size = CUI_SIZE_SM,
                                                    .tooltip = "Move file to Recycle Bin")) {
                                    snprintf(page->pending_recycle_path,
                                             sizeof page->pending_recycle_path, "%s", lf->path);
                                    snprintf(page->pending_recycle_name,
                                             sizeof page->pending_recycle_name, "%s", lf->name);
                                    page->pending_recycle_node = -1;
                                    page->pending_recycle_size = lf->size_bytes;
                                    page->pending_recycle_is_dir = false;
                                    page->recycle_confirm_open = true;
                                }
                            }
                            cui_pop_id(ui);
                        }
                        cui_data_grid_end(ui);
                    }
                }
            }
        }
    }

    /* Recycle Bin confirmation dialog */
    if (page->recycle_confirm_open) {
        char sz[32];
        cleaner_format_bytes(page->pending_recycle_size, sz, sizeof sz);
        cui_dialog(ui, "Move to Recycle Bin", &page->recycle_confirm_open, .width = 440) {
            cui_column(ui, .gap = 10) {
                char desc[384];
                snprintf(desc, sizeof desc,
                         "Move %s \"%s\" (%s) to the Windows Recycle Bin? You can restore it from the Recycle Bin later.",
                         page->pending_recycle_is_dir ? "folder" : "file",
                         page->pending_recycle_name, sz);
                cui_text(ui, desc, .size = 13);
                cui_box(ui, .width = CUI_FILL, .pad = 10, .radius = 8,
                        .bg = CUI_COLOR_SURFACE_MUTED) {
                    cui_text(ui, page->pending_recycle_path, .font = CUI_FONT_MONO, .size = 11.5f,
                             .color = CUI_COLOR_TEXT_SECONDARY);
                }
                cui_dialog_footer(ui) {
                    if (cui_button(ui, "Cancel", .variant = CUI_BUTTON_GHOST)) {
                        page->recycle_confirm_open = false;
                    }
                    if (cui_button(ui, "Move to Recycle Bin", .icon = CUI_ICON_TRASH_2,
                                   .variant = CUI_BUTTON_DANGER)) {
                        char err[200] = { 0 };
                        int parent_idx = page->current_node;
                        if (page->pending_recycle_node < 0) {
                            /* Find parent directory node for top-files view too */
                            char parent_path[CLEANER_ANALYZER_PATH_MAX];
                            snprintf(parent_path, sizeof parent_path, "%s", page->pending_recycle_path);
                            char *slash = strrchr(parent_path, '\\');
                            if (slash && slash > parent_path + 2) {
                                *slash = '\0';
                                int found = cleaner_analyzer_service_find_path(page->analyzer, parent_path);
                                if (found >= 0) parent_idx = found;
                            }
                        }
                        if (cleaner_analyzer_service_recycle(page->analyzer,
                                                             page->pending_recycle_path,
                                                             page->pending_recycle_node,
                                                             parent_idx,
                                                             page->pending_recycle_size,
                                                             err, sizeof err)) {
                            char ok_msg[160];
                            snprintf(ok_msg, sizeof ok_msg, "Moved \"%s\" (%s) to Recycle Bin.",
                                     page->pending_recycle_name, sz);
                            if (chrome) app_chrome_notify(chrome, ui, ok_msg, CUI_TONE_SUCCESS);
                            refresh_drives(page);
                            reload_analyzer_node(page, page->current_node);
                        } else if (chrome) {
                            app_chrome_notify(chrome, ui,
                                              err[0] ? err : "Could not move item to Recycle Bin.",
                                              CUI_TONE_DANGER);
                        }
                        page->recycle_confirm_open = false;
                    }
                }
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

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL) {
        /* Top mode tabs + Analyze + Options + Log */
        cui_row(ui, .width = CUI_FILL, .pad_x = pad_x, .pad_y = 8,
                .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
            static const char *const mode_tabs[CLEANER_TAB_COUNT] = {
                "Cleanup Targets", "Disk Analyzer"
            };
            static const char *const mode_icons[CLEANER_TAB_COUNT] = {
                CUI_ICON_SPARKLES, CUI_ICON_CHART_PIE
            };
            cui_box(ui, .width = CUI_FILL, .min_width = narrow ? 180.0f : 260.0f) {
                cui_tabs(ui, "cleaner-mode-tabs", mode_tabs, CLEANER_TAB_COUNT,
                         &page->active_tab, .variant = CUI_TABS_PILL, .icons = mode_icons);
            }

            cui_row(ui, .gap = 6, .align = CUI_ALIGN_CENTER) {
                if (page->active_tab == CLEANER_TAB_TARGETS) {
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

        if (page->active_tab == CLEANER_TAB_ANALYZER) {
            draw_analyzer_tab(page, ui, chrome, narrow, pad_x);
        } else {
            draw_targets_tab(page, ui, chrome, narrow, pad_x);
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
        page->active_tab = CLEANER_TAB_TARGETS;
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

static void cmd_cleaner_open_analyzer(cui_ctx *ui, void *user) {
    (void)ui;
    cleaner_page_state *page = user;
    if (!page) return;
    page->active_tab = CLEANER_TAB_ANALYZER;
    if (!page->analyzer_status.scan_loaded && !page->analyzer_status.scan_busy &&
        page->drive_count > 0 && !page->screenshot_mode) {
        analyzer_start_scan(page, page->drives[page->selected_drive].root);
    }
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
        .title = "Cleaner: Open Disk Space Analyzer",
        .icon = CUI_ICON_CHART_PIE,
        .group = "Cleaner",
        .on_trigger = cmd_cleaner_open_analyzer,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Cleaner: Select Safe Defaults",
        .icon = CUI_ICON_CHECK,
        .group = "Cleaner",
        .on_trigger = cmd_cleaner_safe_defaults,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Cleaner: Toggle Output Log Drawer",
        .icon = CUI_ICON_TERMINAL,
        .group = "Cleaner",
        .on_trigger = cmd_cleaner_toggle_log,
        .user = page,
    });
}
