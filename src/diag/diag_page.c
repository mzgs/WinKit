#include "diag_page.h"
#include "winkit_common.h"
#include "winkit_history.h"
#include <cui/cui_app.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- Scratch, Lookup & Notification Helpers ---------------- */

static bool ensure_view_scratch(diag_page_state *page, size_t needed) {
    if (needed <= page->view_cap) return true;
    size_t next = page->view_cap ? page->view_cap * 2 : 64;
    while (next < needed) next *= 2;
    int *idx = realloc(page->view_indices, next * sizeof(int));
    if (!idx) return false;
    page->view_indices = idx;
    page->view_cap = next;
    return true;
}

static void notify_ui(app_chrome *chrome, cui_ctx *ui, const char *msg, cui_tone tone) {
    if (chrome && ui) {
        app_chrome_notify(chrome, ui, msg, tone);
    } else if (ui && msg) {
        cui_toast(ui, msg, .tone = tone);
    }
}

static void copy_with_toast(cui_ctx *ui, app_chrome *chrome, const char *text, const char *what) {
    if (!ui || !text || !text[0]) return;
    cui_clipboard_set(ui, text);
    char msg[128];
    snprintf(msg, sizeof msg, "Copied %s to clipboard.", what ? what : "details");
    notify_ui(chrome, ui, msg, CUI_TONE_SUCCESS);
}

static const diag_crash_item *find_crash_by_id(const diag_page_state *page, const char *id) {
    if (!page || !id || !id[0]) return NULL;
    for (size_t i = 0; i < page->crashes.count; ++i) {
        if (winkit_str_eq_ci(page->crashes.items[i].id, id)) return &page->crashes.items[i];
    }
    return NULL;
}

static const diag_event_item *find_event_by_id(const diag_page_state *page, const char *id) {
    if (!page || !id || !id[0]) return NULL;
    for (size_t i = 0; i < page->events.count; ++i) {
        if (winkit_str_eq_ci(page->events.items[i].id, id)) return &page->events.items[i];
    }
    return NULL;
}

static void open_inspect(diag_page_state *page, diag_inspect_kind kind, const char *id) {
    if (!page || !id || !id[0]) return;
    page->inspect_kind = kind;
    snprintf(page->inspect_id, sizeof page->inspect_id, "%s", id);
    page->event_raw_xml_open = false;
    page->inspector_open = true;
}

static void draw_search_input(diag_page_state *page, cui_ctx *ui, const char *id,
                              char *buf, size_t cap, const char *placeholder) {
    cui_search(ui, id, buf, cap, .placeholder = placeholder,
               .size = CUI_SIZE_SM, .width = CUI_FILL);
    if (page->focus_search_pending) {
        page->focus_search_pending = false;
        cui_set_focus(ui, cui_make_id(ui, id));
    }
}

static void draw_kv_row(cui_ctx *ui, const char *label, const char *value, bool mono) {
    cui_row(ui, .width = CUI_FILL, .gap = 10, .align = CUI_ALIGN_START) {
        cui_text(ui, label, .size = 11, .color = CUI_COLOR_TEXT_MUTED, .width = CUI_PX(116));
        cui_text(ui, (value && value[0]) ? value : "—",
                 .font = mono ? CUI_FONT_MONO : CUI_FONT_BODY,
                 .size = mono ? 11.0f : 12.0f,
                 .color = (value && value[0]) ? CUI_COLOR_FOREGROUND : CUI_COLOR_TEXT_MUTED,
                 .selectable = true,
                 .width = CUI_FILL);
    }
}

static cui_tone level_tone(diag_event_level level) {
    switch (level) {
    case DIAG_LEVEL_CRITICAL: return CUI_TONE_DANGER;
    case DIAG_LEVEL_ERROR:    return CUI_TONE_DANGER;
    case DIAG_LEVEL_WARNING:  return CUI_TONE_WARNING;
    default:                  return CUI_TONE_NEUTRAL;
    }
}

static cui_tone category_tone(diag_event_category cat) {
    switch (cat) {
    case DIAG_CAT_UNEXPECTED_SHUTDOWN: return CUI_TONE_DANGER;
    case DIAG_CAT_APP_CRASH:           return CUI_TONE_ROSE;
    case DIAG_CAT_DISK_NTFS:           return CUI_TONE_WARNING;
    case DIAG_CAT_HARDWARE_WHEA:       return CUI_TONE_DANGER;
    case DIAG_CAT_DRIVER_SERVICE:      return CUI_TONE_INFO;
    default:                           return CUI_TONE_NEUTRAL;
    }
}

static cui_tone crash_source_tone(diag_crash_source src) {
    switch (src) {
    case DIAG_CRASH_MINIDUMP:          return CUI_TONE_DANGER;
    case DIAG_CRASH_MEMORY_DMP:        return CUI_TONE_WARNING;
    case DIAG_CRASH_EVENTLOG_BUGCHECK: return CUI_TONE_INFO;
    default:                           return CUI_TONE_NEUTRAL;
    }
}

/* ---------------- Service Synchronization ---------------- */

static void recompute_summary(diag_page_state *page) {
    diag_compute_summary(&page->crashes, &page->events,
                         page->status.memory_dmp_exists,
                         page->status.memory_dmp_size,
                         &page->summary);
}

static void sync_service_state(diag_page_state *page, cui_ctx *ui, app_chrome *chrome,
                               bool start_if_needed) {
    if (!page || !page->service) return;

    if (start_if_needed && !page->initial_scan_started && !page->screenshot_mode) {
        page->initial_scan_started = true;
        diag_service_request_scan_all(page->service);
    }

    diag_service_get_status(page->service, &page->status);

    bool changed = false;
    if (page->status.crashes_gen != page->synced_crashes_gen) {
        page->synced_crashes_gen = page->status.crashes_gen;
        diag_service_copy_crashes(page->service, &page->crashes);
        changed = true;
    }
    if (page->status.events_gen != page->synced_events_gen) {
        page->synced_events_gen = page->status.events_gen;
        diag_service_copy_events(page->service, &page->events);
        changed = true;
    }
    if (changed) {
        recompute_summary(page);
    }

    diag_notice note;
    while (diag_service_pop_notice(page->service, &note)) {
        cui_tone tone = (note.level == DIAG_NOTICE_OK)   ? CUI_TONE_SUCCESS
                      : (note.level == DIAG_NOTICE_WARN) ? CUI_TONE_WARNING
                                                         : CUI_TONE_DANGER;
        notify_ui(chrome, ui, note.message, tone);
    }

    if (ui && diag_service_is_busy(page->service)) {
        cui_request_wakeup(ui, 0.08f);
    }
}

/* ---------------- Lifecycle & Public Hooks ---------------- */

void diag_page_init(diag_page_state *page, bool screenshot_mode, const char *settings_dir) {
    if (!page) return;
    memset(page, 0, sizeof *page);
    page->screenshot_mode = screenshot_mode;
    page->active_tab = DIAG_TAB_BSOD;

    page->crash_sort.column = 0;
    page->crash_sort.descending = true;
    page->event_sort.column = 0;
    page->event_sort.descending = true;

    diag_crash_list_init(&page->crashes);
    diag_event_list_init(&page->events);
    diag_compute_summary(NULL, NULL, false, 0, &page->summary);

    page->service = diag_service_create(settings_dir);
    if (page->service) {
        diag_service_get_status(page->service, &page->status);
    }
}

void diag_page_shutdown(diag_page_state *page) {
    if (!page) return;
    if (page->service) {
        diag_service_destroy(page->service);
        page->service = NULL;
    }
    diag_crash_list_free(&page->crashes);
    diag_event_list_free(&page->events);
    free(page->view_indices);
    memset(page, 0, sizeof *page);
}

void diag_page_tick_background(diag_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    sync_service_state(page, ui, chrome, false);
}

void diag_page_focus_search(diag_page_state *page) {
    if (page) page->focus_search_pending = true;
}

const char *diag_page_sidebar_badge(diag_page_state *page) {
    if (!page) return NULL;
    size_t alerts = page->summary.total_crashes + page->summary.critical_events;
    if (alerts == 0) return NULL;
    if (alerts > 99) {
        snprintf(page->badge_buf, sizeof page->badge_buf, "99+");
    } else {
        snprintf(page->badge_buf, sizeof page->badge_buf, "%zu", alerts);
    }
    return page->badge_buf;
}

static void export_report_dialog(diag_page_state *page, cui_ctx *ui, app_chrome *chrome,
                                 bool prefer_json) {
    if (!page || !ui) return;
    char path[4096] = { 0 };
    if (!cui_app_file_dialog(NULL, &(cui_file_dialog_opts){
            .kind = CUI_FILE_SAVE,
            .title = prefer_json ? "Export Diagnostic Report (JSON)"
                                 : "Export Diagnostic Report (Markdown / JSON)",
            .filter_name = prefer_json ? "JSON Report (*.json)"
                                       : "Diagnostic Report (*.md;*.json)",
            .filter = prefer_json ? "json;md" : "md;json",
            .default_name = prefer_json ? "winkit-diagnostics.json"
                                        : "winkit-diagnostics.md",
        }, path, sizeof path)) {
        return;
    }

    bool as_json = winkit_str_ends_with_ci(path, ".json") ||
                   (prefer_json && !winkit_str_ends_with_ci(path, ".md"));
    char *content = as_json
        ? diag_export_report_json(&page->summary, &page->crashes, &page->events)
        : diag_export_report_markdown(&page->summary, &page->crashes, &page->events);
    bool ok = content && diag_service_write_utf8_file(path, content);
    free(content);

    winkit_history_record("Diagnostics", "diagnostics",
                          as_json ? "Exported Diagnostics JSON Report"
                                  : "Exported Diagnostics Markdown Report",
                          path, "", ok);

    notify_ui(chrome, ui,
              ok ? "Diagnostic report exported."
                 : "Could not write diagnostic report file.",
              ok ? CUI_TONE_SUCCESS : CUI_TONE_DANGER);
}

void diag_page_trigger_export(diag_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    export_report_dialog(page, ui, chrome, false);
}

/* ---------------- Sorting Comparators ---------------- */

typedef struct {
    const diag_crash_list *crashes;
    const diag_event_list *events;
    int col;
    bool desc;
} diag_sort_ctx;

static diag_sort_ctx g_diag_sort;

static int cmp_crash_idx(const void *pa, const void *pb) {
    int ia = *(const int *)pa;
    int ib = *(const int *)pb;
    const diag_crash_item *a = &g_diag_sort.crashes->items[ia];
    const diag_crash_item *b = &g_diag_sort.crashes->items[ib];
    int cmp = 0;
    switch (g_diag_sort.col) {
    case 0:
        cmp = (a->timestamp < b->timestamp) ? -1 : (a->timestamp > b->timestamp ? 1 : 0);
        break;
    case 1:
        cmp = winkit_str_cmp_ci(a->bugcheck_name, b->bugcheck_name);
        if (cmp == 0) cmp = (a->bugcheck_code < b->bugcheck_code) ? -1 : (a->bugcheck_code > b->bugcheck_code ? 1 : 0);
        break;
    case 2:
        cmp = winkit_str_cmp_ci(a->probable_driver, b->probable_driver);
        break;
    case 3:
        cmp = (int)a->source - (int)b->source;
        break;
    default:
        cmp = (a->timestamp < b->timestamp) ? -1 : (a->timestamp > b->timestamp ? 1 : 0);
        break;
    }
    if (cmp == 0) cmp = (a->timestamp < b->timestamp) ? -1 : (a->timestamp > b->timestamp ? 1 : 0);
    if (cmp == 0) cmp = ia - ib;
    return g_diag_sort.desc ? -cmp : cmp;
}

static int cmp_event_idx(const void *pa, const void *pb) {
    int ia = *(const int *)pa;
    int ib = *(const int *)pb;
    const diag_event_item *a = &g_diag_sort.events->items[ia];
    const diag_event_item *b = &g_diag_sort.events->items[ib];
    int cmp = 0;
    switch (g_diag_sort.col) {
    case 0:
        cmp = (a->timestamp < b->timestamp) ? -1 : (a->timestamp > b->timestamp ? 1 : 0);
        break;
    case 1:
        cmp = (int)a->level - (int)b->level;
        break;
    case 2:
        cmp = (a->event_id < b->event_id) ? -1 : (a->event_id > b->event_id ? 1 : 0);
        break;
    case 3:
        cmp = winkit_str_cmp_ci(a->provider, b->provider);
        break;
    case 4:
        cmp = winkit_str_cmp_ci(a->summary, b->summary);
        break;
    default:
        cmp = (a->timestamp < b->timestamp) ? -1 : (a->timestamp > b->timestamp ? 1 : 0);
        break;
    }
    if (cmp == 0) cmp = (a->record_id < b->record_id) ? -1 : (a->record_id > b->record_id ? 1 : 0);
    if (cmp == 0) cmp = ia - ib;
    return g_diag_sort.desc ? -cmp : cmp;
}

/* ---------------- Summary Metric Strip ---------------- */

static bool draw_summary_card(cui_ctx *ui, const char *id, const char *icon,
                              cui_color icon_color, const char *label,
                              const char *value, cui_color value_color,
                              const char *detail, bool hoverable) {
    bool clicked = cui_card_begin(ui, &(cui_card_opts){
        .id = id,
        .width = CUI_FILL,
        .pad_x = 12,
        .pad_y = 10,
        .gap = 4,
        .hoverable = hoverable,
    });
    cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
        cui_icon(ui, icon, 14, icon_color);
        cui_text(ui, label, .size = 11.5f, .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
    }
    cui_text(ui, value, .font = CUI_FONT_MEDIUM, .size = 19.0f,
             .color = value_color, .tabular = true, .nowrap = true, .width = CUI_FILL);
    cui_text(ui, detail, .size = 11.0f, .color = CUI_COLOR_TEXT_MUTED,
             .nowrap = true, .width = CUI_FILL);
    cui_card_end(ui);
    return clicked;
}

static void draw_summary_strip(diag_page_state *page, cui_ctx *ui, bool narrow) {
    char v_dumps[32], d_dumps[64];
    snprintf(v_dumps, sizeof v_dumps, "%zu", page->summary.total_minidumps);
    if (page->summary.memory_dmp_exists) {
        char sz[24];
        winkit_format_bytes(page->summary.memory_dmp_size, WINKIT_BYTES_DEFAULT, sz, sizeof sz);
        snprintf(d_dumps, sizeof d_dumps, "+ MEMORY.DMP (%s)", sz);
    } else if (page->summary.total_crashes > page->summary.total_minidumps) {
        snprintf(d_dumps, sizeof d_dumps, "%zu total incl. Event 1001", page->summary.total_crashes);
    } else {
        snprintf(d_dumps, sizeof d_dumps, "C:\\Windows\\Minidump");
    }

    char v_last[32], d_last[96];
    if (page->summary.last_bsod_time > 0) {
        /* Show compact date + time */
        snprintf(v_last, sizeof v_last, "%.10s", page->summary.last_bsod_display);
        snprintf(d_last, sizeof d_last, "%s",
                 page->summary.last_bsod_name[0] ? page->summary.last_bsod_name
                                                 : page->summary.last_bsod_display);
    } else {
        snprintf(v_last, sizeof v_last, "None");
        snprintf(d_last, sizeof d_last, "No recent BSODs recorded");
    }

    char v_kp41[32], d_kp41[64];
    snprintf(v_kp41, sizeof v_kp41, "%zu", page->summary.kp41_count);
    snprintf(d_kp41, sizeof d_kp41, "%s",
             page->summary.kp41_count > 0 ? "Click to filter KP-41 events"
                                          : "No unexpected power losses");

    char v_app[32], d_app[64];
    snprintf(v_app, sizeof v_app, "%zu", page->summary.app_crash_count);
    snprintf(d_app, sizeof d_app, "%s",
             page->summary.app_crash_count > 0 ? "Click to inspect App Crashes"
                                               : "Event ID 1000 / 1002");

    cui_box(ui, .dir = CUI_GRID, .width = CUI_FILL,
            .columns = narrow ? 2 : 4, .min_column_width = 155.0f, .gap = 10) {
        draw_summary_card(ui, "diag-sum-dumps", CUI_ICON_BUG,
                          page->summary.total_minidumps > 0 ? CUI_COLOR_DANGER : CUI_COLOR_SUCCESS,
                          "Total Minidumps", v_dumps,
                          page->summary.total_minidumps > 0 ? CUI_COLOR_DANGER : CUI_COLOR_FOREGROUND,
                          d_dumps, false);

        draw_summary_card(ui, "diag-sum-last", CUI_ICON_CLOCK,
                          page->summary.last_bsod_time > 0 ? CUI_COLOR_WARNING : CUI_COLOR_SUCCESS,
                          "Last BSOD", v_last,
                          page->summary.last_bsod_time > 0 ? CUI_COLOR_FOREGROUND : CUI_COLOR_SUCCESS,
                          d_last, false);

        if (draw_summary_card(ui, "diag-sum-kp41", CUI_ICON_ZAP,
                              page->summary.kp41_count > 0 ? CUI_COLOR_DANGER : CUI_COLOR_TEXT_SECONDARY,
                              "Kernel-Power 41", v_kp41,
                              page->summary.kp41_count > 0 ? CUI_COLOR_DANGER : CUI_COLOR_FOREGROUND,
                              d_kp41, true)) {
            page->active_tab = DIAG_TAB_EVENTS;
            page->event_category_filter = DIAG_CAT_UNEXPECTED_SHUTDOWN;
        }

        if (draw_summary_card(ui, "diag-sum-app", CUI_ICON_CIRCLE_ALERT,
                              page->summary.app_crash_count > 0 ? CUI_COLOR_WARNING : CUI_COLOR_TEXT_SECONDARY,
                              "App Crashes", v_app,
                              page->summary.app_crash_count > 0 ? CUI_COLOR_WARNING : CUI_COLOR_FOREGROUND,
                              d_app, true)) {
            page->active_tab = DIAG_TAB_EVENTS;
            page->event_category_filter = DIAG_CAT_APP_CRASH;
        }
    }
}

/* ---------------- Tab 0: BSOD & Minidump Analyzer ---------------- */

static void draw_bsod_tab(diag_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    draw_summary_strip(page, ui, narrow);

    /* Notice if any minidump requires Administrator privileges to read */
    bool any_denied = false;
    for (size_t i = 0; i < page->crashes.count; ++i) {
        if (page->crashes.items[i].access_denied) {
            any_denied = true;
            break;
        }
    }
    if (any_denied && !page->status.is_admin) {
        cui_row(ui, .width = CUI_FILL, .pad_x = 12, .pad_y = 7, .gap = 10, .radius = 8,
                .bg = CUI_COLOR_SURFACE_MUTED, .border = 1,
                .border_color = CUI_COLOR_WARNING, .align = CUI_ALIGN_CENTER, .wrap = true) {
            cui_icon(ui, CUI_ICON_SHIELD, 15, CUI_COLOR_WARNING);
            cui_text(ui, "One or more minidump files require Administrator access to parse binary headers and driver stacks.",
                     .size = 12, .color = CUI_COLOR_TEXT_SECONDARY, .width = CUI_FILL);
            if (cui_button(ui, "Restart as Administrator", .icon = CUI_ICON_SHIELD,
                           .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                if (chrome) app_chrome_relaunch_as_admin(chrome, ui, "diagnostics");
            }
        }
    }

    /* Filter & action toolbar */
    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
        cui_box(ui, .width = CUI_FILL, .min_width = 160.0f) {
            draw_search_input(page, ui, "diag-crash-search",
                              page->crash_filter, sizeof page->crash_filter,
                              "Search BugCheck name, hex code (0x116), driver (.sys), or advice…");
        }
        static const char *const src_items[] = { "All", "Dump Files", "Event Log" };
        cui_segmented(ui, "diag-crash-src", src_items, 3,
                      &page->crash_source_filter, .size = CUI_SIZE_SM);

        if (cui_button(ui, narrow ? "Minidumps" : "Open Minidump Folder",
                       .icon = CUI_ICON_FOLDER_OPEN,
                       .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                       .tooltip = "Open C:\\Windows\\Minidump in File Explorer")) {
            diag_service_open_minidump_folder();
        }
    }

    if (page->status.crashes_busy && !page->status.crashes_loaded) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 10,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_spinner(ui, 24);
            cui_secondary(ui, "Scanning minidumps and Windows BugCheck history…");
        }
        return;
    }

    if (!ensure_view_scratch(page, page->crashes.count)) return;
    size_t view_count = 0;
    for (size_t i = 0; i < page->crashes.count; ++i) {
        const diag_crash_item *c = &page->crashes.items[i];
        if (page->crash_source_filter == 1 && c->source == DIAG_CRASH_EVENTLOG_BUGCHECK) continue;
        if (page->crash_source_filter == 2 && c->source != DIAG_CRASH_EVENTLOG_BUGCHECK) continue;
        if (page->crash_filter[0]) {
            if (!winkit_str_contains_ci(c->bugcheck_name, page->crash_filter) &&
                !winkit_str_contains_ci(c->bugcheck_hex, page->crash_filter) &&
                !winkit_str_contains_ci(c->bugcheck_category, page->crash_filter) &&
                !winkit_str_contains_ci(c->probable_driver, page->crash_filter) &&
                !winkit_str_contains_ci(c->modules_list, page->crash_filter) &&
                !winkit_str_contains_ci(c->dump_filename, page->crash_filter) &&
                !winkit_str_contains_ci(c->bugcheck_advice, page->crash_filter)) {
                continue;
            }
        }
        page->view_indices[view_count++] = (int)i;
    }

    if (view_count > 1) {
        g_diag_sort.crashes = &page->crashes;
        g_diag_sort.col = page->crash_sort.column;
        g_diag_sort.desc = page->crash_sort.descending;
        qsort(page->view_indices, view_count, sizeof(int), cmp_crash_idx);
    }

    if (view_count == 0) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            if (page->crashes.count == 0) {
                if (cui_empty_state(ui, "No BSODs or crash dumps detected",
                                    .icon = CUI_ICON_CIRCLE_CHECK,
                                    .description = "No .dmp files were found in C:\\Windows\\Minidump and no BugCheck (Event 1001) crashes are recorded in the System log.",
                                    .action = "Open Minidump Folder")) {
                    diag_service_open_minidump_folder();
                }
            } else {
                cui_empty_state(ui, "No matching crash records",
                                .icon = CUI_ICON_FILTER,
                                .description = "Clear the search query or switch the source filter back to All.");
            }
        }
        return;
    }

    static const cui_grid_column cols[] = {
        { "Time",            152, CUI_TEXT_LEFT, true,  false, 1 },
        { "BugCheck / Code", 268, CUI_TEXT_LEFT, true,  false, 0 },
        { "Probable Driver", 160, CUI_TEXT_LEFT, true,  false, 2 },
        { "Source",          136, CUI_TEXT_LEFT, true,  false, 3 },
        { "Actions",          84, CUI_TEXT_END,  false, true,  0 },
    };

    int first = 0, last = 0;
    if (cui_data_grid_begin(ui, "diag-crashes-grid", cols, 5, (int)view_count, &first, &last,
                            .height = CUI_FILL, .row_height = 48, .striped = true,
                            .sort = &page->crash_sort)) {
        for (int r = first; r < last; ++r) {
            const diag_crash_item *c = &page->crashes.items[page->view_indices[r]];
            bool clicked_row = cui_data_grid_row(ui, r);
            bool row_action = false;

            /* Col 0: Time */
            cui_data_grid_cell(ui);
            cui_column(ui, .width = CUI_FILL, .gap = 1) {
                cui_text(ui, c->time_display[0] ? c->time_display : "Unknown",
                         .font = CUI_FONT_MONO, .size = 11.5f, .tabular = true,
                         .nowrap = true, .width = CUI_FILL);
                if (c->os_build > 0) {
                    char build_buf[48];
                    snprintf(build_buf, sizeof build_buf, "Build %u · %s", c->os_build, c->arch);
                    cui_text(ui, build_buf, .size = 10.5f, .color = CUI_COLOR_TEXT_MUTED,
                             .nowrap = true, .width = CUI_FILL);
                }
            }

            /* Col 1: BugCheck Name + Hex */
            cui_data_grid_cell(ui);
            cui_icon(ui, c->access_denied ? CUI_ICON_SHIELD : CUI_ICON_BUG, 15,
                     c->access_denied ? CUI_COLOR_WARNING : CUI_COLOR_DANGER);
            cui_column(ui, .width = CUI_FILL, .gap = 2) {
                cui_text(ui, c->bugcheck_name, .font = CUI_FONT_MEDIUM, .size = 12,
                         .nowrap = true, .width = CUI_FILL);
                char sub[128];
                snprintf(sub, sizeof sub, "%s · %s", c->bugcheck_hex,
                         c->bugcheck_category[0] ? c->bugcheck_category : "Kernel");
                cui_text(ui, sub, .font = CUI_FONT_MONO, .size = 11,
                         .color = CUI_COLOR_TEXT_MUTED, .nowrap = true, .width = CUI_FILL);
            }

            /* Col 2: Probable Driver */
            cui_data_grid_cell(ui);
            if (c->probable_driver[0]) {
                cui_badge(ui, c->probable_driver, .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
            } else {
                cui_text(ui, "—", .size = 12, .color = CUI_COLOR_TEXT_MUTED);
            }

            /* Col 3: Source + Size */
            cui_data_grid_cell(ui);
            cui_column(ui, .width = CUI_FILL, .gap = 2) {
                cui_badge(ui, diag_crash_source_label(c->source),
                          .tone = crash_source_tone(c->source), .size = CUI_SIZE_SM);
                if (c->dump_size_bytes > 0) {
                    char sz[32];
                    winkit_format_bytes(c->dump_size_bytes, WINKIT_BYTES_DEFAULT, sz, sizeof sz);
                    cui_text(ui, sz, .size = 10.5f, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
                }
            }

            /* Col 4: Actions */
            cui_data_grid_cell(ui);
            cui_push_id(ui, c->id);
            if (cui_icon_button(ui, CUI_ICON_INFO, .size = CUI_SIZE_SM,
                                .tooltip = "Inspect crash details & advice")) {
                row_action = true;
                open_inspect(page, DIAG_INSPECT_CRASH, c->id);
            }
            if (cui_icon_button(ui, CUI_ICON_FOLDER_OPEN, .size = CUI_SIZE_SM,
                                .disabled = !c->dump_exists,
                                .tooltip = c->dump_exists ? "Reveal dump file in Explorer"
                                                          : "Dump file no longer on disk")) {
                row_action = true;
                diag_service_reveal_in_explorer(c->dump_path);
            }
            cui_pop_id(ui);

            if (clicked_row && !row_action) {
                open_inspect(page, DIAG_INSPECT_CRASH, c->id);
            }
        }
        cui_data_grid_end(ui);
    }
}

/* ---------------- Tab 1: Critical Event Log ---------------- */

static void draw_events_tab(diag_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    (void)chrome;

    /* Count per curated category so quick-filter chips show instant context */
    size_t cat_counts[DIAG_CAT_COUNT] = { 0 };
    cat_counts[DIAG_CAT_ALL] = page->events.count;
    for (size_t i = 0; i < page->events.count; ++i) {
        diag_event_category cat = page->events.items[i].category;
        if (cat > DIAG_CAT_ALL && cat < DIAG_CAT_COUNT) {
            cat_counts[cat]++;
        }
    }

    /* Curated Quick-Filter Chips */
    static const struct {
        diag_event_category cat;
        const char *label;
        const char *icon;
    } k_chips[] = {
        { DIAG_CAT_ALL,                 "All Errors & Critical",        CUI_ICON_ACTIVITY },
        { DIAG_CAT_UNEXPECTED_SHUTDOWN, "Unexpected Shutdowns (KP-41)", CUI_ICON_ZAP },
        { DIAG_CAT_APP_CRASH,           "App Crashes (1000 / 1002)",    CUI_ICON_CIRCLE_ALERT },
        { DIAG_CAT_DISK_NTFS,           "Disk & NTFS Errors",           CUI_ICON_DATABASE },
        { DIAG_CAT_HARDWARE_WHEA,       "Hardware / WHEA",              CUI_ICON_CPU },
        { DIAG_CAT_DRIVER_SERVICE,      "Driver & Service Failures",    CUI_ICON_SETTINGS },
    };

    cui_row(ui, .width = CUI_FILL, .gap = 6, .wrap = true, .align = CUI_ALIGN_CENTER) {
        for (size_t i = 0; i < sizeof k_chips / sizeof k_chips[0]; ++i) {
            char chip_label[64];
            if (page->status.events_loaded && (i == 0 || cat_counts[k_chips[i].cat] > 0)) {
                snprintf(chip_label, sizeof chip_label, "%s (%zu)",
                         k_chips[i].label, cat_counts[k_chips[i].cat]);
            } else {
                snprintf(chip_label, sizeof chip_label, "%s", k_chips[i].label);
            }
            bool selected = (page->event_category_filter == (int)k_chips[i].cat);
            cui_push_id_int(ui, (int)i);
            if (cui_chip(ui, chip_label, &selected, .icon = k_chips[i].icon)) {
                page->event_category_filter = selected ? (int)k_chips[i].cat : (int)DIAG_CAT_ALL;
            }
            cui_pop_id(ui);
        }
    }

    /* Search, Level & Channel Filter Bar */
    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
        cui_box(ui, .width = CUI_FILL, .min_width = 160.0f) {
            draw_search_input(page, ui, "diag-event-search",
                              page->event_filter, sizeof page->event_filter,
                              "Search provider, Event ID, faulting app, or summary…");
        }
        static const char *const lvl_items[] = { "All Levels", "Critical", "Error", "Warning" };
        cui_segmented(ui, "diag-event-level", lvl_items, 4,
                      &page->event_level_filter, .size = CUI_SIZE_SM);

        static const char *const ch_items[] = { "All Channels", "System", "Application" };
        cui_select(ui, "diag-event-channel", ch_items, 3,
                   &page->event_channel_filter, .width = CUI_PX(128));

        if (!narrow) {
            if (cui_icon_button(ui, CUI_ICON_EXTERNAL_LINK, .size = CUI_SIZE_SM,
                                .tooltip = "Open Windows Event Viewer (eventvwr.msc)")) {
                diag_service_open_event_viewer();
            }
        }
    }

    if (page->status.events_error[0]) {
        cui_alert(ui, "Event Log Query Error",
                  .description = page->status.events_error,
                  .tone = CUI_TONE_DANGER);
    }

    if (page->status.events_busy && !page->status.events_loaded) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 10,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_spinner(ui, 24);
            cui_secondary(ui, "Querying System & Application Event Logs via wevtapi…");
        }
        return;
    }

    if (!ensure_view_scratch(page, page->events.count)) return;
    size_t view_count = 0;
    for (size_t i = 0; i < page->events.count; ++i) {
        const diag_event_item *e = &page->events.items[i];
        if (page->event_category_filter != (int)DIAG_CAT_ALL &&
            (int)e->category != page->event_category_filter) {
            continue;
        }
        if (page->event_level_filter == 1 && e->level != DIAG_LEVEL_CRITICAL) continue;
        if (page->event_level_filter == 2 && e->level != DIAG_LEVEL_ERROR) continue;
        if (page->event_level_filter == 3 && e->level != DIAG_LEVEL_WARNING) continue;
        if (page->event_channel_filter == 1 && !winkit_str_eq_ci(e->channel, "System")) continue;
        if (page->event_channel_filter == 2 && !winkit_str_eq_ci(e->channel, "Application")) continue;

        if (page->event_filter[0]) {
            char id_str[16];
            snprintf(id_str, sizeof id_str, "%u", e->event_id);
            if (!winkit_str_contains_ci(e->provider, page->event_filter) &&
                !winkit_str_contains_ci(e->summary, page->event_filter) &&
                !winkit_str_contains_ci(id_str, page->event_filter) &&
                !winkit_str_contains_ci(e->channel, page->event_filter) &&
                !winkit_str_contains_ci(e->fault_app, page->event_filter) &&
                !winkit_str_contains_ci(e->fault_module, page->event_filter) &&
                !winkit_str_contains_ci(e->data_fields, page->event_filter)) {
                continue;
            }
        }
        page->view_indices[view_count++] = (int)i;
    }

    if (view_count > 1) {
        g_diag_sort.events = &page->events;
        g_diag_sort.col = page->event_sort.column;
        g_diag_sort.desc = page->event_sort.descending;
        qsort(page->view_indices, view_count, sizeof(int), cmp_event_idx);
    }

    if (view_count == 0) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            if (page->events.count == 0) {
                cui_empty_state(ui, "No Critical, Error, or Warning events found",
                                .icon = CUI_ICON_CIRCLE_CHECK,
                                .description = "System and Application event channels reported no recent error events.");
            } else {
                if (cui_empty_state(ui, "No matching events",
                                    .icon = CUI_ICON_FILTER,
                                    .description = "Adjust the category chip, level filter, or search query.",
                                    .action = "Reset Filters")) {
                    page->event_filter[0] = '\0';
                    page->event_category_filter = DIAG_CAT_ALL;
                    page->event_level_filter = 0;
                    page->event_channel_filter = 0;
                }
            }
        }
        return;
    }

    static const cui_grid_column cols[] = {
        { "Time",     148, CUI_TEXT_LEFT, true,  false, 2 },
        { "Level",     96, CUI_TEXT_LEFT, true,  false, 1 },
        { "Event ID",  92, CUI_TEXT_LEFT, true,  false, 3 },
        { "Provider", 192, CUI_TEXT_LEFT, true,  false, 0 },
        { "Summary",  280, CUI_TEXT_LEFT, true,  false, 0 },
        { "",          44, CUI_TEXT_END,  false, true,  0 },
    };

    int first = 0, last = 0;
    if (cui_data_grid_begin(ui, "diag-events-grid", cols, 6, (int)view_count, &first, &last,
                            .height = CUI_FILL, .row_height = 46, .striped = true,
                            .sort = &page->event_sort)) {
        for (int r = first; r < last; ++r) {
            const diag_event_item *e = &page->events.items[page->view_indices[r]];
            bool clicked_row = cui_data_grid_row(ui, r);
            bool row_action = false;

            /* Col 0: Time */
            cui_data_grid_cell(ui);
            cui_text(ui, e->time_display[0] ? e->time_display : "—",
                     .font = CUI_FONT_MONO, .size = 11.0f, .tabular = true,
                     .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true, .width = CUI_FILL);

            /* Col 1: Level */
            cui_data_grid_cell(ui);
            cui_badge(ui, diag_event_level_label(e->level),
                      .tone = level_tone(e->level),
                      .solid = (e->level == DIAG_LEVEL_CRITICAL),
                      .dot = (e->level != DIAG_LEVEL_CRITICAL),
                      .size = CUI_SIZE_SM);

            /* Col 2: Event ID + Channel */
            cui_data_grid_cell(ui);
            cui_column(ui, .width = CUI_FILL, .gap = 1) {
                char id_buf[24];
                snprintf(id_buf, sizeof id_buf, "%u", e->event_id);
                cui_text(ui, id_buf, .font = CUI_FONT_MONO, .size = 12.0f,
                         .tabular = true, .nowrap = true);
                cui_text(ui, e->channel[0] ? e->channel : "System",
                         .size = 10.5f, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
            }

            /* Col 3: Provider + Category */
            cui_data_grid_cell(ui);
            cui_column(ui, .width = CUI_FILL, .gap = 1) {
                cui_text(ui, e->provider[0] ? e->provider : "Unknown",
                         .font = CUI_FONT_MEDIUM, .size = 12.0f,
                         .nowrap = true, .width = CUI_FILL);
                cui_text(ui, diag_event_category_short_label(e->category),
                         .size = 10.5f, .color = CUI_COLOR_TEXT_MUTED,
                         .nowrap = true, .width = CUI_FILL);
            }

            /* Col 4: Summary */
            cui_data_grid_cell(ui);
            cui_text(ui, e->summary[0] ? e->summary : "—",
                     .size = 12.0f, .color = CUI_COLOR_FOREGROUND,
                     .nowrap = true, .width = CUI_FILL);

            /* Col 5: Inspect Action */
            cui_data_grid_cell(ui);
            cui_push_id(ui, e->id);
            if (cui_icon_button(ui, CUI_ICON_INFO, .size = CUI_SIZE_SM,
                                .tooltip = "Inspect event details & raw XML")) {
                row_action = true;
                open_inspect(page, DIAG_INSPECT_EVENT, e->id);
            }
            cui_pop_id(ui);

            if (clicked_row && !row_action) {
                open_inspect(page, DIAG_INSPECT_EVENT, e->id);
            }
        }
        cui_data_grid_end(ui);
    }
}

/* ---------------- Slide-Over Detail Inspector ---------------- */

static void draw_inspector_sheet(diag_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    if (!page->inspector_open) return;

    const char *sheet_title = (page->inspect_kind == DIAG_INSPECT_CRASH)
        ? "Crash Inspector"
        : "Event Detail Inspector";

    float width = narrow ? (cui_viewport_size(ui).x - 24.0f) : 480.0f;
    if (width < 320.0f) width = 320.0f;

    cui_sheet(ui, sheet_title, &page->inspector_open, .side = CUI_SIDE_RIGHT, .size = width) {
        cui_scroll(ui, .id = "diag-inspector-scroll", .width = CUI_FILL, .height = CUI_FILL) {
            cui_column(ui, .width = CUI_FILL, .gap = 12, .pad_bottom = 16) {
                if (page->inspect_kind == DIAG_INSPECT_CRASH) {
                    const diag_crash_item *c = find_crash_by_id(page, page->inspect_id);
                    if (!c) {
                        cui_secondary(ui, "This crash record is no longer present.");
                    } else {
                        cui_heading(ui, c->bugcheck_name, 4);
                        cui_row(ui, .gap = 6, .wrap = true) {
                            cui_badge(ui, c->bugcheck_hex, .tone = CUI_TONE_DANGER, .solid = true, .size = CUI_SIZE_SM);
                            if (c->bugcheck_category[0]) {
                                cui_badge(ui, c->bugcheck_category, .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
                            }
                            cui_badge(ui, diag_crash_source_label(c->source),
                                      .tone = crash_source_tone(c->source), .size = CUI_SIZE_SM);
                            if (c->arch[0] && strcmp(c->arch, "—") != 0) {
                                cui_badge(ui, c->arch, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                            }
                        }

                        if (c->access_denied) {
                            cui_alert(ui, "Administrator Privileges Needed",
                                      .description = "Windows restricts read access to minidump files. Restart WinKit as Administrator to inspect binary dump headers and driver stacks.",
                                      .tone = CUI_TONE_WARNING);
                            if (!page->status.is_admin) {
                                if (cui_button(ui, "Restart as Administrator", .icon = CUI_ICON_SHIELD,
                                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                                    if (chrome) app_chrome_relaunch_as_admin(chrome, ui, "diagnostics");
                                }
                            }
                        }

                        /* Probable Cause & Troubleshooting Advice Card */
                        if (c->bugcheck_summary[0] || c->bugcheck_advice[0]) {
                            cui_column(ui, .width = CUI_FILL, .bg = CUI_COLOR_SURFACE_MUTED,
                                       .radius = 10, .pad = 12, .gap = 6,
                                       .border = 1, .border_color = CUI_COLOR_BORDER_SUBTLE) {
                                cui_row(ui, .gap = 6, .align = CUI_ALIGN_CENTER) {
                                    cui_icon(ui, CUI_ICON_INFO, 14, CUI_COLOR_INFO);
                                    cui_text(ui, "Probable Cause & Troubleshooting Advice",
                                             .font = CUI_FONT_MEDIUM, .size = 12);
                                }
                                if (c->bugcheck_summary[0]) {
                                    cui_text(ui, c->bugcheck_summary, .size = 12,
                                             .color = CUI_COLOR_FOREGROUND, .selectable = true,
                                             .width = CUI_FILL);
                                }
                                if (c->bugcheck_advice[0]) {
                                    cui_text(ui, c->bugcheck_advice, .size = 11.5f,
                                             .color = CUI_COLOR_TEXT_SECONDARY, .selectable = true,
                                             .width = CUI_FILL);
                                }
                            }
                        }

                        cui_separator(ui);
                        char p1[24], p2[24], p3[24], p4[24], sz[32], os_buf[64];
                        snprintf(p1, sizeof p1, "0x%016llX", (unsigned long long)c->param1);
                        snprintf(p2, sizeof p2, "0x%016llX", (unsigned long long)c->param2);
                        snprintf(p3, sizeof p3, "0x%016llX", (unsigned long long)c->param3);
                        snprintf(p4, sizeof p4, "0x%016llX", (unsigned long long)c->param4);
                        winkit_format_bytes(c->dump_size_bytes, WINKIT_BYTES_DASH_ZERO, sz, sizeof sz);
                        if (c->os_build > 0) {
                            snprintf(os_buf, sizeof os_buf, "Build %u (%s, %u logical CPUs)",
                                     c->os_build, c->arch, c->num_processors);
                        } else {
                            os_buf[0] = '\0';
                        }

                        draw_kv_row(ui, "BugCheck Code", c->bugcheck_hex, true);
                        draw_kv_row(ui, "Timestamp", c->time_display, true);
                        draw_kv_row(ui, "Dump Format", diag_dump_format_label(c->dump_format), false);
                        draw_kv_row(ui, "Probable Driver", c->probable_driver, true);
                        if (c->modules_list[0]) {
                            draw_kv_row(ui, "Detected Modules", c->modules_list, true);
                        }
                        cui_separator(ui);
                        draw_kv_row(ui, "Parameter 1", p1, true);
                        draw_kv_row(ui, "Parameter 2", p2, true);
                        draw_kv_row(ui, "Parameter 3", p3, true);
                        draw_kv_row(ui, "Parameter 4", p4, true);
                        cui_separator(ui);
                        if (os_buf[0]) draw_kv_row(ui, "OS / Architecture", os_buf, false);
                        draw_kv_row(ui, "Dump Path", c->dump_path, true);
                        if (c->dump_size_bytes > 0) draw_kv_row(ui, "File Size", sz, true);
                        if (c->report_id[0]) draw_kv_row(ui, "WER Report ID", c->report_id, true);
                        if (c->raw_note[0]) draw_kv_row(ui, "Notes", c->raw_note, false);

                        cui_separator(ui);
                        cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true) {
                            if (c->dump_exists && c->dump_path[0]) {
                                if (cui_button(ui, "Reveal Dump in Explorer", .icon = CUI_ICON_FOLDER_OPEN,
                                               .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM)) {
                                    diag_service_reveal_in_explorer(c->dump_path);
                                }
                            }
                            if (cui_button(ui, "Open Minidump Folder", .icon = CUI_ICON_EXTERNAL_LINK,
                                           .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                                diag_service_open_minidump_folder();
                            }
                            if (cui_button(ui, "Copy Details", .icon = CUI_ICON_COPY,
                                           .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                                char *txt = diag_format_crash_clipboard(c);
                                if (txt) {
                                    copy_with_toast(ui, chrome, txt, "crash details");
                                    free(txt);
                                }
                            }
                        }
                    }
                } else if (page->inspect_kind == DIAG_INSPECT_EVENT) {
                    const diag_event_item *ev = find_event_by_id(page, page->inspect_id);
                    if (!ev) {
                        cui_secondary(ui, "This event record is no longer present.");
                    } else {
                        cui_heading(ui, ev->provider[0] ? ev->provider : "Windows Event", 4);
                        cui_row(ui, .gap = 6, .wrap = true) {
                            cui_badge(ui, diag_event_level_label(ev->level),
                                      .tone = level_tone(ev->level),
                                      .solid = (ev->level == DIAG_LEVEL_CRITICAL),
                                      .size = CUI_SIZE_SM);
                            char id_badge[32];
                            snprintf(id_badge, sizeof id_badge, "Event ID %u", ev->event_id);
                            cui_badge(ui, id_badge, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                            cui_badge(ui, ev->channel[0] ? ev->channel : "System",
                                      .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
                            cui_badge(ui, diag_event_category_short_label(ev->category),
                                      .tone = category_tone(ev->category), .size = CUI_SIZE_SM);
                        }

                        cui_column(ui, .width = CUI_FILL, .bg = CUI_COLOR_SURFACE_MUTED,
                                   .radius = 10, .pad = 12, .gap = 4,
                                   .border = 1, .border_color = CUI_COLOR_BORDER_SUBTLE) {
                            cui_text(ui, "Event Summary", .size = 11, .color = CUI_COLOR_TEXT_MUTED);
                            cui_text(ui, ev->summary[0] ? ev->summary : "—",
                                     .size = 12.5f, .color = CUI_COLOR_FOREGROUND,
                                     .selectable = true, .width = CUI_FILL);
                        }

                        /* If event references a known BugCheck, show quick advice inline */
                        if (ev->bugcheck_code != 0) {
                            const diag_bugcheck_desc *desc = diag_bugcheck_info(ev->bugcheck_code);
                            if (desc) {
                                char bc_title[128];
                                snprintf(bc_title, sizeof bc_title, "BugCheck 0x%08X — %s",
                                         desc->code, desc->name);
                                cui_alert(ui, bc_title,
                                          .description = desc->advice,
                                          .tone = CUI_TONE_WARNING);
                            }
                        }

                        cui_separator(ui);
                        char rec_buf[32], id_buf[24];
                        snprintf(rec_buf, sizeof rec_buf, "%llu", (unsigned long long)ev->record_id);
                        snprintf(id_buf, sizeof id_buf, "%u", ev->event_id);

                        draw_kv_row(ui, "Timestamp", ev->time_display, true);
                        draw_kv_row(ui, "Channel", ev->channel, false);
                        draw_kv_row(ui, "Event ID", id_buf, true);
                        draw_kv_row(ui, "Record ID", rec_buf, true);
                        draw_kv_row(ui, "Computer", ev->computer, true);

                        if (ev->fault_app[0]) draw_kv_row(ui, "Faulting App", ev->fault_app, true);
                        if (ev->fault_module[0]) draw_kv_row(ui, "Faulting Module", ev->fault_module, true);
                        if (ev->fault_exception[0]) draw_kv_row(ui, "Exception Code", ev->fault_exception, true);
                        if (ev->dump_file[0]) draw_kv_row(ui, "Dump File", ev->dump_file, true);
                        if (ev->report_id[0]) draw_kv_row(ui, "WER Report ID", ev->report_id, true);

                        if (ev->data_fields[0]) {
                            cui_separator(ui);
                            cui_text(ui, "Event Data Fields", .font = CUI_FONT_MEDIUM, .size = 12);
                            cui_column(ui, .width = CUI_FILL, .bg = CUI_COLOR_SURFACE_MUTED,
                                       .radius = 8, .pad = 10) {
                                cui_text(ui, ev->data_fields, .font = CUI_FONT_MONO, .size = 11.0f,
                                         .color = CUI_COLOR_TEXT_SECONDARY, .selectable = true,
                                         .width = CUI_FILL);
                            }
                        }

                        if (ev->raw_xml[0]) {
                            cui_separator(ui);
                            cui_accordion(ui, "Raw Event XML", &page->event_raw_xml_open) {
                                cui_code_block(ui, "diag-ev-raw-xml", ev->raw_xml,
                                               .lang = "html", .max_height = 240.0f,
                                               .size = 11.0f, .no_header = true);
                            }
                        }

                        cui_separator(ui);
                        cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true) {
                            if (cui_button(ui, "Copy Summary", .icon = CUI_ICON_COPY,
                                           .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM)) {
                                char *txt = diag_format_event_clipboard(ev);
                                if (txt) {
                                    copy_with_toast(ui, chrome, txt, "event summary");
                                    free(txt);
                                }
                            }
                            if (ev->raw_xml[0]) {
                                if (cui_button(ui, "Copy Raw XML", .icon = CUI_ICON_CODE,
                                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                                    copy_with_toast(ui, chrome, ev->raw_xml, "raw event XML");
                                }
                            }
                            if (cui_button(ui, "Event Viewer", .icon = CUI_ICON_EXTERNAL_LINK,
                                           .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                                diag_service_open_event_viewer();
                            }
                        }
                    }
                }
            }
        }
    }
}

/* ---------------- Main Page Draw ---------------- */

void diag_page_draw(diag_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    if (!page || !ui) return;
    sync_service_state(page, ui, chrome, true);

    float pad_x = narrow ? 14.0f : 22.0f;
    float vp_w = cui_viewport_size(ui).x;
    bool compact_bar = narrow || vp_w < 1020.0f;

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL) {
        /* Top tab bar + contextual actions */
        cui_row(ui, .width = CUI_FILL, .pad_x = pad_x, .pad_y = 8,
                .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
            char t_bsod[48], t_events[48];
            if (page->status.crashes_loaded) {
                snprintf(t_bsod, sizeof t_bsod, "BSOD & Minidumps (%zu)", page->crashes.count);
            } else {
                snprintf(t_bsod, sizeof t_bsod, "BSOD & Minidumps");
            }
            if (page->status.events_loaded) {
                snprintf(t_events, sizeof t_events, "Critical Event Log (%zu)", page->events.count);
            } else {
                snprintf(t_events, sizeof t_events, "Critical Event Log");
            }

            const char *tab_labels[DIAG_TAB_COUNT] = { t_bsod, t_events };
            static const char *const tab_icons[DIAG_TAB_COUNT] = {
                CUI_ICON_BUG, CUI_ICON_ACTIVITY
            };

            cui_tabs(ui, "diag-tabs", tab_labels, DIAG_TAB_COUNT, &page->active_tab,
                     .variant = CUI_TABS_PILL, .icons = tab_icons);

            cui_spacer(ui);

            cui_row(ui, .gap = 6, .align = CUI_ALIGN_CENTER) {
                bool active_busy = (page->active_tab == DIAG_TAB_BSOD)
                    ? page->status.crashes_busy
                    : page->status.events_busy;

                if (compact_bar) {
                    if (cui_icon_button(ui, CUI_ICON_REFRESH_CW, .size = CUI_SIZE_SM,
                                        .loading = active_busy,
                                        .tooltip = "Rescan minidumps and Windows Event Logs")) {
                        diag_service_request_scan_all(page->service);
                    }
                } else {
                    if (cui_button(ui, "Refresh", .icon = CUI_ICON_REFRESH_CW,
                                   .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                                   .loading = active_busy,
                                   .tooltip = "Rescan minidumps and Windows Event Logs")) {
                        diag_service_request_scan_all(page->service);
                    }
                }

                if (compact_bar) {
                    if (cui_icon_button(ui, CUI_ICON_DOWNLOAD, .size = CUI_SIZE_SM,
                                        .tooltip = "Export Diagnostic Report (Ctrl+S)")) {
                        export_report_dialog(page, ui, chrome, false);
                    }
                } else {
                    static const char *const exp_items[] = {
                        "Export Markdown Report (.md)",
                        "Export JSON Report (.json)",
                    };
                    static const char *const exp_icons[] = {
                        CUI_ICON_FILE_TEXT,
                        CUI_ICON_CODE,
                    };
                    int choice = cui_split_button(ui, "Export", exp_items, 2,
                                                  .variant = CUI_BUTTON_SECONDARY,
                                                  .size = CUI_SIZE_SM,
                                                  .icon = CUI_ICON_DOWNLOAD,
                                                  .item_icons = exp_icons);
                    if (choice == 0 || choice == 1) {
                        export_report_dialog(page, ui, chrome, false);
                    } else if (choice == 2) {
                        export_report_dialog(page, ui, chrome, true);
                    }
                }
            }
        }
        cui_separator(ui);

        /* Active tab body */
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .pad_x = pad_x, .pad_top = 12, .pad_bottom = 12, .gap = 10) {
            if (page->active_tab == DIAG_TAB_EVENTS) {
                draw_events_tab(page, ui, chrome, narrow);
            } else {
                page->active_tab = DIAG_TAB_BSOD;
                draw_bsod_tab(page, ui, chrome, narrow);
            }
        }
    }

    draw_inspector_sheet(page, ui, chrome, narrow);
}

/* ---------------- Command Palette Integration ---------------- */

static void cmd_refresh(cui_ctx *ui, void *user) {
    (void)ui;
    diag_page_state *page = user;
    if (page && page->service) diag_service_request_scan_all(page->service);
}

static void cmd_tab_bsod(cui_ctx *ui, void *user) {
    (void)ui;
    diag_page_state *page = user;
    if (page) page->active_tab = DIAG_TAB_BSOD;
}

static void cmd_tab_events(cui_ctx *ui, void *user) {
    (void)ui;
    diag_page_state *page = user;
    if (page) page->active_tab = DIAG_TAB_EVENTS;
}

static void cmd_filter_kp41(cui_ctx *ui, void *user) {
    (void)ui;
    diag_page_state *page = user;
    if (page) {
        page->active_tab = DIAG_TAB_EVENTS;
        page->event_category_filter = DIAG_CAT_UNEXPECTED_SHUTDOWN;
    }
}

static void cmd_filter_app_crashes(cui_ctx *ui, void *user) {
    (void)ui;
    diag_page_state *page = user;
    if (page) {
        page->active_tab = DIAG_TAB_EVENTS;
        page->event_category_filter = DIAG_CAT_APP_CRASH;
    }
}

static void cmd_open_minidump_folder(cui_ctx *ui, void *user) {
    (void)ui; (void)user;
    diag_service_open_minidump_folder();
}

static void cmd_open_event_viewer(cui_ctx *ui, void *user) {
    (void)ui; (void)user;
    diag_service_open_event_viewer();
}

static void cmd_export_md(cui_ctx *ui, void *user) {
    diag_page_state *page = user;
    if (page && ui) export_report_dialog(page, ui, NULL, false);
}

static void cmd_export_json(cui_ctx *ui, void *user) {
    diag_page_state *page = user;
    if (page && ui) export_report_dialog(page, ui, NULL, true);
}

void diag_page_provide_palette_commands(diag_page_state *page, app_palette_builder *builder) {
    if (!page || !builder) return;
    app_palette_add(builder, &(app_palette_command){
        .title = "Diagnostics: Refresh BSOD & Event Logs",
        .icon = CUI_ICON_REFRESH_CW,
        .group = "Diagnostics",
        .on_trigger = cmd_refresh,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Diagnostics: BSOD & Minidump Analyzer",
        .icon = CUI_ICON_BUG,
        .group = "Diagnostics",
        .on_trigger = cmd_tab_bsod,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Diagnostics: Critical Event Log",
        .icon = CUI_ICON_ACTIVITY,
        .group = "Diagnostics",
        .on_trigger = cmd_tab_events,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Diagnostics: Filter Unexpected Shutdowns (Kernel-Power 41)",
        .icon = CUI_ICON_ZAP,
        .group = "Diagnostics",
        .on_trigger = cmd_filter_kp41,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Diagnostics: Filter App Crashes (1000 / 1002)",
        .icon = CUI_ICON_CIRCLE_ALERT,
        .group = "Diagnostics",
        .on_trigger = cmd_filter_app_crashes,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Diagnostics: Open Minidump Folder",
        .icon = CUI_ICON_FOLDER_OPEN,
        .group = "Diagnostics",
        .on_trigger = cmd_open_minidump_folder,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Diagnostics: Open Windows Event Viewer",
        .icon = CUI_ICON_EXTERNAL_LINK,
        .group = "Diagnostics",
        .on_trigger = cmd_open_event_viewer,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Diagnostics: Export Markdown Report…",
        .icon = CUI_ICON_DOWNLOAD,
        .group = "Diagnostics",
        .on_trigger = cmd_export_md,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Diagnostics: Export JSON Report…",
        .icon = CUI_ICON_CODE,
        .group = "Diagnostics",
        .on_trigger = cmd_export_json,
        .user = page,
    });
}
