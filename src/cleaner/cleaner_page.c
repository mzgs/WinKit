#include "cleaner_page.h"
#include "winkit_common.h"
#include "winkit_history.h"
#include <cui/cui_app.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

typedef struct {
    const cleaner_leftover_item *items;
    int col;
    bool desc;
    bool empty_mode;
} leftover_sort_ctx;

static leftover_sort_ctx g_lo_sort;

static int cmp_leftover_indices(const void *pa, const void *pb) {
    int ia = *(const int *)pa;
    int ib = *(const int *)pb;
    const cleaner_leftover_item *a = &g_lo_sort.items[ia];
    const cleaner_leftover_item *b = &g_lo_sort.items[ib];
    int cmp = 0;

    if (g_lo_sort.empty_mode) {
        switch (g_lo_sort.col) {
        case 0: /* Folder Name */
            cmp = _stricmp(a->name, b->name);
            break;
        case 1: /* Nested Empty Subfolders */
            if (a->dir_count < b->dir_count) cmp = -1;
            else if (a->dir_count > b->dir_count) cmp = 1;
            break;
        case 2: /* Last Modified */
        default:
            if (a->modified_ft < b->modified_ft) cmp = -1;
            else if (a->modified_ft > b->modified_ft) cmp = 1;
            break;
        }
    } else {
        switch (g_lo_sort.col) {
        case 0: /* Folder Name */
            cmp = _stricmp(a->name, b->name);
            break;
        case 1: /* Location (Roaming / Local) */
            cmp = _stricmp(a->location, b->location);
            break;
        case 2: /* Size */
            if (a->size_bytes < b->size_bytes) cmp = -1;
            else if (a->size_bytes > b->size_bytes) cmp = 1;
            break;
        case 3: /* Files */
            if (a->file_count < b->file_count) cmp = -1;
            else if (a->file_count > b->file_count) cmp = 1;
            break;
        case 4: /* Last Modified */
        default:
            if (a->modified_ft < b->modified_ft) cmp = -1;
            else if (a->modified_ft > b->modified_ft) cmp = 1;
            break;
        }
    }

    if (cmp == 0) cmp = _stricmp(a->full_path, b->full_path);
    return g_lo_sort.desc ? -cmp : cmp;
}

static uint64_t dupes_min_size_from_idx(int idx) {
    switch (idx) {
    case 0:  return 0ULL;                          /* Any (>= 1 B) */
    case 1:  return 64ULL * 1024ULL;               /* 64 KB */
    case 2:  return 1024ULL * 1024ULL;             /* 1 MB */
    case 3:  return 10ULL * 1024ULL * 1024ULL;     /* 10 MB */
    case 4:  return 100ULL * 1024ULL * 1024ULL;    /* 100 MB */
    default: return 64ULL * 1024ULL;
    }
}

static void dupes_start_scan(cleaner_page_state *page) {
    if (!page || !page->dupes || !page->dupes_root_path[0]) return;
    cleaner_dupes_options opts;
    memset(&opts, 0, sizeof opts);
    snprintf(opts.root_path, sizeof opts.root_path, "%s", page->dupes_root_path);
    opts.min_size_bytes = dupes_min_size_from_idx(page->dupes_min_size_idx);
    snprintf(opts.extensions, sizeof opts.extensions, "%s", page->dupes_extensions);
    if (cleaner_dupes_service_request_scan(page->dupes, &opts)) {
        page->dupes_filter[0] = '\0';
        page->dupes_page = 0;
    }
}

/* ---------------- Service sync ---------------- */

static void sync_service_state(cleaner_page_state *page, cui_ctx *ui, app_chrome *chrome,
                               bool start_if_needed) {
    if (!page) return;

    if (page->service) {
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

        /* Discard streaming output bytes so the service ring buffer stays drained. */
        char chunk[4096];
        for (int iter = 0; iter < 16; ++iter) {
            if (cleaner_service_drain_output(page->service, chunk, sizeof chunk) == 0) break;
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

    if (page->dupes) {
        cleaner_dupes_service_get_status(page->dupes, &page->dupes_status);
        if (page->dupes_status.generation != page->synced_dupes_gen) {
            page->synced_dupes_gen = page->dupes_status.generation;
            if (page->dupes_status.scan_loaded) {
                (void)cleaner_dupes_service_copy_result(page->dupes, &page->dupes_result);
                page->dupes_page = 0;
            }
            if (page->dupes_status.error[0] && chrome && ui) {
                app_chrome_notify(chrome, ui, page->dupes_status.error, CUI_TONE_DANGER);
            }
        }
    }

    if (page->leftovers) {
        cleaner_leftovers_service_get_status(page->leftovers, &page->leftovers_status);
        if (page->leftovers_status.generation != page->synced_leftovers_gen) {
            page->synced_leftovers_gen = page->leftovers_status.generation;
            if (page->leftovers_status.scan_loaded) {
                if (page->leftovers_status.mode == CLEANER_LEFTOVER_MODE_APPDATA) {
                    if (cleaner_leftovers_service_copy_result(page->leftovers,
                                                              &page->leftovers_appdata_res)) {
                        page->leftovers_appdata_loaded = true;
                    }
                } else {
                    if (cleaner_leftovers_service_copy_result(page->leftovers,
                                                              &page->leftovers_empty_res)) {
                        page->leftovers_empty_loaded = true;
                    }
                }
            }
            if (page->leftovers_status.error[0] && chrome && ui) {
                app_chrome_notify(chrome, ui, page->leftovers_status.error, CUI_TONE_DANGER);
            }
        }
    }

    bool any_busy = (page->service && cleaner_service_is_busy(page->service)) ||
                    (page->analyzer && cleaner_analyzer_service_is_busy(page->analyzer)) ||
                    (page->dupes && cleaner_dupes_service_is_busy(page->dupes)) ||
                    (page->leftovers && cleaner_leftovers_service_is_busy(page->leftovers));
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
    page->sort.column = 4; /* Sort by Reclaimable Size descending */
    page->sort.descending = true;
    page->analyzer_sort.column = 2; /* Sort by Folder/File Size descending */
    page->analyzer_sort.descending = true;
    page->pending_recycle_node = -1;
    page->dupes_min_size_idx = 1; /* >= 64 KB default */
    page->leftovers_appdata_sort.column = 2; /* Size descending */
    page->leftovers_appdata_sort.descending = true;
    page->leftovers_empty_sort.column = 0; /* Name ascending */
    page->leftovers_empty_sort.descending = false;
    cleaner_analyzer_entry_list_init(&page->analyzer_entries);
    cleaner_dupes_result_init(&page->dupes_result);
    cleaner_leftovers_result_init(&page->leftovers_appdata_res);
    cleaner_leftovers_result_init(&page->leftovers_empty_res);

    /* Default quick folder for Duplicates & Empty Folders */
    char def_label[32], def_path[CLEANER_DUPES_PATH_MAX];
    if (cleaner_get_quick_folder(1, def_label, sizeof def_label, def_path, sizeof def_path) ||
        cleaner_get_quick_folder(0, def_label, sizeof def_label, def_path, sizeof def_path)) {
        snprintf(page->dupes_root_path, sizeof page->dupes_root_path, "%s", def_path);
        snprintf(page->leftover_empty_root, sizeof page->leftover_empty_root, "%s", def_path);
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

    page->dupes = cleaner_dupes_service_create();
    if (page->dupes) {
        cleaner_dupes_service_get_status(page->dupes, &page->dupes_status);
        page->synced_dupes_gen = page->dupes_status.generation;
    }

    page->leftovers = cleaner_leftovers_service_create();
    if (page->leftovers) {
        cleaner_leftovers_service_get_status(page->leftovers, &page->leftovers_status);
        page->synced_leftovers_gen = page->leftovers_status.generation;
    }
    refresh_drives(page);
}

void cleaner_page_shutdown(cleaner_page_state *page) {
    if (!page) return;
    if (page->leftovers) {
        cleaner_leftovers_service_destroy(page->leftovers);
        page->leftovers = NULL;
    }
    if (page->dupes) {
        cleaner_dupes_service_destroy(page->dupes);
        page->dupes = NULL;
    }
    if (page->analyzer) {
        cleaner_analyzer_service_destroy(page->analyzer);
        page->analyzer = NULL;
    }
    if (page->service) {
        cleaner_service_destroy(page->service);
        page->service = NULL;
    }
    cleaner_analyzer_entry_list_free(&page->analyzer_entries);
    cleaner_dupes_result_free(&page->dupes_result);
    cleaner_leftovers_result_free(&page->leftovers_appdata_res);
    cleaner_leftovers_result_free(&page->leftovers_empty_res);
    free(page->analyzer_view_indices);
    page->analyzer_view_indices = NULL;
    page->analyzer_view_cap = 0;
    free(page->leftovers_view_indices);
    free(page->leftovers_view_sel);
    page->leftovers_view_indices = NULL;
    page->leftovers_view_sel = NULL;
    page->leftovers_view_cap = 0;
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

/* ---------------- Active Task Progress Bar ---------------- */

static void draw_activity_bar(cleaner_page_state *page, cui_ctx *ui, float pad_x) {
    bool busy = page->status.scan_busy || page->status.clean_busy;
    if (!busy) return;

    cui_vec2 vp = cui_viewport_size(ui);
    cui_separator(ui);
    cui_row(ui, .width = CUI_FILL, .bg = CUI_COLOR_SURFACE_MUTED,
            .pad_x = pad_x, .pad_y = 7, .gap = 10,
            .align = CUI_ALIGN_CENTER, .wrap = true) {
        cui_spinner(ui, 14);

        char summary[160];
        if (page->status.clean_busy) {
            const char *verb = page->status.clean_dry_run ? "Dry run" : "Cleaning";
            if (page->status.clean_total_count > 1) {
                size_t current_step = page->status.clean_done_count + 1;
                if (current_step > page->status.clean_total_count) {
                    current_step = page->status.clean_total_count;
                }
                snprintf(summary, sizeof summary, "%s: %s (%zu of %zu)…",
                         verb,
                         page->status.active_target_name[0] ? page->status.active_target_name : "Working",
                         current_step,
                         page->status.clean_total_count);
            } else if (page->status.active_target_name[0]) {
                snprintf(summary, sizeof summary, "%s: %s…",
                         verb, page->status.active_target_name);
            } else {
                snprintf(summary, sizeof summary, "%s…", verb);
            }
        } else {
            snprintf(summary, sizeof summary, "Analyzing: %s…",
                     page->status.active_target_name[0] ? page->status.active_target_name : "Scanning");
        }
        cui_text(ui, summary, .font = CUI_FONT_MEDIUM, .size = 12, .nowrap = true);

        if (vp.x >= 600.0f) {
            if (page->status.clean_busy && page->status.clean_total_count > 1) {
                float frac = (float)page->status.clean_done_count /
                             (float)page->status.clean_total_count;
                cui_progress(ui, frac, .width = CUI_PX(96), .height = 5);
            } else {
                cui_progress(ui, 0.0f, .indeterminate = true, .width = CUI_PX(84), .height = 5);
            }
        }

        cui_spacer(ui);

        if (cui_button(ui, "Cancel", .variant = CUI_BUTTON_DANGER, .size = CUI_SIZE_SM,
                       .icon = CUI_ICON_X)) {
            cleaner_service_cancel(page->service);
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
                           .loading = page->status.clean_busy && page->status.clean_dry_run,
                           .tooltip = "Preview what would be cleaned without deleting any files")) {
                cleaner_service_request_clean(page->service, page->selected,
                                              page->target_count, true, page->skip_recent_24h);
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
                cleaner_service_request_clean(page->service, page->selected,
                                              page->target_count, false, page->skip_recent_24h);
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
                            winkit_history_record("Cleaner", "cleaner",
                                                  page->pending_recycle_is_dir ? "Recycle Folder" : "Recycle File",
                                                  ok_msg,
                                                  "Restore from Windows Recycle Bin.",
                                                  true);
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

/* ---------------- Duplicate File Finder Tab ---------------- */

static void draw_dupes_summary(const cleaner_page_state *page, cui_ctx *ui, bool narrow,
                               size_t sel_files, uint64_t sel_bytes) {
    char wasted_sz[32], sel_sz[32];
    cleaner_format_bytes(page->dupes_result.total_wasted_bytes, wasted_sz, sizeof wasted_sz);
    cleaner_format_bytes(sel_bytes, sel_sz, sizeof sel_sz);

    size_t extra_copies = page->dupes_result.file_count > page->dupes_result.group_count
        ? (page->dupes_result.file_count - page->dupes_result.group_count) : 0;

    if (narrow) {
        cui_card(ui, .pad = 10, .gap = 6) {
            cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER, .wrap = true) {
                char buf[64];
                snprintf(buf, sizeof buf, "Groups: %zu", page->dupes_result.group_count);
                cui_badge(ui, buf, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                snprintf(buf, sizeof buf, "Files: %zu", page->dupes_result.file_count);
                cui_badge(ui, buf, .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
                snprintf(buf, sizeof buf, "Wasted: %s", wasted_sz);
                cui_badge(ui, buf,
                          .tone = page->dupes_result.total_wasted_bytes > 0 ? CUI_TONE_WARNING : CUI_TONE_SUCCESS,
                          .size = CUI_SIZE_SM);
                if (sel_files > 0) {
                    snprintf(buf, sizeof buf, "Selected: %s (%zu)", sel_sz, sel_files);
                    cui_badge(ui, buf, .tone = CUI_TONE_DANGER, .size = CUI_SIZE_SM);
                }
            }
        }
        return;
    }

    cui_box(ui, .dir = CUI_GRID, .columns = 4, .min_column_width = 160.0f, .gap = 10) {
        cui_card(ui, .pad = 10, .gap = 4) {
            cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
                cui_icon(ui, CUI_ICON_LAYERS, 15, CUI_COLOR_ACCENT);
                cui_text(ui, "Duplicate Groups", .font = CUI_FONT_MEDIUM, .size = 12.5f, .nowrap = true);
            }
            char val[32];
            snprintf(val, sizeof val, "%zu", page->dupes_result.group_count);
            cui_text(ui, val, .font = CUI_FONT_DISPLAY, .size = 20, .tabular = true, .nowrap = true);
            char meta[64];
            snprintf(meta, sizeof meta, "%llu files scanned",
                     (unsigned long long)page->dupes_result.total_scanned_files);
            cui_text(ui, meta, .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
        }

        cui_card(ui, .pad = 10, .gap = 4) {
            cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
                cui_icon(ui, CUI_ICON_COPY, 15, CUI_COLOR_INFO);
                cui_text(ui, "Duplicate Files", .font = CUI_FONT_MEDIUM, .size = 12.5f, .nowrap = true);
            }
            char val[32];
            snprintf(val, sizeof val, "%zu", page->dupes_result.file_count);
            cui_text(ui, val, .font = CUI_FONT_DISPLAY, .size = 20, .tabular = true, .nowrap = true);
            char meta[64];
            snprintf(meta, sizeof meta, "%zu redundant cop%s",
                     extra_copies, extra_copies == 1 ? "y" : "ies");
            cui_text(ui, meta, .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
        }

        cui_card(ui, .pad = 10, .gap = 4) {
            cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
                cui_icon(ui, CUI_ICON_DATABASE, 15, CUI_COLOR_WARNING);
                cui_text(ui, "Total Wasted Space", .font = CUI_FONT_MEDIUM, .size = 12.5f, .nowrap = true);
            }
            cui_text(ui, wasted_sz, .font = CUI_FONT_DISPLAY, .size = 20, .tabular = true,
                     .color = page->dupes_result.total_wasted_bytes > 0 ? CUI_COLOR_ACCENT : CUI_COLOR_FOREGROUND,
                     .nowrap = true);
            cui_text(ui, "Verified byte-identical (SHA-256)", .size = 11.5f,
                     .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
        }

        cui_card(ui, .pad = 10, .gap = 4) {
            cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
                cui_icon(ui, CUI_ICON_TRASH_2, 15, sel_files > 0 ? CUI_COLOR_DANGER : CUI_COLOR_TEXT_SECONDARY);
                cui_text(ui, "Selected to Delete", .font = CUI_FONT_MEDIUM, .size = 12.5f, .nowrap = true);
            }
            cui_text(ui, sel_sz, .font = CUI_FONT_DISPLAY, .size = 20, .tabular = true,
                     .color = sel_files > 0 ? CUI_COLOR_DANGER : CUI_COLOR_TEXT_MUTED,
                     .nowrap = true);
            char meta[64];
            if (sel_files > 0) {
                snprintf(meta, sizeof meta, "%zu file%s marked for Recycle Bin",
                         sel_files, sel_files == 1 ? "" : "s");
            } else {
                snprintf(meta, sizeof meta, "Use a Keep preset or checkboxes");
            }
            cui_text(ui, meta, .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
        }
    }
}

static bool dupe_group_matches_filter(const cleaner_dupes_result *res,
                                      const cleaner_dupe_group *grp,
                                      const char *filter) {
    if (!filter || !filter[0]) return true;
    if (cleaner_str_contains_ci(grp->sha256, filter)) return true;
    for (size_t k = 0; k < grp->file_count; ++k) {
        const cleaner_dupe_file *f = &res->files[grp->first_file + k];
        if (cleaner_str_contains_ci(f->name, filter) ||
            cleaner_str_contains_ci(f->path, filter)) {
            return true;
        }
    }
    return false;
}

static void draw_dupes_tab(cleaner_page_state *page, cui_ctx *ui, app_chrome *chrome,
                           bool narrow, float pad_x) {
    bool scanning = page->dupes_status.scan_busy;

    size_t sel_files = 0;
    uint64_t sel_bytes = 0;
    size_t full_groups = 0;
    cleaner_dupes_count_selection(&page->dupes_result, &sel_files, &sel_bytes, &full_groups);

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
               .pad_x = pad_x, .pad_top = 12, .pad_bottom = 12, .gap = 10) {
        /* Target folder + filters + scan controls card */
        cui_card(ui, .pad = 10, .gap = 8) {
            /* Row 1: Folder input + Choose Folder + Quick Folder shortcuts */
            cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
                cui_box(ui, .width = CUI_FILL, .min_width = narrow ? 180.0f : 260.0f) {
                    int flags = cui_input(ui, "dupes-root-input", page->dupes_root_path,
                                          sizeof page->dupes_root_path,
                                          .placeholder = "Folder or drive path (e.g. C:\\Users\\...\\Downloads)",
                                          .icon = CUI_ICON_FOLDER,
                                          .size = CUI_SIZE_SM,
                                          .width = CUI_FILL,
                                          .disabled = scanning);
                    if ((flags & CUI_SUBMITTED) && !scanning && page->dupes_root_path[0]) {
                        dupes_start_scan(page);
                    }
                }

                if (cui_button(ui, "Choose Folder…", .icon = CUI_ICON_FOLDER_OPEN,
                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                               .disabled = scanning)) {
                    char picked[CLEANER_DUPES_PATH_MAX] = { 0 };
                    if (cui_app_file_dialog(NULL, &(cui_file_dialog_opts){
                            .kind = CUI_FILE_FOLDER,
                            .title = "Select Folder to Scan for Duplicates",
                        }, picked, sizeof picked)) {
                        snprintf(page->dupes_root_path, sizeof page->dupes_root_path, "%s", picked);
                    }
                }

                static const int k_quick_kinds[] = { 1, 4, 5, 6, 0 }; /* Downloads, Documents, Pictures, Desktop, User Profile */
                for (size_t i = 0; i < sizeof(k_quick_kinds) / sizeof(k_quick_kinds[0]); ++i) {
                    char qlabel[32], qpath[CLEANER_DUPES_PATH_MAX];
                    if (cleaner_get_quick_folder(k_quick_kinds[i], qlabel, sizeof qlabel,
                                                 qpath, sizeof qpath)) {
                        cui_push_id_int(ui, k_quick_kinds[i]);
                        bool is_cur = cleaner_str_eq_ci(page->dupes_root_path, qpath);
                        if (cui_button(ui, qlabel, .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                                       .selected = is_cur, .disabled = scanning,
                                       .tooltip = qpath)) {
                            snprintf(page->dupes_root_path, sizeof page->dupes_root_path, "%s", qpath);
                        }
                        cui_pop_id(ui);
                    }
                }
            }

            /* Row 2: Min Size + Extension filter + Scan / Cancel */
            cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
                static const char *const k_min_sizes[] = {
                    "Min: Any (>= 1 B)",
                    "Min: 64 KB",
                    "Min: 1 MB",
                    "Min: 10 MB",
                    "Min: 100 MB",
                };
                cui_select(ui, "dupes-min-size", k_min_sizes, 5, &page->dupes_min_size_idx,
                           .width = CUI_PX(152), .disabled = scanning);

                cui_box(ui, .width = CUI_FILL, .min_width = 160.0f) {
                    int eflags = cui_input(ui, "dupes-ext-filter", page->dupes_extensions,
                                           sizeof page->dupes_extensions,
                                           .placeholder = "Optional extensions (e.g. .jpg,.png,.mp4,.zip)",
                                           .icon = CUI_ICON_FILTER,
                                           .size = CUI_SIZE_SM,
                                           .clearable = true,
                                           .width = CUI_FILL,
                                           .disabled = scanning);
                    if ((eflags & CUI_SUBMITTED) && !scanning && page->dupes_root_path[0]) {
                        dupes_start_scan(page);
                    }
                }

                if (scanning) {
                    if (cui_button(ui, "Cancel", .icon = CUI_ICON_X,
                                   .variant = CUI_BUTTON_DANGER, .size = CUI_SIZE_SM)) {
                        if (page->dupes) cleaner_dupes_service_cancel(page->dupes);
                    }
                } else {
                    if (cui_button(ui, "Scan Duplicates", .icon = CUI_ICON_SEARCH,
                                   .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM,
                                   .disabled = !page->dupes_root_path[0] || !page->dupes)) {
                        dupes_start_scan(page);
                    }
                }
            }
        }

        /* Live progress card */
        if (scanning) {
            cui_card(ui, .pad = 12, .gap = 6) {
                cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
                    cui_spinner(ui, 15);
                    cui_badge(ui, cleaner_dupes_stage_label(page->dupes_status.stage),
                              .tone = CUI_TONE_ACCENT, .size = CUI_SIZE_SM);
                    char pmeta[160];
                    if (page->dupes_status.stage == CLEANER_DUPES_STAGE_WALKING) {
                        snprintf(pmeta, sizeof pmeta, "%llu files scanned (%llu matching filter)",
                                 (unsigned long long)page->dupes_status.files_walked,
                                 (unsigned long long)page->dupes_status.stage_done);
                    } else if (page->dupes_status.stage_total > 0) {
                        snprintf(pmeta, sizeof pmeta, "%llu / %llu candidates verified",
                                 (unsigned long long)page->dupes_status.stage_done,
                                 (unsigned long long)page->dupes_status.stage_total);
                    } else {
                        snprintf(pmeta, sizeof pmeta, "Preparing next verification stage…");
                    }
                    cui_text(ui, pmeta, .font = CUI_FONT_MEDIUM, .size = 12,
                             .tabular = true, .nowrap = true, .width = CUI_FILL);
                }

                bool indet = (page->dupes_status.stage == CLEANER_DUPES_STAGE_WALKING ||
                              page->dupes_status.stage_total == 0);
                cui_progress(ui, indet ? 0.0f : page->dupes_status.progress,
                             .indeterminate = indet, .width = CUI_FILL, .height = 6,
                             .tone = CUI_TONE_ACCENT);

                if (page->dupes_status.current_path[0]) {
                    cui_text(ui, page->dupes_status.current_path,
                             .font = CUI_FONT_MONO, .size = 11,
                             .color = CUI_COLOR_TEXT_MUTED, .nowrap = true, .width = CUI_FILL);
                }
            }
        }

        if (!page->dupes_status.scan_loaded) {
            if (!scanning) {
                cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                           .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER, .gap = 12) {
                    cui_empty_state(ui, "Find Byte-Identical Duplicate Files",
                                    .icon = CUI_ICON_COPY,
                                    .description = "Fast 3-stage scanner groups files by size, compares 4 KB head+tail hashes, and confirms exact matches with full SHA-256 before letting you safely recycle redundant copies.");
                }
            }
        } else {
            if (page->dupes_status.cancelled || page->dupes_status.truncated) {
                cui_alert(ui, page->dupes_status.cancelled ? "Scan cancelled early" : "Candidate limit reached",
                          .description = page->dupes_status.cancelled
                              ? "Duplicate scan was cancelled before completing all stages."
                              : "Large folder tree hit the 500,000-file candidate cap; narrow the folder or raise minimum file size.",
                          .tone = CUI_TONE_WARNING);
            }

            draw_dupes_summary(page, ui, narrow, sel_files, sel_bytes);

            if (page->dupes_result.group_count == 0) {
                cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                           .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
                    char desc[160];
                    snprintf(desc, sizeof desc,
                             "Scanned %llu files in %s — no byte-identical duplicates matched your size and extension filters.",
                             (unsigned long long)page->dupes_result.total_scanned_files,
                             page->dupes_status.root_path[0] ? page->dupes_status.root_path : "selected folder");
                    cui_empty_state(ui, "No duplicate files found",
                                    .icon = CUI_ICON_CIRCLE_CHECK,
                                    .description = desc);
                }
            } else {
                /* Smart Auto-Select + Search + Recycle toolbar */
                cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER, .wrap = true) {
                    cui_box(ui, .width = CUI_FILL, .min_width = 150.0f) {
                        if (cui_search(ui, "dupes-result-search", page->dupes_filter,
                                       sizeof page->dupes_filter,
                                       .placeholder = "Filter duplicate groups by file name, path, or hash…",
                                       .width = CUI_FILL) & CUI_CHANGED) {
                            page->dupes_page = 0;
                        }
                        if (page->focus_search_pending) {
                            cui_set_focus(ui, cui_last_id(ui));
                            page->focus_search_pending = false;
                        }
                    }

                    if (cui_button(ui, "Keep Oldest", .icon = CUI_ICON_CLOCK,
                                   .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                                   .tooltip = "Select newer copies for deletion, always keeping the oldest copy in every group")) {
                        cleaner_dupes_apply_preset(&page->dupes_result, CLEANER_DUPES_KEEP_OLDEST);
                    }
                    if (cui_button(ui, "Keep Newest", .icon = CUI_ICON_SPARKLES,
                                   .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                                   .tooltip = "Select older copies for deletion, always keeping the newest copy in every group")) {
                        cleaner_dupes_apply_preset(&page->dupes_result, CLEANER_DUPES_KEEP_NEWEST);
                    }
                    if (cui_button(ui, "Keep Shortest Path", .icon = CUI_ICON_FOLDER,
                                   .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                                   .tooltip = "Select deeper/longer paths for deletion, always keeping the shortest path in every group")) {
                        cleaner_dupes_apply_preset(&page->dupes_result, CLEANER_DUPES_KEEP_SHORTEST_PATH);
                    }
                    if (cui_button(ui, "Clear Selection", .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                                   .disabled = sel_files == 0)) {
                        cleaner_dupes_apply_preset(&page->dupes_result, CLEANER_DUPES_CLEAR_SELECTION);
                    }

                    char rbtn[80];
                    if (sel_files > 0) {
                        char ssz[32];
                        cleaner_format_bytes(sel_bytes, ssz, sizeof ssz);
                        snprintf(rbtn, sizeof rbtn, "Move Selected to Recycle Bin (%zu · %s)###dupes-del",
                                 sel_files, ssz);
                    } else {
                        snprintf(rbtn, sizeof rbtn, "Move Selected to Recycle Bin###dupes-del");
                    }
                    if (cui_button(ui, rbtn, .icon = CUI_ICON_TRASH_2,
                                   .variant = CUI_BUTTON_DANGER, .size = CUI_SIZE_SM,
                                   .disabled = sel_files == 0 || scanning)) {
                        page->dupes_recycle_confirm_open = true;
                    }
                }

                /* Count matching groups and paginate so thousands of groups stay fast */
                enum { DUPES_PER_PAGE = 30 };
                size_t match_total = 0;
                for (size_t g = 0; g < page->dupes_result.group_count; ++g) {
                    if (dupe_group_matches_filter(&page->dupes_result,
                                                  &page->dupes_result.groups[g],
                                                  page->dupes_filter)) {
                        match_total++;
                    }
                }

                int total_pages = (int)((match_total + DUPES_PER_PAGE - 1) / DUPES_PER_PAGE);
                if (total_pages < 1) total_pages = 1;
                if (page->dupes_page >= total_pages) page->dupes_page = total_pages - 1;
                if (page->dupes_page < 0) page->dupes_page = 0;

                if (match_total == 0) {
                    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                               .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
                        cui_empty_state(ui, "No matching duplicate groups",
                                        .icon = CUI_ICON_FILTER,
                                        .description = "Clear the search box to see all duplicate groups.");
                    }
                } else {
                    size_t page_start = (size_t)page->dupes_page * DUPES_PER_PAGE;
                    size_t page_end = page_start + DUPES_PER_PAGE;

                    cui_scroll(ui, .id = "dupes-groups-scroll", .width = CUI_FILL,
                               .height = CUI_FILL, .gap = 8) {
                        size_t seen = 0;
                        for (size_t g = 0; g < page->dupes_result.group_count; ++g) {
                            cleaner_dupe_group *grp = &page->dupes_result.groups[g];
                            if (!dupe_group_matches_filter(&page->dupes_result, grp, page->dupes_filter)) {
                                continue;
                            }
                            bool in_page = (seen >= page_start && seen < page_end);
                            seen++;
                            if (!in_page) continue;

                            const cleaner_dupe_file *rep = &page->dupes_result.files[grp->first_file];
                            size_t grp_sel = 0;
                            for (size_t k = 0; k < grp->file_count; ++k) {
                                if (page->dupes_result.files[grp->first_file + k].selected) grp_sel++;
                            }

                            cui_push_id_int(ui, (int)g);
                            cui_card(ui, .pad = 10, .gap = 6) {
                                /* Group header */
                                cui_row(ui, .width = CUI_FILL, .gap = 8,
                                        .align = CUI_ALIGN_CENTER, .wrap = true) {
                                    if (cui_icon_button(ui,
                                                        grp->expanded ? CUI_ICON_CHEVRON_DOWN : CUI_ICON_CHEVRON_RIGHT,
                                                        .size = CUI_SIZE_SM,
                                                        .tooltip = grp->expanded ? "Collapse group" : "Expand group")) {
                                        grp->expanded = !grp->expanded;
                                    }
                                    cui_icon(ui, CUI_ICON_FILE, 15, CUI_COLOR_ACCENT);
                                    cui_text(ui, rep->name, .font = CUI_FONT_MEDIUM, .size = 12.5f,
                                             .nowrap = true, .width = CUI_FILL);

                                    char fsz[32], wsz[32], cnt_buf[32], hash_buf[24];
                                    cleaner_format_bytes(grp->file_size, fsz, sizeof fsz);
                                    cleaner_format_bytes(grp->wasted_bytes, wsz, sizeof wsz);
                                    snprintf(cnt_buf, sizeof cnt_buf, "%zu copies", grp->file_count);
                                    snprintf(hash_buf, sizeof hash_buf, "SHA256 %.12s", grp->sha256);

                                    cui_badge(ui, fsz, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                                    cui_badge(ui, cnt_buf, .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
                                    char wlabel[48];
                                    snprintf(wlabel, sizeof wlabel, "Wasted %s", wsz);
                                    cui_badge(ui, wlabel, .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
                                    if (!narrow) {
                                        cui_code(ui, hash_buf);
                                        cui_tooltip(ui, grp->sha256);
                                    }
                                    if (grp_sel > 0) {
                                        char sbadge[40];
                                        snprintf(sbadge, sizeof sbadge, "%zu selected", grp_sel);
                                        cui_badge(ui, sbadge,
                                                  .tone = (grp_sel == grp->file_count) ? CUI_TONE_DANGER : CUI_TONE_ACCENT,
                                                  .size = CUI_SIZE_SM);
                                    }
                                }

                                if (grp->expanded) {
                                    cui_separator(ui);
                                    for (size_t k = 0; k < grp->file_count; ++k) {
                                        cleaner_dupe_file *f = &page->dupes_result.files[grp->first_file + k];
                                        cui_push_id_int(ui, (int)k);
                                        cui_row(ui, .width = CUI_FILL, .gap = 8,
                                                .pad_y = 2, .align = CUI_ALIGN_CENTER) {
                                            cui_checkbox(ui, "##dupe-sel", &f->selected,
                                                         .disabled = !f->can_recycle);
                                            cui_text(ui, f->path, .font = CUI_FONT_MONO, .size = 11.5f,
                                                     .color = f->selected ? CUI_COLOR_DANGER : CUI_COLOR_FOREGROUND,
                                                     .nowrap = true, .width = CUI_FILL);
                                            cui_tooltip(ui, f->path);
                                            if (!narrow) {
                                                cui_text(ui, f->modified_display, .size = 11.5f,
                                                         .tabular = true, .color = CUI_COLOR_TEXT_MUTED,
                                                         .nowrap = true);
                                            }
                                            if (cui_icon_button(ui, CUI_ICON_FOLDER_OPEN, .size = CUI_SIZE_SM,
                                                                .tooltip = "Reveal file in Explorer")) {
                                                cleaner_analyzer_reveal_in_explorer(f->path, false);
                                            }
                                        }
                                        cui_pop_id(ui);
                                    }
                                }
                            }
                            cui_pop_id(ui);
                        }
                    }

                    if (total_pages > 1) {
                        cui_row(ui, .width = CUI_FILL, .align = CUI_ALIGN_CENTER,
                                .justify = CUI_JUSTIFY_CENTER) {
                            cui_pagination(ui, "dupes-pagination", &page->dupes_page, total_pages);
                        }
                    }
                }
            }
        }
    }

    /* Duplicate Recycle confirmation dialog */
    if (page->dupes_recycle_confirm_open) {
        char ssz[32];
        cleaner_format_bytes(sel_bytes, ssz, sizeof ssz);
        cui_dialog(ui, "Move Duplicate Files to Recycle Bin", &page->dupes_recycle_confirm_open, .width = 460) {
            cui_column(ui, .gap = 10) {
                char desc[256];
                snprintf(desc, sizeof desc,
                         "Move %zu selected duplicate file%s (%s) to the Windows Recycle Bin? You can restore them from the Recycle Bin later.",
                         sel_files, sel_files == 1 ? "" : "s", ssz);
                cui_text(ui, desc, .size = 13);

                if (full_groups > 0) {
                    char warn[192];
                    snprintf(warn, sizeof warn,
                             "%zu group%s currently have ALL copies selected. No copy will remain outside the Recycle Bin unless you uncheck at least one copy.",
                             full_groups, full_groups == 1 ? "" : "s");
                    cui_alert(ui, "All copies selected in a group",
                              .description = warn, .tone = CUI_TONE_WARNING);
                }

                cui_dialog_footer(ui) {
                    if (cui_button(ui, "Cancel", .variant = CUI_BUTTON_GHOST)) {
                        page->dupes_recycle_confirm_open = false;
                    }
                    if (cui_button(ui, "Move to Recycle Bin", .icon = CUI_ICON_TRASH_2,
                                   .variant = CUI_BUTTON_DANGER, .disabled = sel_files == 0)) {
                        uint64_t freed = 0;
                        size_t failed = 0;
                        char last_err[200] = { 0 };
                        size_t deleted = cleaner_dupes_recycle_selected(&page->dupes_result,
                                                                        &freed, &failed,
                                                                        last_err, sizeof last_err);
                        char fsz[32];
                        cleaner_format_bytes(freed, fsz, sizeof fsz);
                        if (deleted > 0) {
                            char msg[200];
                            if (failed > 0) {
                                snprintf(msg, sizeof msg,
                                         "Moved %zu duplicate file%s (%s) to Recycle Bin (%zu failed).",
                                         deleted, deleted == 1 ? "" : "s", fsz, failed);
                            } else {
                                snprintf(msg, sizeof msg,
                                         "Moved %zu duplicate file%s (%s) to Recycle Bin.",
                                         deleted, deleted == 1 ? "" : "s", fsz);
                            }
                            winkit_history_record("Cleaner", "cleaner",
                                                  "Recycle Duplicate Files",
                                                  msg,
                                                  "Restore deleted files from Windows Recycle Bin.",
                                                  failed == 0);
                            if (chrome) {
                                app_chrome_notify(chrome, ui, msg,
                                                  failed > 0 ? CUI_TONE_WARNING : CUI_TONE_SUCCESS);
                            }
                            refresh_drives(page);
                        } else if (chrome) {
                            app_chrome_notify(chrome, ui,
                                              last_err[0] ? last_err : "Could not move selected files to Recycle Bin.",
                                              CUI_TONE_DANGER);
                        }
                        page->dupes_recycle_confirm_open = false;
                    }
                }
            }
        }
    }
}

/* ---------------- Leftover AppData & Empty Folders Tab ---------------- */

static void draw_leftovers_tab(cleaner_page_state *page, cui_ctx *ui, app_chrome *chrome,
                               bool narrow, float pad_x) {
    bool scanning = page->leftovers_status.scan_busy;
    bool empty_mode = (page->leftover_mode == CLEANER_LEFTOVER_MODE_EMPTY_DIRS);
    cleaner_leftovers_result *res = empty_mode ? &page->leftovers_empty_res : &page->leftovers_appdata_res;
    bool loaded = empty_mode ? page->leftovers_empty_loaded : page->leftovers_appdata_loaded;
    cui_table_sort *active_sort = empty_mode ? &page->leftovers_empty_sort : &page->leftovers_appdata_sort;
    size_t sel_count = 0;
    uint64_t sel_bytes = 0;
    uint64_t total_nested = 0;

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
               .pad_x = pad_x, .pad_top = 12, .pad_bottom = 12, .gap = 10) {
        /* Mode switcher & scan bar */
        cui_card(ui, .pad = 10, .gap = 8) {
            cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
                static const char *const sub_modes[] = { "Orphaned AppData", "Empty Folders" };
                static const char *const sub_icons[] = { CUI_ICON_ARCHIVE, CUI_ICON_FOLDER };
                if (cui_segmented(ui, "leftovers-submode", sub_modes, 2, &page->leftover_mode,
                                  .size = CUI_SIZE_SM, .icons = sub_icons)) {
                    page->leftovers_filter[0] = '\0';
                    empty_mode = (page->leftover_mode == CLEANER_LEFTOVER_MODE_EMPTY_DIRS);
                    res = empty_mode ? &page->leftovers_empty_res : &page->leftovers_appdata_res;
                    loaded = empty_mode ? page->leftovers_empty_loaded : page->leftovers_appdata_loaded;
                    active_sort = empty_mode ? &page->leftovers_empty_sort : &page->leftovers_appdata_sort;
                }

                if (!empty_mode) {
                    cui_text(ui, "Cross-references %APPDATA% & %LOCALAPPDATA% against installed apps (protected OS folders excluded).",
                             .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED, .width = CUI_FILL);
                    if (scanning) {
                        if (cui_button(ui, "Cancel", .icon = CUI_ICON_X,
                                       .variant = CUI_BUTTON_DANGER, .size = CUI_SIZE_SM)) {
                            if (page->leftovers) cleaner_leftovers_service_cancel(page->leftovers);
                        }
                    } else {
                        if (cui_button(ui, "Scan AppData", .icon = CUI_ICON_SEARCH,
                                       .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM,
                                       .disabled = !page->leftovers)) {
                            cleaner_leftovers_service_request_appdata_scan(page->leftovers);
                        }
                    }
                } else {
                    cui_spacer(ui);
                    if (scanning) {
                        if (cui_button(ui, "Cancel", .icon = CUI_ICON_X,
                                       .variant = CUI_BUTTON_DANGER, .size = CUI_SIZE_SM)) {
                            if (page->leftovers) cleaner_leftovers_service_cancel(page->leftovers);
                        }
                    } else {
                        if (cui_button(ui, "Scan Empty Folders", .icon = CUI_ICON_SEARCH,
                                       .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM,
                                       .disabled = !page->leftovers || !page->leftover_empty_root[0])) {
                            cleaner_leftovers_service_request_empty_scan(page->leftovers,
                                                                         page->leftover_empty_root);
                        }
                    }
                }
            }

            if (empty_mode) {
                cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
                    cui_box(ui, .width = CUI_FILL, .min_width = narrow ? 180.0f : 260.0f) {
                        int flags = cui_input(ui, "leftover-empty-root", page->leftover_empty_root,
                                              sizeof page->leftover_empty_root,
                                              .placeholder = "Folder to scan for empty directory trees…",
                                              .icon = CUI_ICON_FOLDER,
                                              .size = CUI_SIZE_SM,
                                              .width = CUI_FILL,
                                              .disabled = scanning);
                        if ((flags & CUI_SUBMITTED) && !scanning && page->leftovers &&
                            page->leftover_empty_root[0]) {
                            cleaner_leftovers_service_request_empty_scan(page->leftovers,
                                                                         page->leftover_empty_root);
                        }
                    }

                    if (cui_button(ui, "Choose Folder…", .icon = CUI_ICON_FOLDER_OPEN,
                                   .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                                   .disabled = scanning)) {
                        char picked[CLEANER_LEFTOVERS_PATH_MAX] = { 0 };
                        if (cui_app_file_dialog(NULL, &(cui_file_dialog_opts){
                                .kind = CUI_FILE_FOLDER,
                                .title = "Select Folder to Scan for Empty Subfolders",
                            }, picked, sizeof picked)) {
                            snprintf(page->leftover_empty_root, sizeof page->leftover_empty_root, "%s", picked);
                        }
                    }

                    static const int k_empty_quick[] = { 1, 4, 5, 6 }; /* Downloads, Documents, Pictures, Desktop */
                    for (size_t i = 0; i < sizeof(k_empty_quick) / sizeof(k_empty_quick[0]); ++i) {
                        char qlabel[32], qpath[CLEANER_LEFTOVERS_PATH_MAX];
                        if (cleaner_get_quick_folder(k_empty_quick[i], qlabel, sizeof qlabel,
                                                     qpath, sizeof qpath)) {
                            cui_push_id_int(ui, k_empty_quick[i]);
                            bool is_cur = cleaner_str_eq_ci(page->leftover_empty_root, qpath);
                            if (cui_button(ui, qlabel, .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                                           .selected = is_cur, .disabled = scanning,
                                           .tooltip = qpath)) {
                                snprintf(page->leftover_empty_root, sizeof page->leftover_empty_root, "%s", qpath);
                            }
                            cui_pop_id(ui);
                        }
                    }
                }
            }
        }

        for (size_t i = 0; i < res->count; ++i) {
            total_nested += res->items[i].dir_count;
            if (res->items[i].selected) {
                sel_count++;
                sel_bytes += res->items[i].size_bytes;
            }
        }

        /* Live scanning card */
        if (scanning) {
            cui_card(ui, .pad = 12, .gap = 6) {
                cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                    cui_spinner(ui, 15);
                    char hdr[192];
                    if (page->leftovers_status.mode == CLEANER_LEFTOVER_MODE_APPDATA) {
                        char bsz[32];
                        cleaner_format_bytes(page->leftovers_status.total_bytes, bsz, sizeof bsz);
                        snprintf(hdr, sizeof hdr,
                                 "Scanning AppData — checked %llu folders against %zu installed apps (%zu likely leftovers · %s)",
                                 (unsigned long long)page->leftovers_status.scanned_dirs,
                                 page->leftovers_status.installed_apps_count,
                                 page->leftovers_status.found_count, bsz);
                    } else {
                        snprintf(hdr, sizeof hdr,
                                 "Scanning %s — checked %llu folders (%zu empty trees found)",
                                 page->leftovers_status.root_path,
                                 (unsigned long long)page->leftovers_status.scanned_dirs,
                                 page->leftovers_status.found_count);
                    }
                    cui_text(ui, hdr, .font = CUI_FONT_MEDIUM, .size = 12.5f,
                             .tabular = true, .nowrap = true, .width = CUI_FILL);
                }
                cui_progress(ui, 0.0f, .indeterminate = true, .width = CUI_FILL, .height = 5);
                if (page->leftovers_status.current_path[0]) {
                    cui_text(ui, page->leftovers_status.current_path,
                             .font = CUI_FONT_MONO, .size = 11,
                             .color = CUI_COLOR_TEXT_MUTED, .nowrap = true, .width = CUI_FILL);
                }
            }
        }

        if (!loaded) {
            if (!scanning) {
                cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                           .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER, .gap = 12) {
                    if (!empty_mode) {
                        if (cui_empty_state(ui, "Scan for Orphaned AppData Folders",
                                            .icon = CUI_ICON_ARCHIVE,
                                            .description = "Inspects top-level folders in %APPDATA% and %LOCALAPPDATA% whose app is no longer listed in Windows Uninstall keys or Program Files. Protected Windows, Microsoft, and runtime folders are always excluded.",
                                            .action = "Scan AppData Now")) {
                            if (page->leftovers) {
                                cleaner_leftovers_service_request_appdata_scan(page->leftovers);
                            }
                        }
                    } else {
                        if (cui_empty_state(ui, "Find Empty Folder Trees",
                                            .icon = CUI_ICON_FOLDER,
                                            .description = "Locates completely empty directory trees (0 files recursively, skipping symlinks and protected system roots) so you can safely move them to the Recycle Bin.",
                                            .action = "Scan Selected Folder")) {
                            if (page->leftovers && page->leftover_empty_root[0]) {
                                cleaner_leftovers_service_request_empty_scan(page->leftovers,
                                                                             page->leftover_empty_root);
                            }
                        }
                    }
                }
            }
        } else {
            if (res->cancelled) {
                cui_alert(ui, "Partial scan results",
                          .description = "Scan was cancelled early; results shown reflect folders checked before cancellation.",
                          .tone = CUI_TONE_WARNING);
            }

            /* Summary badges strip */
            cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER, .wrap = true) {
                char buf[96];
                if (!empty_mode) {
                    char tsz[32], ssz[32];
                    cleaner_format_bytes(res->total_bytes, tsz, sizeof tsz);
                    cleaner_format_bytes(sel_bytes, ssz, sizeof ssz);
                    snprintf(buf, sizeof buf, "Likely Leftovers: %zu", res->count);
                    cui_badge(ui, buf, .tone = res->count > 0 ? CUI_TONE_WARNING : CUI_TONE_SUCCESS, .size = CUI_SIZE_SM);
                    snprintf(buf, sizeof buf, "Total Size: %s", tsz);
                    cui_badge(ui, buf, .tone = CUI_TONE_ACCENT, .size = CUI_SIZE_SM);
                    snprintf(buf, sizeof buf, "Installed Apps Checked: %zu", res->installed_apps_count);
                    cui_badge(ui, buf, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                    if (sel_count > 0) {
                        snprintf(buf, sizeof buf, "Selected: %zu (%s)", sel_count, ssz);
                        cui_badge(ui, buf, .tone = CUI_TONE_DANGER, .size = CUI_SIZE_SM);
                    }
                } else {
                    snprintf(buf, sizeof buf, "Empty Trees: %zu", res->count);
                    cui_badge(ui, buf, .tone = res->count > 0 ? CUI_TONE_INFO : CUI_TONE_SUCCESS, .size = CUI_SIZE_SM);
                    if (total_nested > 0) {
                        snprintf(buf, sizeof buf, "Nested Empty Subdirs: %llu", (unsigned long long)total_nested);
                        cui_badge(ui, buf, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                    }
                    snprintf(buf, sizeof buf, "Folders Checked: %llu", (unsigned long long)res->scanned_dirs);
                    cui_badge(ui, buf, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                    if (sel_count > 0) {
                        snprintf(buf, sizeof buf, "Selected: %zu", sel_count);
                        cui_badge(ui, buf, .tone = CUI_TONE_DANGER, .size = CUI_SIZE_SM);
                    }
                }
            }

            if (res->count == 0) {
                cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                           .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
                    cui_empty_state(ui,
                                    empty_mode ? "No empty folder trees found" : "No leftover AppData folders found",
                                    .icon = CUI_ICON_CIRCLE_CHECK,
                                    .description = empty_mode
                                        ? "Every subdirectory scanned contains files or protected entries."
                                        : "All non-protected AppData folders matched an installed application on this PC.");
                }
            } else {
                /* Filter + selection + Recycle toolbar */
                cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER, .wrap = true) {
                    cui_box(ui, .width = CUI_FILL, .min_width = 160.0f) {
                        cui_search(ui, "leftovers-search", page->leftovers_filter,
                                   sizeof page->leftovers_filter,
                                   .placeholder = empty_mode
                                       ? "Filter empty folders by name or path…"
                                       : "Filter leftover folders by app name, Roaming/Local, or path…",
                                   .width = CUI_FILL);
                        if (page->focus_search_pending) {
                            cui_set_focus(ui, cui_last_id(ui));
                            page->focus_search_pending = false;
                        }
                    }

                    if (cui_button(ui, "Select All", .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                                   .disabled = scanning)) {
                        for (size_t i = 0; i < res->count; ++i) {
                            if (res->items[i].can_recycle) res->items[i].selected = true;
                        }
                    }
                    if (cui_button(ui, "Clear", .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                                   .disabled = scanning || sel_count == 0)) {
                        for (size_t i = 0; i < res->count; ++i) res->items[i].selected = false;
                    }

                    char rbtn[80];
                    if (sel_count > 0 && !empty_mode) {
                        char ssz[32];
                        cleaner_format_bytes(sel_bytes, ssz, sizeof ssz);
                        snprintf(rbtn, sizeof rbtn, "Move Selected to Recycle Bin (%zu · %s)###lo-del",
                                 sel_count, ssz);
                    } else if (sel_count > 0) {
                        snprintf(rbtn, sizeof rbtn, "Move Selected to Recycle Bin (%zu)###lo-del",
                                 sel_count);
                    } else {
                        snprintf(rbtn, sizeof rbtn, "Move Selected to Recycle Bin###lo-del");
                    }
                    if (cui_button(ui, rbtn, .icon = CUI_ICON_TRASH_2,
                                   .variant = CUI_BUTTON_DANGER, .size = CUI_SIZE_SM,
                                   .disabled = scanning || sel_count == 0)) {
                        page->leftovers_recycle_confirm_open = true;
                    }
                }

                /* Grow view scratch arrays */
                if (res->count > page->leftovers_view_cap) {
                    size_t ncap = res->count;
                    int *ni = realloc(page->leftovers_view_indices, ncap * sizeof(int));
                    bool *ns = realloc(page->leftovers_view_sel, ncap * sizeof(bool));
                    if (ni && ns) {
                        page->leftovers_view_indices = ni;
                        page->leftovers_view_sel = ns;
                        page->leftovers_view_cap = ncap;
                    } else {
                        if (ni) page->leftovers_view_indices = ni;
                        if (ns) page->leftovers_view_sel = ns;
                    }
                }

                size_t vcount = 0;
                if (page->leftovers_view_indices && page->leftovers_view_sel) {
                    for (size_t i = 0; i < res->count && i < page->leftovers_view_cap; ++i) {
                        const cleaner_leftover_item *it = &res->items[i];
                        if (page->leftovers_filter[0] &&
                            !cleaner_str_contains_ci(it->name, page->leftovers_filter) &&
                            !cleaner_str_contains_ci(it->full_path, page->leftovers_filter) &&
                            !cleaner_str_contains_ci(it->location, page->leftovers_filter)) {
                            continue;
                        }
                        page->leftovers_view_indices[vcount++] = (int)i;
                    }
                    if (vcount > 1) {
                        g_lo_sort.items = res->items;
                        g_lo_sort.col = active_sort->column;
                        g_lo_sort.desc = active_sort->descending;
                        g_lo_sort.empty_mode = empty_mode;
                        qsort(page->leftovers_view_indices, vcount, sizeof(int), cmp_leftover_indices);
                    }
                    for (size_t r = 0; r < vcount; ++r) {
                        page->leftovers_view_sel[r] = res->items[page->leftovers_view_indices[r]].selected;
                    }
                }

                if (vcount == 0) {
                    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                               .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
                        cui_empty_state(ui, "No matching folders",
                                        .icon = CUI_ICON_FILTER,
                                        .description = "Clear the search filter to see all scanned folders.");
                    }
                } else if (!empty_mode) {
                    static const cui_grid_column appdata_cols[] = {
                        { "Folder",        280, CUI_TEXT_LEFT, true,  false, 0 },
                        { "Location",       92, CUI_TEXT_LEFT, true,  false, 2 },
                        { "Size",           96, CUI_TEXT_END,  true,  false, 1 },
                        { "Files",          78, CUI_TEXT_END,  true,  false, 3 },
                        { "Last Modified", 128, CUI_TEXT_END,  true,  false, 2 },
                        { "Actions",        64, CUI_TEXT_END,  false, true,  0 },
                    };

                    int first = 0, last = 0;
                    if (cui_data_grid_begin(ui, "leftovers-appdata-grid", appdata_cols, 6, (int)vcount,
                                            &first, &last, .height = CUI_FILL, .row_height = 46,
                                            .striped = true, .selected = page->leftovers_view_sel,
                                            .sort = active_sort)) {
                        for (int r = first; r < last; ++r) {
                            const cleaner_leftover_item *it =
                                &res->items[page->leftovers_view_indices[r]];
                            cui_data_grid_row(ui, r);

                            /* Col 0: Folder */
                            cui_data_grid_cell(ui);
                            cui_icon(ui, CUI_ICON_FOLDER, 15, CUI_COLOR_WARNING);
                            cui_column(ui, .width = CUI_FILL, .gap = 1) {
                                cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
                                    cui_text(ui, it->name, .font = CUI_FONT_MEDIUM, .size = 12,
                                             .nowrap = true);
                                    cui_badge(ui, "Likely Leftover", .tone = CUI_TONE_WARNING,
                                              .size = CUI_SIZE_SM);
                                }
                                cui_text(ui, it->full_path, .font = CUI_FONT_MONO, .size = 10.5f,
                                         .color = CUI_COLOR_TEXT_MUTED, .nowrap = true, .width = CUI_FILL);
                            }

                            /* Col 1: Location */
                            cui_data_grid_cell(ui);
                            cui_badge(ui, it->location,
                                      .tone = cleaner_str_eq_ci(it->location, "Roaming")
                                          ? CUI_TONE_INFO : CUI_TONE_NEUTRAL,
                                      .size = CUI_SIZE_SM);

                            /* Col 2: Size */
                            cui_data_grid_cell(ui);
                            cui_spacer(ui);
                            char sz[32];
                            cleaner_format_bytes(it->size_bytes, sz, sizeof sz);
                            cui_text(ui, sz, .font = CUI_FONT_MEDIUM, .size = 12, .tabular = true,
                                     .color = it->size_bytes >= (10ULL * 1024ULL * 1024ULL)
                                         ? CUI_COLOR_ACCENT : CUI_COLOR_FOREGROUND,
                                     .nowrap = true);

                            /* Col 3: Files */
                            cui_data_grid_cell(ui);
                            cui_spacer(ui);
                            char fbuf[32];
                            snprintf(fbuf, sizeof fbuf, "%llu", (unsigned long long)it->file_count);
                            cui_text(ui, fbuf, .size = 12, .tabular = true,
                                     .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);

                            /* Col 4: Last Modified */
                            cui_data_grid_cell(ui);
                            cui_spacer(ui);
                            cui_text(ui, it->modified_display, .size = 11.5f, .tabular = true,
                                     .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);

                            /* Col 5: Actions */
                            cui_data_grid_cell(ui);
                            cui_push_id_int(ui, r);
                            cui_spacer(ui);
                            if (cui_icon_button(ui, CUI_ICON_FOLDER_OPEN, .size = CUI_SIZE_SM,
                                                .tooltip = "Open folder in Explorer")) {
                                cleaner_analyzer_reveal_in_explorer(it->full_path, true);
                            }
                            cui_pop_id(ui);
                        }
                        cui_data_grid_end(ui);
                    }
                    for (size_t r = 0; r < vcount; ++r) {
                        int idx = page->leftovers_view_indices[r];
                        res->items[idx].selected = page->leftovers_view_sel[r] && res->items[idx].can_recycle;
                    }
                } else {
                    static const cui_grid_column empty_cols[] = {
                        { "Empty Folder",  340, CUI_TEXT_LEFT, true,  false, 0 },
                        { "Nested Empty",  120, CUI_TEXT_END,  true,  false, 2 },
                        { "Last Modified", 136, CUI_TEXT_END,  true,  false, 2 },
                        { "Actions",        64, CUI_TEXT_END,  false, true,  0 },
                    };

                    int first = 0, last = 0;
                    if (cui_data_grid_begin(ui, "leftovers-empty-grid", empty_cols, 4, (int)vcount,
                                            &first, &last, .height = CUI_FILL, .row_height = 46,
                                            .striped = true, .selected = page->leftovers_view_sel,
                                            .sort = active_sort)) {
                        for (int r = first; r < last; ++r) {
                            const cleaner_leftover_item *it =
                                &res->items[page->leftovers_view_indices[r]];
                            cui_data_grid_row(ui, r);

                            /* Col 0: Folder */
                            cui_data_grid_cell(ui);
                            cui_icon(ui, CUI_ICON_FOLDER, 15, CUI_COLOR_TEXT_SECONDARY);
                            cui_column(ui, .width = CUI_FILL, .gap = 1) {
                                cui_text(ui, it->name, .font = CUI_FONT_MEDIUM, .size = 12,
                                         .nowrap = true, .width = CUI_FILL);
                                cui_text(ui, it->full_path, .font = CUI_FONT_MONO, .size = 10.5f,
                                         .color = CUI_COLOR_TEXT_MUTED, .nowrap = true, .width = CUI_FILL);
                            }

                            /* Col 1: Nested Empty */
                            cui_data_grid_cell(ui);
                            cui_spacer(ui);
                            if (it->dir_count > 0) {
                                char nbuf[48];
                                snprintf(nbuf, sizeof nbuf, "+%llu subfolder%s",
                                         (unsigned long long)it->dir_count,
                                         it->dir_count == 1 ? "" : "s");
                                cui_badge(ui, nbuf, .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
                            } else {
                                cui_text(ui, "Empty leaf", .size = 11.5f,
                                         .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
                            }

                            /* Col 2: Last Modified */
                            cui_data_grid_cell(ui);
                            cui_spacer(ui);
                            cui_text(ui, it->modified_display, .size = 11.5f, .tabular = true,
                                     .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);

                            /* Col 3: Actions */
                            cui_data_grid_cell(ui);
                            cui_push_id_int(ui, r);
                            cui_spacer(ui);
                            if (cui_icon_button(ui, CUI_ICON_FOLDER_OPEN, .size = CUI_SIZE_SM,
                                                .tooltip = "Open folder in Explorer")) {
                                cleaner_analyzer_reveal_in_explorer(it->full_path, true);
                            }
                            cui_pop_id(ui);
                        }
                        cui_data_grid_end(ui);
                    }
                    for (size_t r = 0; r < vcount; ++r) {
                        int idx = page->leftovers_view_indices[r];
                        res->items[idx].selected = page->leftovers_view_sel[r] && res->items[idx].can_recycle;
                    }
                }
            }
        }
    }

    /* Leftovers / Empty Folders Recycle confirmation dialog */
    if (page->leftovers_recycle_confirm_open) {
        char ssz[32];
        cleaner_format_bytes(sel_bytes, ssz, sizeof ssz);
        cui_dialog(ui, empty_mode ? "Move Empty Folders to Recycle Bin"
                                  : "Move Leftover AppData to Recycle Bin",
                   &page->leftovers_recycle_confirm_open, .width = 460) {
            cui_column(ui, .gap = 10) {
                char desc[256];
                if (empty_mode) {
                    snprintf(desc, sizeof desc,
                             "Move %zu selected empty folder tree%s to the Windows Recycle Bin? You can restore them later from the Recycle Bin.",
                             sel_count, sel_count == 1 ? "" : "s");
                } else {
                    snprintf(desc, sizeof desc,
                             "Move %zu selected AppData folder%s (%s) to the Windows Recycle Bin?",
                             sel_count, sel_count == 1 ? "" : "s", ssz);
                }
                cui_text(ui, desc, .size = 13);

                if (!empty_mode) {
                    cui_alert(ui, "Double-check portable apps",
                              .description = "Portable apps that do not register in Windows Uninstall keys may appear here. Recycled folders can always be restored from the Recycle Bin.",
                              .tone = CUI_TONE_INFO);
                }

                cui_dialog_footer(ui) {
                    if (cui_button(ui, "Cancel", .variant = CUI_BUTTON_GHOST)) {
                        page->leftovers_recycle_confirm_open = false;
                    }
                    if (cui_button(ui, "Move to Recycle Bin", .icon = CUI_ICON_TRASH_2,
                                   .variant = CUI_BUTTON_DANGER, .disabled = sel_count == 0)) {
                        uint64_t freed = 0;
                        size_t failed = 0;
                        char last_err[200] = { 0 };
                        size_t deleted = cleaner_leftovers_recycle_selected(res, &freed, &failed,
                                                                            last_err, sizeof last_err);
                        char fsz[32];
                        cleaner_format_bytes(freed, fsz, sizeof fsz);
                        if (deleted > 0) {
                            char msg[200];
                            if (empty_mode) {
                                snprintf(msg, sizeof msg,
                                         "Moved %zu empty folder%s to Recycle Bin%s.",
                                         deleted, deleted == 1 ? "" : "s",
                                         failed > 0 ? " (some failed)" : "");
                            } else {
                                snprintf(msg, sizeof msg,
                                         "Moved %zu leftover AppData folder%s (%s) to Recycle Bin%s.",
                                         deleted, deleted == 1 ? "" : "s", fsz,
                                         failed > 0 ? " (some failed)" : "");
                            }
                            winkit_history_record("Cleaner", "cleaner",
                                                  empty_mode ? "Recycle Empty Folders"
                                                             : "Recycle Leftover AppData",
                                                  msg,
                                                  "Restore deleted folders from Windows Recycle Bin.",
                                                  failed == 0);
                            if (chrome) {
                                app_chrome_notify(chrome, ui, msg,
                                                  failed > 0 ? CUI_TONE_WARNING : CUI_TONE_SUCCESS);
                            }
                            refresh_drives(page);
                        } else if (chrome) {
                            app_chrome_notify(chrome, ui,
                                              last_err[0] ? last_err : "Could not move selected folders to Recycle Bin.",
                                              CUI_TONE_DANGER);
                        }
                        page->leftovers_recycle_confirm_open = false;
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
        /* Top mode tabs + Analyze + Options */
        cui_row(ui, .width = CUI_FILL, .pad_x = pad_x, .pad_y = 8,
                .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
            static const char *const mode_tabs[CLEANER_TAB_COUNT] = {
                "Cleanup Targets", "Disk Analyzer", "Duplicates", "Leftovers"
            };
            static const char *const mode_icons[CLEANER_TAB_COUNT] = {
                CUI_ICON_SPARKLES, CUI_ICON_CHART_PIE, CUI_ICON_COPY, CUI_ICON_ARCHIVE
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
                }
            }
        }
        cui_separator(ui);

        if (page->active_tab == CLEANER_TAB_ANALYZER) {
            draw_analyzer_tab(page, ui, chrome, narrow, pad_x);
        } else if (page->active_tab == CLEANER_TAB_DUPES) {
            draw_dupes_tab(page, ui, chrome, narrow, pad_x);
        } else if (page->active_tab == CLEANER_TAB_LEFTOVERS) {
            draw_leftovers_tab(page, ui, chrome, narrow, pad_x);
        } else {
            draw_targets_tab(page, ui, chrome, narrow, pad_x);
        }

        /* Compact progress/cancel bar while analysis or cleanup is active */
        draw_activity_bar(page, ui, pad_x);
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

static void cmd_cleaner_find_dupes(cui_ctx *ui, void *user) {
    (void)ui;
    cleaner_page_state *page = user;
    if (!page) return;
    page->active_tab = CLEANER_TAB_DUPES;
}

static void cmd_cleaner_scan_leftovers(cui_ctx *ui, void *user) {
    (void)ui;
    cleaner_page_state *page = user;
    if (!page) return;
    page->active_tab = CLEANER_TAB_LEFTOVERS;
    if (!page->leftovers_appdata_loaded && !page->leftovers_status.scan_busy &&
        page->leftovers && !page->screenshot_mode) {
        page->leftover_mode = CLEANER_LEFTOVER_MODE_APPDATA;
        cleaner_leftovers_service_request_appdata_scan(page->leftovers);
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
        .title = "Cleaner: Find Duplicate Files",
        .icon = CUI_ICON_COPY,
        .group = "Cleaner",
        .on_trigger = cmd_cleaner_find_dupes,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Cleaner: Scan Leftover AppData & Empty Folders",
        .icon = CUI_ICON_ARCHIVE,
        .group = "Cleaner",
        .on_trigger = cmd_cleaner_scan_leftovers,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Cleaner: Select Safe Defaults",
        .icon = CUI_ICON_CHECK,
        .group = "Cleaner",
        .on_trigger = cmd_cleaner_safe_defaults,
        .user = page,
    });
}
