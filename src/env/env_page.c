#include "env_page.h"
#include "winkit_common.h"
#include <cui/cui_app.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- Internal Helpers ---------------- */

static void notify_user(app_chrome *chrome, cui_ctx *ui, const char *msg, cui_tone tone) {
    if (!msg || !msg[0]) return;
    if (chrome && ui) {
        app_chrome_notify(chrome, ui, msg, tone);
    } else if (ui) {
        cui_toast(ui, msg, .tone = tone);
    }
}

static void trigger_relaunch_admin(cui_ctx *ui, app_chrome *chrome) {
    if (chrome) {
        app_chrome_relaunch_as_admin(chrome, ui, "env");
    }
}

static bool ensure_view_scratch(env_page_state *page, size_t needed) {
    if (needed <= page->view_cap) return true;
    size_t next = page->view_cap ? page->view_cap * 2 : 64;
    while (next < needed) next *= 2;
    int *grown = realloc(page->view_indices, next * sizeof(int));
    if (!grown) return false;
    page->view_indices = grown;
    page->view_cap = next;
    return true;
}

static void refresh_path_dirty(env_page_state *page, env_scope scope) {
    if (!page) return;
    int s = (scope == ENV_SCOPE_SYSTEM) ? 1 : 0;
    page->path_dirty[s] = !env_path_list_equals(&page->staged_path[s], &page->committed_path[s]);
}

static void refresh_path_dlg_preview(env_page_state *page) {
    if (!page) return;
    env_path_entry tmp;
    memset(&tmp, 0, sizeof tmp);
    snprintf(tmp.raw, sizeof tmp.raw, "%s", page->path_dlg_raw);
    if (tmp.raw[0]) {
        env_service_probe_path_entry(&tmp);
        snprintf(page->path_dlg_expanded, sizeof page->path_dlg_expanded, "%s", tmp.expanded);
        page->path_dlg_exists = tmp.exists;
        page->path_dlg_checked = tmp.checked_exists;
    } else {
        page->path_dlg_expanded[0] = '\0';
        page->path_dlg_exists = false;
        page->path_dlg_checked = false;
    }
}

static void refresh_var_dlg_preview(env_page_state *page) {
    if (!page || !page->var_dlg_value || !page->var_dlg_expanded) return;
    env_service_expand_string(page->var_dlg_value, page->var_dlg_expanded, page->var_dlg_value_cap);
}

static void open_add_path_dialog(env_page_state *page, env_scope scope) {
    if (!page) return;
    page->path_dlg_editing = false;
    page->path_dlg_scope = scope;
    page->path_dlg_index = 0;
    page->path_dlg_raw[0] = '\0';
    page->path_dlg_expanded[0] = '\0';
    page->path_dlg_exists = false;
    page->path_dlg_checked = false;
    page->path_dlg_error[0] = '\0';
    page->path_dlg_open = true;
}

static void open_edit_path_dialog(env_page_state *page, env_scope scope, size_t idx) {
    if (!page) return;
    int s = (scope == ENV_SCOPE_SYSTEM) ? 1 : 0;
    if (idx >= page->staged_path[s].count) return;
    const env_path_entry *e = &page->staged_path[s].items[idx];
    page->path_dlg_editing = true;
    page->path_dlg_scope = scope;
    page->path_dlg_index = idx;
    snprintf(page->path_dlg_raw, sizeof page->path_dlg_raw, "%s", e->raw);
    page->path_dlg_error[0] = '\0';
    refresh_path_dlg_preview(page);
    page->path_dlg_open = true;
}

static void open_add_var_dialog(env_page_state *page, env_scope scope) {
    if (!page) return;
    page->var_dlg_editing = false;
    page->var_dlg_scope = scope;
    page->var_dlg_orig_name[0] = '\0';
    page->var_dlg_name[0] = '\0';
    page->var_dlg_type = (int)ENV_TYPE_SZ;
    if (page->var_dlg_value) page->var_dlg_value[0] = '\0';
    if (page->var_dlg_expanded) page->var_dlg_expanded[0] = '\0';
    page->var_dlg_is_critical = false;
    page->var_dlg_critical_ack = false;
    page->var_dlg_error[0] = '\0';
    page->var_dlg_open = true;
}

static void open_edit_var_dialog(env_page_state *page, const env_var_item *item) {
    if (!page || !item) return;
    page->var_dlg_editing = true;
    page->var_dlg_scope = item->scope;
    snprintf(page->var_dlg_orig_name, sizeof page->var_dlg_orig_name, "%s", item->name);
    snprintf(page->var_dlg_name, sizeof page->var_dlg_name, "%s", item->name);
    page->var_dlg_type = (int)item->type;
    if (page->var_dlg_value) {
        snprintf(page->var_dlg_value, page->var_dlg_value_cap, "%s",
                 item->raw_value ? item->raw_value : "");
    }
    refresh_var_dlg_preview(page);
    page->var_dlg_is_critical = item->is_critical;
    page->var_dlg_critical_ack = false;
    page->var_dlg_error[0] = '\0';
    page->var_dlg_open = true;
}

static void open_delete_critical_dialog(env_page_state *page, env_scope scope, const char *name) {
    if (!page || !name || !name[0]) return;
    page->del_critical_scope = scope;
    snprintf(page->del_critical_name, sizeof page->del_critical_name, "%s", name);
    page->del_critical_ack = false;
    page->del_critical_open = true;
}

static void trigger_browse_add_folder(env_page_state *page, cui_ctx *ui, app_chrome *chrome,
                                      env_scope scope) {
    if (!page || !ui) return;
    if (scope == ENV_SCOPE_SYSTEM && !page->status.is_admin) {
        notify_user(chrome, ui, "Restart as Administrator to edit System PATH.", CUI_TONE_WARNING);
        return;
    }
    char chosen[ENV_PATH_ENTRY_MAX] = { 0 };
    if (!cui_app_file_dialog(NULL, &(cui_file_dialog_opts){
            .kind = CUI_FILE_FOLDER,
            .title = (scope == ENV_SCOPE_SYSTEM) ? "Select Folder for System PATH"
                                                 : "Select Folder for User PATH",
        }, chosen, sizeof chosen)) {
        return;
    }
    if (!chosen[0]) return;

    int s = (scope == ENV_SCOPE_SYSTEM) ? 1 : 0;
    if (env_path_list_add(&page->staged_path[s], chosen)) {
        size_t idx = page->staged_path[s].count - 1;
        env_service_probe_path_entry(&page->staged_path[s].items[idx]);
        env_path_list_mark_duplicates(&page->staged_path[s]);
        refresh_path_dirty(page, scope);
        notify_user(chrome, ui, "Folder staged. Click Apply / Save PATH to commit.", CUI_TONE_INFO);
    }
}

static void trigger_import_json(env_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    if (!page || !ui) return;
    char path[4096] = { 0 };
    if (!cui_app_file_dialog(NULL, &(cui_file_dialog_opts){
            .kind = CUI_FILE_OPEN,
            .title = "Import Environment Variables Snapshot",
            .filter_name = "JSON",
            .filter = "json",
        }, path, sizeof path)) {
        return;
    }

    char *content = env_service_read_utf8_file(path);
    if (!content) {
        notify_user(chrome, ui, "Could not read selected JSON file.", CUI_TONE_DANGER);
        return;
    }

    char err[256] = { 0 };
    bool ok = env_parse_snapshot_json(content, &page->import_snap, err, sizeof err);
    free(content);
    if (!ok) {
        notify_user(chrome, ui, err[0] ? err : "Invalid environment snapshot JSON.", CUI_TONE_DANGER);
        return;
    }

    snprintf(page->import_file_path, sizeof page->import_file_path, "%s", path);
    page->import_include_user = page->import_snap.user_vars.count > 0;
    page->import_include_system = page->status.is_admin && page->import_snap.system_vars.count > 0;
    page->import_diff_dirty = true;
    page->import_error[0] = '\0';
    page->import_dlg_open = true;
}

static void draw_search_input(env_page_state *page, cui_ctx *ui, const char *id,
                              char *buf, size_t cap, const char *placeholder) {
    cui_search(ui, id, buf, cap, .placeholder = placeholder,
               .size = CUI_SIZE_SM, .width = CUI_FILL);
    if (page->focus_search_pending) {
        page->focus_search_pending = false;
        cui_set_focus(ui, cui_make_id(ui, id));
    }
}

static void draw_admin_notice(const env_page_state *page, cui_ctx *ui, app_chrome *chrome,
                              const char *reason) {
    if (page->status.is_admin) return;
    cui_row(ui, .width = CUI_FILL, .pad_x = 12, .pad_y = 7, .gap = 10, .radius = 8,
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

static void sync_service_state(env_page_state *page, cui_ctx *ui, app_chrome *chrome,
                               bool start_if_needed) {
    if (!page || !page->service) return;

    if (start_if_needed && !page->initial_scan_started && !page->screenshot_mode) {
        page->initial_scan_started = true;
        env_service_request_scan(page->service);
    }

    env_service_get_status(page->service, &page->status);

    if (page->status.generation != page->synced_gen) {
        page->synced_gen = page->status.generation;
        env_service_copy_snapshot(page->service,
                                  &page->user_vars,
                                  &page->system_vars,
                                  &page->committed_path[0],
                                  &page->committed_path[1]);
        for (int s = 0; s < 2; ++s) {
            bool just_saved = page->status.path_saved_gen[s] != page->synced_path_saved_gen[s];
            page->synced_path_saved_gen[s] = page->status.path_saved_gen[s];
            if (!page->path_dirty[s] || just_saved) {
                env_path_list_copy(&page->committed_path[s], &page->staged_path[s]);
                page->path_dirty[s] = false;
            } else {
                refresh_path_dirty(page, s == 1 ? ENV_SCOPE_SYSTEM : ENV_SCOPE_USER);
            }
        }
        if (page->import_dlg_open) {
            page->import_diff_dirty = true;
        }
    }

    env_event ev;
    while (env_service_pop_event(page->service, &ev)) {
        cui_tone tone = (ev.level == ENV_EVENT_OK)   ? CUI_TONE_SUCCESS
                      : (ev.level == ENV_EVENT_WARN) ? CUI_TONE_WARNING
                                                     : CUI_TONE_DANGER;
        notify_user(chrome, ui, ev.message, tone);
    }

    if (ui && env_service_is_busy(page->service)) {
        cui_request_wakeup(ui, 0.08f);
    }
}

/* ---------------- Lifecycle ---------------- */

void env_page_init(env_page_state *page, bool screenshot_mode, const char *settings_dir) {
    if (!page) return;
    memset(page, 0, sizeof *page);
    page->screenshot_mode = screenshot_mode;
    page->active_tab = ENV_TAB_PATH;
    page->path_scope = ENV_SCOPE_USER;

    page->user_sort.column = 0;
    page->user_sort.descending = false;
    page->system_sort.column = 0;
    page->system_sort.descending = false;

    env_var_list_init(&page->user_vars);
    env_var_list_init(&page->system_vars);
    env_path_list_init(&page->committed_path[0]);
    env_path_list_init(&page->committed_path[1]);
    env_path_list_init(&page->staged_path[0]);
    env_path_list_init(&page->staged_path[1]);
    env_snapshot_init(&page->import_snap);
    env_import_diff_init(&page->import_diff);

    page->var_dlg_value_cap = ENV_PATH_HARD_LIMIT + 1;
    page->var_dlg_value = calloc(1, page->var_dlg_value_cap);
    page->var_dlg_expanded = calloc(1, page->var_dlg_value_cap);

    page->service = env_service_create(settings_dir);
    if (page->service) {
        env_service_get_status(page->service, &page->status);
    }
}

void env_page_shutdown(env_page_state *page) {
    if (!page) return;
    if (page->service) {
        env_service_destroy(page->service);
        page->service = NULL;
    }
    env_var_list_free(&page->user_vars);
    env_var_list_free(&page->system_vars);
    env_path_list_free(&page->committed_path[0]);
    env_path_list_free(&page->committed_path[1]);
    env_path_list_free(&page->staged_path[0]);
    env_path_list_free(&page->staged_path[1]);
    env_snapshot_free(&page->import_snap);
    env_import_diff_free(&page->import_diff);
    free(page->var_dlg_value);
    free(page->var_dlg_expanded);
    free(page->view_indices);
    memset(page, 0, sizeof *page);
}

void env_page_tick_background(env_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    sync_service_state(page, ui, chrome, false);
}

void env_page_focus_search(env_page_state *page) {
    if (page) page->focus_search_pending = true;
}

const char *env_page_sidebar_badge(env_page_state *page) {
    if (!page) return NULL;
    env_path_health hu, hs;
    env_path_compute_health(&page->staged_path[0], &hu);
    env_path_compute_health(&page->staged_path[1], &hs);
    size_t issues = hu.missing_count + hu.duplicate_count +
                    hs.missing_count + hs.duplicate_count;
    if (issues > 0) {
        snprintf(page->badge_buf, sizeof page->badge_buf, "%zu", issues);
        return page->badge_buf;
    }
    return NULL;
}

void env_page_trigger_export(env_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    if (!page || !ui) return;
    char path[4096] = { 0 };
    if (!cui_app_file_dialog(NULL, &(cui_file_dialog_opts){
            .kind = CUI_FILE_SAVE,
            .title = "Export Environment Variables Snapshot",
            .filter_name = "JSON",
            .filter = "json",
            .default_name = "winkit-environment.json",
        }, path, sizeof path)) {
        return;
    }

    char *json = env_export_snapshot_json(&page->user_vars, &page->system_vars);
    bool ok = json && env_service_write_utf8_file(path, json);
    free(json);
    notify_user(chrome, ui,
                ok ? "Exported Environment Variables snapshot."
                   : "Could not write Environment Variables snapshot.",
                ok ? CUI_TONE_SUCCESS : CUI_TONE_DANGER);
}

/* ---------------- Sorting Comparators (Variables Tabs) ---------------- */

typedef struct {
    const env_var_list *vars;
    int col;
    bool desc;
} env_sort_ctx;

static env_sort_ctx g_env_sort;

static int cmp_var_idx(const void *pa, const void *pb) {
    int ia = *(const int *)pa;
    int ib = *(const int *)pb;
    const env_var_item *a = &g_env_sort.vars->items[ia];
    const env_var_item *b = &g_env_sort.vars->items[ib];
    int cmp = 0;
    switch (g_env_sort.col) {
    case 0:
        cmp = winkit_str_cmp_ci(a->name, b->name);
        break;
    case 1:
        cmp = (int)a->type - (int)b->type;
        break;
    case 2:
        cmp = winkit_str_cmp_ci(a->raw_value, b->raw_value);
        break;
    case 3:
        cmp = winkit_str_cmp_ci(a->expanded_value, b->expanded_value);
        break;
    default:
        cmp = winkit_str_cmp_ci(a->name, b->name);
        break;
    }
    if (cmp == 0) cmp = winkit_str_cmp_ci(a->name, b->name);
    if (cmp == 0) cmp = ia - ib;
    return g_env_sort.desc ? -cmp : cmp;
}

/* ---------------- Tab 0: PATH Manager ---------------- */

typedef enum {
    PATH_ROW_ACT_NONE = 0,
    PATH_ROW_ACT_TOP,
    PATH_ROW_ACT_UP,
    PATH_ROW_ACT_DOWN,
    PATH_ROW_ACT_EDIT,
    PATH_ROW_ACT_EXPLORE,
    PATH_ROW_ACT_REMOVE,
} path_row_act_kind;

static void draw_path_tab(env_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    (void)narrow;
    env_scope scope = (page->path_scope == 1) ? ENV_SCOPE_SYSTEM : ENV_SCOPE_USER;
    int s = (scope == ENV_SCOPE_SYSTEM) ? 1 : 0;
    env_path_list *list = &page->staged_path[s];
    bool read_only = (scope == ENV_SCOPE_SYSTEM && !page->status.is_admin);

    env_path_health health;
    env_path_compute_health(list, &health);

    /* Scope toggle + staged pending indicator */
    cui_row(ui, .width = CUI_FILL, .gap = 10, .align = CUI_ALIGN_CENTER, .wrap = true) {
        char u_lbl[40], s_lbl[40];
        snprintf(u_lbl, sizeof u_lbl, "User PATH (%zu)%s",
                 page->staged_path[0].count, page->path_dirty[0] ? " •" : "");
        snprintf(s_lbl, sizeof s_lbl, "System PATH (%zu)%s",
                 page->staged_path[1].count, page->path_dirty[1] ? " •" : "");
        const char *scope_items[2] = { u_lbl, s_lbl };
        static const char *const scope_icons[2] = { CUI_ICON_USER, CUI_ICON_SERVER };
        cui_segmented(ui, "env-path-scope", scope_items, 2, &page->path_scope,
                      .size = CUI_SIZE_SM, .icons = scope_icons);

        cui_spacer(ui);

        if (page->path_dirty[s]) {
            cui_badge(ui, "Unsaved Changes", .tone = CUI_TONE_WARNING, .dot = true, .size = CUI_SIZE_SM);
            if (cui_button(ui, "Discard", .icon = CUI_ICON_UNDO_2,
                           .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                           .tooltip = "Revert staged PATH edits back to registry state")) {
                env_path_list_copy(&page->committed_path[s], &page->staged_path[s]);
                page->path_dirty[s] = false;
                notify_user(chrome, ui, "Discarded pending PATH changes.", CUI_TONE_NEUTRAL);
            }
            if (cui_button(ui, "Apply / Save PATH", .icon = CUI_ICON_SAVE,
                           .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM,
                           .disabled = read_only || health.over_hard_limit || page->status.action_busy,
                           .loading = page->status.action_busy,
                           .tooltip = health.over_hard_limit
                                          ? "PATH exceeds Windows 32,767-character hard limit"
                                          : "Commit ordered PATH to registry and broadcast WM_SETTINGCHANGE")) {
                if (page->service && !env_service_save_path(page->service, scope, list)) {
                    notify_user(chrome, ui, "Could not queue PATH save.", CUI_TONE_DANGER);
                }
            }
        }
    }

    if (read_only) {
        draw_admin_notice(page, ui, chrome,
                          "System PATH (HKLM) is read-only without Administrator privileges.");
    }

    /* Visual Health Summary Bar */
    cui_row(ui, .width = CUI_FILL, .pad_x = 12, .pad_y = 8, .gap = 10, .radius = 8,
            .bg = CUI_COLOR_SURFACE_MUTED, .border = 1,
            .border_color = CUI_COLOR_BORDER_SUBTLE, .align = CUI_ALIGN_CENTER, .wrap = true) {
        char buf[80];
        snprintf(buf, sizeof buf, "%zu Entries", health.total);
        cui_badge(ui, buf, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);

        snprintf(buf, sizeof buf, "%zu Missing", health.missing_count);
        cui_badge(ui, buf,
                  .tone = health.missing_count > 0 ? CUI_TONE_WARNING : CUI_TONE_SUCCESS,
                  .dot = true, .size = CUI_SIZE_SM);

        snprintf(buf, sizeof buf, "%zu Duplicate%s", health.duplicate_count,
                  health.duplicate_count == 1 ? "" : "s");
        cui_badge(ui, buf,
                  .tone = health.duplicate_count > 0 ? CUI_TONE_WARNING : CUI_TONE_SUCCESS,
                  .dot = true, .size = CUI_SIZE_SM);

        cui_badge(ui, env_reg_type_label(env_path_recommended_reg_type(list)),
                  .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);

        cui_spacer(ui);

        /* Character length meter vs 2047 legacy / 32767 hard limits */
        cui_row(ui, .gap = 8, .align = CUI_ALIGN_CENTER) {
            float limit = health.over_legacy_limit ? (float)ENV_PATH_HARD_LIMIT
                                                   : (float)ENV_PATH_LEGACY_LIMIT;
            float frac = (limit > 0.0f) ? ((float)health.char_length / limit) : 0.0f;
            if (frac > 1.0f) frac = 1.0f;
            cui_tone meter_tone = health.over_hard_limit   ? CUI_TONE_DANGER
                                : (health.over_legacy_limit || health.char_length > 1600)
                                    ? CUI_TONE_WARNING
                                    : CUI_TONE_SUCCESS;
            if (health.over_hard_limit) {
                snprintf(buf, sizeof buf, "%zu / %d chars (EXCEEDS LIMIT)",
                         health.char_length, ENV_PATH_HARD_LIMIT);
            } else if (health.over_legacy_limit) {
                snprintf(buf, sizeof buf, "%zu / %d chars (>2047 legacy)",
                         health.char_length, ENV_PATH_HARD_LIMIT);
            } else {
                snprintf(buf, sizeof buf, "%zu / %d chars",
                         health.char_length, ENV_PATH_LEGACY_LIMIT);
            }
            cui_text(ui, buf, .font = CUI_FONT_MONO, .size = 11,
                     .color = health.over_hard_limit ? CUI_COLOR_DANGER
                            : health.over_legacy_limit ? CUI_COLOR_WARNING
                                                       : CUI_COLOR_TEXT_SECONDARY,
                     .nowrap = true);
            cui_progress(ui, frac, .tone = meter_tone, .width = CUI_PX(96), .height = 6);
            cui_tooltip(ui, "Windows legacy tools (setx) cap PATH at 2,047 characters; "
                            "Windows Registry / CreateProcess hard limit is 32,767 characters.");
        }
    }

    /* Search, Issue Filter & Bulk Actions Toolbar */
    cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
        cui_box(ui, .width = CUI_GROW(1), .min_width = 180) {
            draw_search_input(page, ui, "env-path-search", page->path_filter,
                              sizeof page->path_filter, "Filter PATH entries…");
        }

        static const char *const issue_opts[] = { "All", "Issues", "Missing", "Duplicates" };
        cui_segmented(ui, "env-path-issue-filter", issue_opts, 4,
                      &page->path_issue_filter, .size = CUI_SIZE_SM);

        if (cui_button(ui, "Browse Folder", .icon = CUI_ICON_FOLDER_OPEN,
                       .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                       .disabled = read_only,
                       .tooltip = "Pick a folder to append to PATH")) {
            trigger_browse_add_folder(page, ui, chrome, scope);
        }

        if (cui_button(ui, "Add Path…", .icon = CUI_ICON_PLUS,
                       .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                       .disabled = read_only,
                       .tooltip = "Type or paste a folder path (supports %VAR% references)")) {
            open_add_path_dialog(page, scope);
        }

        if (cui_button(ui, "Remove Duplicates", .icon = CUI_ICON_FILTER,
                       .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                       .disabled = read_only || health.duplicate_count == 0,
                       .tooltip = "Remove duplicate PATH entries while keeping first occurrence")) {
            size_t removed = env_path_list_deduplicate(list);
            refresh_path_dirty(page, scope);
            if (removed > 0) {
                char msg[128];
                snprintf(msg, sizeof msg, "Removed %zu duplicate PATH entr%s (unsaved).",
                         removed, removed == 1 ? "y" : "ies");
                notify_user(chrome, ui, msg, CUI_TONE_INFO);
            }
        }

        if (cui_button(ui, "Remove Missing", .icon = CUI_ICON_TRASH_2,
                       .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                       .disabled = read_only || health.missing_count == 0,
                       .tooltip = "Remove PATH entries whose directory does not exist on disk")) {
            size_t removed = env_path_list_remove_missing(list);
            refresh_path_dirty(page, scope);
            if (removed > 0) {
                char msg[128];
                snprintf(msg, sizeof msg, "Removed %zu missing PATH entr%s (unsaved).",
                         removed, removed == 1 ? "y" : "ies");
                notify_user(chrome, ui, msg, CUI_TONE_INFO);
            }
        }
    }

    if (page->status.scan_busy && !page->status.loaded) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 10,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_spinner(ui, 24);
            cui_secondary(ui, "Reading Windows environment variables…");
        }
        return;
    }

    if (!ensure_view_scratch(page, list->count)) return;
    size_t view_count = 0;
    for (size_t i = 0; i < list->count; ++i) {
        const env_path_entry *e = &list->items[i];
        bool is_missing = e->checked_exists && !e->exists;
        if (page->path_issue_filter == 1 && !is_missing && !e->is_duplicate) continue;
        if (page->path_issue_filter == 2 && !is_missing) continue;
        if (page->path_issue_filter == 3 && !e->is_duplicate) continue;
        if (page->path_filter[0] &&
            !winkit_str_contains_ci(e->raw, page->path_filter) &&
            !winkit_str_contains_ci(e->expanded, page->path_filter)) {
            continue;
        }
        page->view_indices[view_count++] = (int)i;
    }

    if (view_count == 0) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            if (list->count == 0) {
                if (cui_empty_state(ui, "PATH is empty",
                                    .icon = CUI_ICON_LIST,
                                    .description = "Add folders so executables can be launched from any command prompt.",
                                    .action = read_only ? NULL : "Add Folder")) {
                    trigger_browse_add_folder(page, ui, chrome, scope);
                }
            } else {
                cui_empty_state(ui, "No matching PATH entries",
                                .icon = CUI_ICON_FILTER,
                                .description = "Clear the search query or issue filter to see all entries.");
            }
        }
        return;
    }

    static const cui_grid_column cols[] = {
        { "#",       48,  CUI_TEXT_RIGHT, false, true,  2 },
        { "Path",    360, CUI_TEXT_LEFT,  false, false, 0 },
        { "Status",  152, CUI_TEXT_LEFT,  false, false, 1 },
        { "Actions", 244, CUI_TEXT_END,   false, true,  0 },
    };

    path_row_act_kind pending_act = PATH_ROW_ACT_NONE;
    size_t pending_idx = 0;

    int first = 0, last = 0;
    if (cui_data_grid_begin(ui, "env-path-grid", cols, 4, (int)view_count, &first, &last,
                            .height = CUI_FILL, .row_height = 48, .striped = true)) {
        for (int r = first; r < last; ++r) {
            int orig = page->view_indices[r];
            size_t idx = (size_t)orig;
            const env_path_entry *e = &list->items[idx];
            bool is_missing = e->checked_exists && !e->exists;
            bool clicked_row = cui_data_grid_row(ui, r);
            bool clicked_action = false;

            /* Col 0: # */
            cui_data_grid_cell(ui);
            char num_buf[16];
            snprintf(num_buf, sizeof num_buf, "%zu", idx + 1);
            cui_text(ui, num_buf, .font = CUI_FONT_MONO, .size = 11,
                     .color = CUI_COLOR_TEXT_MUTED, .tabular = true);

            /* Col 1: Raw + Expanded preview */
            cui_data_grid_cell(ui);
            cui_icon(ui,
                     is_missing ? CUI_ICON_TRIANGLE_ALERT : CUI_ICON_FOLDER,
                     15,
                     is_missing ? CUI_COLOR_WARNING : CUI_COLOR_TEXT_SECONDARY);
            cui_column(ui, .width = CUI_FILL, .gap = 1) {
                cui_text(ui, e->raw, .font = CUI_FONT_MONO, .size = 12,
                         .color = is_missing ? CUI_COLOR_WARNING : CUI_COLOR_FOREGROUND,
                         .nowrap = true, .width = CUI_FILL);
                if (e->expanded[0] && !winkit_str_eq_ci(e->expanded, e->raw)) {
                    char exp_line[ENV_PATH_ENTRY_MAX + 8];
                    snprintf(exp_line, sizeof exp_line, "→ %s", e->expanded);
                    cui_text(ui, exp_line, .font = CUI_FONT_MONO, .size = 10,
                             .color = CUI_COLOR_TEXT_MUTED, .nowrap = true, .width = CUI_FILL);
                }
            }

            /* Col 2: Status badges */
            cui_data_grid_cell(ui);
            if (e->is_duplicate) {
                cui_badge(ui, "Duplicate", .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
            }
            if (is_missing) {
                cui_badge(ui, "Missing", .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
            } else if (!e->is_duplicate) {
                if (e->checked_exists && e->exists) {
                    cui_badge(ui, "Exists", .tone = CUI_TONE_SUCCESS, .size = CUI_SIZE_SM);
                } else {
                    cui_badge(ui, "Unchecked", .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                }
            }

            /* Col 3: Row Actions */
            cui_data_grid_cell(ui);
            cui_push_id_int(ui, orig);
            if (cui_icon_button(ui, CUI_ICON_ARROW_UP, .size = CUI_SIZE_SM,
                                .disabled = read_only || idx == 0,
                                .tooltip = "Move to Top")) {
                clicked_action = true;
                pending_act = PATH_ROW_ACT_TOP;
                pending_idx = idx;
            }
            if (cui_icon_button(ui, CUI_ICON_CHEVRON_UP, .size = CUI_SIZE_SM,
                                .disabled = read_only || idx == 0,
                                .tooltip = "Move Up")) {
                clicked_action = true;
                pending_act = PATH_ROW_ACT_UP;
                pending_idx = idx;
            }
            if (cui_icon_button(ui, CUI_ICON_CHEVRON_DOWN, .size = CUI_SIZE_SM,
                                .disabled = read_only || (idx + 1 >= list->count),
                                .tooltip = "Move Down")) {
                clicked_action = true;
                pending_act = PATH_ROW_ACT_DOWN;
                pending_idx = idx;
            }
            if (cui_icon_button(ui, CUI_ICON_PENCIL, .size = CUI_SIZE_SM,
                                .disabled = read_only,
                                .tooltip = "Edit Entry")) {
                clicked_action = true;
                pending_act = PATH_ROW_ACT_EDIT;
                pending_idx = idx;
            }
            if (cui_icon_button(ui, CUI_ICON_FOLDER_OPEN, .size = CUI_SIZE_SM,
                                .disabled = !e->exists,
                                .tooltip = e->exists ? "Open in Explorer"
                                                     : "Folder does not exist")) {
                clicked_action = true;
                pending_act = PATH_ROW_ACT_EXPLORE;
                pending_idx = idx;
            }
            if (cui_icon_button(ui, CUI_ICON_TRASH_2, .size = CUI_SIZE_SM,
                                .disabled = read_only,
                                .tooltip = "Remove Entry")) {
                clicked_action = true;
                pending_act = PATH_ROW_ACT_REMOVE;
                pending_idx = idx;
            }
            cui_pop_id(ui);

            if (clicked_row && !clicked_action && !read_only) {
                pending_act = PATH_ROW_ACT_EDIT;
                pending_idx = idx;
            }
        }
        cui_data_grid_end(ui);
    }

    /* Apply deferred row mutation safely outside grid iteration */
    switch (pending_act) {
    case PATH_ROW_ACT_TOP:
        if (env_path_list_move_top(list, pending_idx)) refresh_path_dirty(page, scope);
        break;
    case PATH_ROW_ACT_UP:
        if (env_path_list_move_up(list, pending_idx)) refresh_path_dirty(page, scope);
        break;
    case PATH_ROW_ACT_DOWN:
        if (env_path_list_move_down(list, pending_idx)) refresh_path_dirty(page, scope);
        break;
    case PATH_ROW_ACT_EDIT:
        open_edit_path_dialog(page, scope, pending_idx);
        break;
    case PATH_ROW_ACT_EXPLORE:
        if (pending_idx < list->count) {
            const env_path_entry *pe = &list->items[pending_idx];
            const char *target = pe->expanded[0] ? pe->expanded : pe->raw;
            if (!env_service_open_in_explorer(target)) {
                notify_user(chrome, ui, "Could not open folder in Explorer.", CUI_TONE_WARNING);
            }
        }
        break;
    case PATH_ROW_ACT_REMOVE:
        if (env_path_list_remove(list, pending_idx)) refresh_path_dirty(page, scope);
        break;
    default:
        break;
    }
}

/* ---------------- Tab 1 & 2: User & System Variables ---------------- */

typedef enum {
    VAR_ROW_ACT_NONE = 0,
    VAR_ROW_ACT_COPY,
    VAR_ROW_ACT_EDIT,
    VAR_ROW_ACT_DELETE,
    VAR_ROW_ACT_OPEN_PATH_MGR,
} var_row_act_kind;

static void draw_vars_tab(env_page_state *page, cui_ctx *ui, app_chrome *chrome,
                          env_scope scope, bool narrow) {
    (void)narrow;
    bool is_sys = (scope == ENV_SCOPE_SYSTEM);
    bool read_only = is_sys && !page->status.is_admin;
    const env_var_list *vars = is_sys ? &page->system_vars : &page->user_vars;
    char *filter_buf = is_sys ? page->system_filter : page->user_filter;
    size_t filter_cap = is_sys ? sizeof page->system_filter : sizeof page->user_filter;
    int *type_filter = is_sys ? &page->system_type_filter : &page->user_type_filter;
    cui_table_sort *sort = is_sys ? &page->system_sort : &page->user_sort;

    if (read_only) {
        draw_admin_notice(page, ui, chrome,
                          "System Variables (HKLM) are read-only without Administrator privileges.");
    }

    /* Summary counts */
    size_t expand_cnt = 0, sz_cnt = 0, crit_cnt = 0;
    for (size_t i = 0; i < vars->count; ++i) {
        if (vars->items[i].type == ENV_TYPE_EXPAND_SZ) expand_cnt++;
        else sz_cnt++;
        if (vars->items[i].is_critical) crit_cnt++;
    }

    cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
        char buf[64];
        snprintf(buf, sizeof buf, "%zu Variables", vars->count);
        cui_badge(ui, buf, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
        snprintf(buf, sizeof buf, "%zu REG_SZ", sz_cnt);
        cui_badge(ui, buf, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
        snprintf(buf, sizeof buf, "%zu REG_EXPAND_SZ", expand_cnt);
        cui_badge(ui, buf, .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
        if (is_sys && crit_cnt > 0) {
            snprintf(buf, sizeof buf, "%zu Protected Critical", crit_cnt);
            cui_badge(ui, buf, .icon = CUI_ICON_SHIELD, .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
        }
        cui_spacer(ui);
        cui_text(ui, is_sys ? "HKLM\\SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Environment"
                            : "HKCU\\Environment",
                 .font = CUI_FONT_MONO, .size = 10, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
    }

    /* Search & Type filter */
    cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
        cui_box(ui, .width = CUI_GROW(1), .min_width = 200) {
            draw_search_input(page, ui,
                              is_sys ? "env-sys-search" : "env-user-search",
                              filter_buf, filter_cap,
                              is_sys ? "Filter System variable names or values…"
                                     : "Filter User variable names or values…");
        }
        static const char *const type_opts[] = { "All Types", "REG_SZ", "REG_EXPAND_SZ" };
        cui_segmented(ui, is_sys ? "env-sys-type-filter" : "env-user-type-filter",
                      type_opts, 3, type_filter, .size = CUI_SIZE_SM);
    }

    if (page->status.scan_busy && !page->status.loaded) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 10,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_spinner(ui, 24);
            cui_secondary(ui, "Scanning Windows environment registry keys…");
        }
        return;
    }

    if (!ensure_view_scratch(page, vars->count)) return;
    size_t view_count = 0;
    for (size_t i = 0; i < vars->count; ++i) {
        const env_var_item *v = &vars->items[i];
        if (*type_filter == 1 && v->type != ENV_TYPE_SZ) continue;
        if (*type_filter == 2 && v->type != ENV_TYPE_EXPAND_SZ) continue;
        if (filter_buf[0] &&
            !winkit_str_contains_ci(v->name, filter_buf) &&
            !winkit_str_contains_ci(v->raw_value, filter_buf) &&
            !winkit_str_contains_ci(v->expanded_value, filter_buf)) {
            continue;
        }
        page->view_indices[view_count++] = (int)i;
    }

    if (view_count > 1) {
        g_env_sort.vars = vars;
        g_env_sort.col = sort->column;
        g_env_sort.desc = sort->descending;
        qsort(page->view_indices, view_count, sizeof(int), cmp_var_idx);
    }

    if (view_count == 0) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            if (vars->count == 0) {
                if (cui_empty_state(ui, is_sys ? "No System variables found"
                                               : "No User variables defined",
                                    .icon = is_sys ? CUI_ICON_SERVER : CUI_ICON_USER,
                                    .description = "Add an environment variable for tools, SDKs, or scripts.",
                                    .action = read_only ? NULL : "Add Variable")) {
                    open_add_var_dialog(page, scope);
                }
            } else {
                cui_empty_state(ui, "No matching variables",
                                .icon = CUI_ICON_FILTER,
                                .description = "Clear the search or type filter to view all variables.");
            }
        }
        return;
    }

    static const cui_grid_column cols[] = {
        { "Name",           196, CUI_TEXT_LEFT, true,  false, 0 },
        { "Type",           132, CUI_TEXT_LEFT, true,  false, 2 },
        { "Raw Value",      250, CUI_TEXT_LEFT, true,  false, 0 },
        { "Expanded Value", 240, CUI_TEXT_LEFT, true,  false, 3 },
        { "Actions",        164, CUI_TEXT_END,  false, true,  0 },
    };

    var_row_act_kind pending_act = VAR_ROW_ACT_NONE;
    int pending_var_idx = -1;

    int first = 0, last = 0;
    if (cui_data_grid_begin(ui, is_sys ? "env-sys-grid" : "env-user-grid",
                            cols, 5, (int)view_count, &first, &last,
                            .height = CUI_FILL, .row_height = 44, .striped = true,
                            .sort = sort)) {
        for (int r = first; r < last; ++r) {
            int vidx = page->view_indices[r];
            const env_var_item *v = &vars->items[vidx];
            const char *raw = v->raw_value ? v->raw_value : "";
            const char *exp = v->expanded_value ? v->expanded_value : raw;
            bool exp_differs = strcmp(raw, exp) != 0;

            bool clicked_row = cui_data_grid_row(ui, r);
            bool clicked_action = false;

            /* Col 0: Name */
            cui_data_grid_cell(ui);
            if (v->is_critical) {
                cui_icon(ui, CUI_ICON_SHIELD, 14, CUI_COLOR_WARNING);
                cui_tooltip(ui, env_critical_var_reason(v->name));
            }
            cui_text(ui, v->name, .font = CUI_FONT_MONO, .size = 12,
                     .nowrap = true, .width = CUI_FILL);
            if (v->is_path_var) {
                cui_badge(ui, "PATH", .tone = CUI_TONE_ACCENT, .size = CUI_SIZE_SM);
            }

            /* Col 1: Type */
            cui_data_grid_cell(ui);
            cui_badge(ui, env_reg_type_label(v->type),
                      .tone = (v->type == ENV_TYPE_EXPAND_SZ) ? CUI_TONE_INFO : CUI_TONE_NEUTRAL,
                      .size = CUI_SIZE_SM);

            /* Col 2: Raw Value */
            cui_data_grid_cell(ui);
            cui_text(ui, raw[0] ? raw : "(empty)", .font = CUI_FONT_MONO, .size = 11,
                     .color = raw[0] ? CUI_COLOR_FOREGROUND : CUI_COLOR_TEXT_MUTED,
                     .nowrap = true, .width = CUI_FILL);

            /* Col 3: Expanded Value */
            cui_data_grid_cell(ui);
            cui_text(ui, exp[0] ? exp : "(empty)", .font = CUI_FONT_MONO, .size = 11,
                     .color = exp_differs ? CUI_COLOR_INFO : CUI_COLOR_TEXT_MUTED,
                     .nowrap = true, .width = CUI_FILL);

            /* Col 4: Actions */
            cui_data_grid_cell(ui);
            cui_push_id(ui, v->name);
            if (cui_icon_button(ui, CUI_ICON_COPY, .size = CUI_SIZE_SM,
                                .tooltip = "Copy raw value to clipboard")) {
                clicked_action = true;
                pending_act = VAR_ROW_ACT_COPY;
                pending_var_idx = vidx;
            }
            if (v->is_path_var) {
                if (cui_icon_button(ui, CUI_ICON_LIST, .size = CUI_SIZE_SM,
                                    .tooltip = "Open in PATH Manager")) {
                    clicked_action = true;
                    pending_act = VAR_ROW_ACT_OPEN_PATH_MGR;
                    pending_var_idx = vidx;
                }
            }
            if (cui_icon_button(ui, CUI_ICON_PENCIL, .size = CUI_SIZE_SM,
                                .disabled = read_only,
                                .tooltip = read_only ? "Requires Administrator privileges"
                                                     : "Edit variable")) {
                clicked_action = true;
                pending_act = VAR_ROW_ACT_EDIT;
                pending_var_idx = vidx;
            }
            if (read_only) {
                cui_icon_button(ui, CUI_ICON_TRASH_2, .size = CUI_SIZE_SM, .disabled = true,
                                .tooltip = "Requires Administrator privileges");
            } else if (v->is_critical) {
                if (cui_icon_button(ui, CUI_ICON_TRASH_2, .size = CUI_SIZE_SM,
                                    .color = CUI_COLOR_WARNING,
                                    .tooltip = "Delete critical system variable (confirmation required)")) {
                    clicked_action = true;
                    pending_act = VAR_ROW_ACT_DELETE;
                    pending_var_idx = vidx;
                }
            } else {
                if (cui_confirm_button(ui, CUI_ICON_TRASH_2,
                                       .confirm_label = "Delete",
                                       .variant = CUI_BUTTON_GHOST,
                                       .size = CUI_SIZE_SM)) {
                    clicked_action = true;
                    pending_act = VAR_ROW_ACT_DELETE;
                    pending_var_idx = vidx;
                }
                cui_tooltip(ui, "Delete variable");
            }
            cui_pop_id(ui);

            if (clicked_row && !clicked_action && !read_only) {
                pending_act = VAR_ROW_ACT_EDIT;
                pending_var_idx = vidx;
            }
        }
        cui_data_grid_end(ui);
    }

    if (pending_var_idx >= 0 && (size_t)pending_var_idx < vars->count) {
        const env_var_item *v = &vars->items[pending_var_idx];
        switch (pending_act) {
        case VAR_ROW_ACT_COPY: {
            cui_clipboard_set(ui, v->raw_value ? v->raw_value : "");
            char msg[160];
            snprintf(msg, sizeof msg, "Copied '%s' value to clipboard.", v->name);
            notify_user(chrome, ui, msg, CUI_TONE_SUCCESS);
            break;
        }
        case VAR_ROW_ACT_OPEN_PATH_MGR:
            page->path_scope = is_sys ? 1 : 0;
            page->active_tab = ENV_TAB_PATH;
            break;
        case VAR_ROW_ACT_EDIT:
            open_edit_var_dialog(page, v);
            break;
        case VAR_ROW_ACT_DELETE:
            if (v->is_critical) {
                open_delete_critical_dialog(page, scope, v->name);
            } else if (page->service) {
                if (!env_service_delete_var(page->service, scope, v->name)) {
                    notify_user(chrome, ui, "Could not queue variable deletion.", CUI_TONE_DANGER);
                }
            }
            break;
        default:
            break;
        }
    }
}

/* ---------------- Dialogs ---------------- */

static void draw_path_entry_dialog(env_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    const char *title = page->path_dlg_editing ? "Edit PATH Entry" : "Add PATH Entry";
    const char *desc = (page->path_dlg_scope == ENV_SCOPE_SYSTEM)
                           ? "System PATH (HKLM) — staged until you click Apply / Save PATH."
                           : "User PATH (HKCU) — staged until you click Apply / Save PATH.";

    cui_dialog(ui, title, &page->path_dlg_open, .description = desc, .width = 520) {
        cui_column(ui, .width = CUI_FILL, .gap = 12) {
            cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_END) {
                int fl = cui_input(ui, "env-path-dlg-raw", page->path_dlg_raw,
                                   sizeof page->path_dlg_raw,
                                   .label = "Directory path",
                                   .placeholder = "e.g. C:\\Tools\\bin or %USERPROFILE%\\bin",
                                   .width = CUI_FILL);
                if (fl & CUI_CHANGED) {
                    page->path_dlg_error[0] = '\0';
                    refresh_path_dlg_preview(page);
                }
                if (cui_button(ui, "Browse…", .icon = CUI_ICON_FOLDER_OPEN,
                               .variant = CUI_BUTTON_SECONDARY)) {
                    char chosen[ENV_PATH_ENTRY_MAX] = { 0 };
                    if (cui_app_file_dialog(NULL, &(cui_file_dialog_opts){
                            .kind = CUI_FILE_FOLDER,
                            .title = "Select Folder",
                        }, chosen, sizeof chosen) && chosen[0]) {
                        snprintf(page->path_dlg_raw, sizeof page->path_dlg_raw, "%s", chosen);
                        page->path_dlg_error[0] = '\0';
                        refresh_path_dlg_preview(page);
                    }
                }
            }

            if (page->path_dlg_raw[0]) {
                cui_column(ui, .width = CUI_FILL, .pad = 10, .gap = 6, .radius = 8,
                           .bg = CUI_COLOR_SURFACE_MUTED, .border = 1,
                           .border_color = CUI_COLOR_BORDER_SUBTLE) {
                    cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                        cui_text(ui, "Expanded preview", .font = CUI_FONT_MEDIUM, .size = 11,
                                 .color = CUI_COLOR_TEXT_SECONDARY);
                        cui_spacer(ui);
                        if (page->path_dlg_checked) {
                            cui_badge(ui, page->path_dlg_exists ? "Directory exists" : "Not found on disk",
                                      .tone = page->path_dlg_exists ? CUI_TONE_SUCCESS : CUI_TONE_WARNING,
                                      .dot = true, .size = CUI_SIZE_SM);
                        }
                    }
                    cui_text(ui, page->path_dlg_expanded[0] ? page->path_dlg_expanded : page->path_dlg_raw,
                             .font = CUI_FONT_MONO, .size = 11, .selectable = true, .width = CUI_FILL);
                }
            }

            if (page->path_dlg_error[0]) {
                cui_alert(ui, page->path_dlg_error, .tone = CUI_TONE_DANGER);
            }
        }

        cui_dialog_footer(ui) {
            if (cui_button(ui, "Cancel", .variant = CUI_BUTTON_SECONDARY)) {
                page->path_dlg_open = false;
            }
            if (cui_button(ui, page->path_dlg_editing ? "Update Entry" : "Add Entry",
                           .icon = page->path_dlg_editing ? CUI_ICON_CHECK : CUI_ICON_PLUS,
                           .variant = CUI_BUTTON_PRIMARY)) {
                if (!page->path_dlg_raw[0]) {
                    snprintf(page->path_dlg_error, sizeof page->path_dlg_error,
                             "Please enter a directory path.");
                } else if (strchr(page->path_dlg_raw, ';') != NULL) {
                    snprintf(page->path_dlg_error, sizeof page->path_dlg_error,
                             "Single PATH entry cannot contain ';' (semicolon is the PATH delimiter).");
                } else {
                    int s = (page->path_dlg_scope == ENV_SCOPE_SYSTEM) ? 1 : 0;
                    env_path_list *list = &page->staged_path[s];
                    bool ok = false;
                    size_t target_idx = 0;
                    if (page->path_dlg_editing && page->path_dlg_index < list->count) {
                        ok = env_path_list_set(list, page->path_dlg_index, page->path_dlg_raw);
                        target_idx = page->path_dlg_index;
                    } else {
                        ok = env_path_list_add(list, page->path_dlg_raw);
                        target_idx = list->count > 0 ? list->count - 1 : 0;
                    }
                    if (ok && target_idx < list->count) {
                        env_service_probe_path_entry(&list->items[target_idx]);
                        env_path_list_mark_duplicates(list);
                        refresh_path_dirty(page, page->path_dlg_scope);
                        page->path_dlg_open = false;
                        notify_user(chrome, ui,
                                    page->path_dlg_editing
                                        ? "Updated PATH entry (unsaved)."
                                        : "Added PATH entry (unsaved).",
                                    CUI_TONE_INFO);
                    } else {
                        snprintf(page->path_dlg_error, sizeof page->path_dlg_error,
                                 "Please enter a non-empty directory path.");
                    }
                }
            }
        }
    }
}

static void draw_var_dialog(env_page_state *page, cui_ctx *ui) {
    bool is_sys = (page->var_dlg_scope == ENV_SCOPE_SYSTEM);
    const char *title = page->var_dlg_editing
                            ? (is_sys ? "Edit System Variable" : "Edit User Variable")
                            : (is_sys ? "Add System Variable" : "Add User Variable");
    const char *desc = is_sys
                           ? "HKLM\\SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Environment"
                           : "HKCU\\Environment";

    cui_dialog(ui, title, &page->var_dlg_open, .description = desc, .width = 560) {
        bool current_critical = page->var_dlg_is_critical ||
                                env_is_critical_var(page->var_dlg_name, page->var_dlg_scope);

        cui_column(ui, .width = CUI_FILL, .gap = 12) {
            if (current_critical) {
                cui_alert(ui, "Protected Critical Windows Variable",
                          .description = env_critical_var_reason(
                              page->var_dlg_orig_name[0] ? page->var_dlg_orig_name : page->var_dlg_name),
                          .tone = CUI_TONE_WARNING);
                cui_checkbox(ui, "I understand modifying this critical system variable can affect Windows stability",
                             &page->var_dlg_critical_ack);
            }

            if (winkit_str_eq_ci(page->var_dlg_name, "Path")) {
                cui_row(ui, .width = CUI_FILL, .pad_x = 10, .pad_y = 7, .gap = 8, .radius = 8,
                        .bg = CUI_COLOR_SURFACE_MUTED, .align = CUI_ALIGN_CENTER) {
                    cui_icon(ui, CUI_ICON_INFO, 14, CUI_COLOR_INFO);
                    cui_text(ui, "Tip: Manage individual PATH folders safely in PATH Manager.",
                             .size = 11, .color = CUI_COLOR_TEXT_SECONDARY, .width = CUI_FILL);
                    if (cui_button(ui, "Open PATH Manager", .variant = CUI_BUTTON_SECONDARY,
                                   .size = CUI_SIZE_SM)) {
                        page->var_dlg_open = false;
                        page->path_scope = is_sys ? 1 : 0;
                        page->active_tab = ENV_TAB_PATH;
                    }
                }
            }

            int name_fl = cui_input(ui, "env-var-dlg-name", page->var_dlg_name,
                                    sizeof page->var_dlg_name,
                                    .label = "Variable name",
                                    .placeholder = "e.g. JAVA_HOME, CARGO_HOME, NODE_ENV",
                                    .read_only = page->var_dlg_is_critical,
                                    .width = CUI_FILL);
            if (name_fl & CUI_CHANGED) {
                page->var_dlg_error[0] = '\0';
            }

            cui_column(ui, .width = CUI_FILL, .gap = 5) {
                cui_text(ui, "Registry value type", .font = CUI_FONT_MEDIUM, .size = 12);
                static const char *const type_labels[] = {
                    "REG_SZ (Literal String)",
                    "REG_EXPAND_SZ (Expand %VAR%)"
                };
                cui_segmented(ui, "env-var-dlg-type", type_labels, 2,
                              &page->var_dlg_type, .full_width = true);
            }

            if (page->var_dlg_value) {
                int val_fl = cui_textarea(ui, "env-var-dlg-value", page->var_dlg_value,
                                          page->var_dlg_value_cap,
                                          .label = "Raw value",
                                          .placeholder = "Enter value (e.g. C:\\Program Files\\Java\\jdk-21)",
                                          .width = CUI_FILL, .height = 88);
                if (val_fl & CUI_CHANGED) {
                    page->var_dlg_error[0] = '\0';
                    refresh_var_dlg_preview(page);
                    if (!page->var_dlg_editing &&
                        page->var_dlg_type == (int)ENV_TYPE_SZ &&
                        env_value_has_var_ref(page->var_dlg_value)) {
                        page->var_dlg_type = (int)ENV_TYPE_EXPAND_SZ;
                    }
                }

                if (page->var_dlg_type == (int)ENV_TYPE_SZ &&
                    env_value_has_var_ref(page->var_dlg_value)) {
                    cui_text(ui, "Value contains %VAR% references — consider switching type to REG_EXPAND_SZ.",
                             .size = 11, .color = CUI_COLOR_WARNING);
                }

                cui_column(ui, .width = CUI_FILL, .pad = 10, .gap = 4, .radius = 8,
                           .bg = CUI_COLOR_SURFACE_MUTED, .border = 1,
                           .border_color = CUI_COLOR_BORDER_SUBTLE) {
                    cui_text(ui, "Expanded value preview", .font = CUI_FONT_MEDIUM, .size = 11,
                             .color = CUI_COLOR_TEXT_SECONDARY);
                    const char *preview = (page->var_dlg_expanded && page->var_dlg_expanded[0])
                                              ? page->var_dlg_expanded
                                              : "(empty)";
                    cui_text(ui, preview, .font = CUI_FONT_MONO, .size = 11,
                             .color = (page->var_dlg_expanded && page->var_dlg_expanded[0])
                                          ? CUI_COLOR_FOREGROUND
                                          : CUI_COLOR_TEXT_MUTED,
                             .selectable = true, .width = CUI_FILL);
                }
            }

            if (page->var_dlg_error[0]) {
                cui_alert(ui, page->var_dlg_error, .tone = CUI_TONE_DANGER);
            }
        }

        cui_dialog_footer(ui) {
            if (cui_button(ui, "Cancel", .variant = CUI_BUTTON_SECONDARY)) {
                page->var_dlg_open = false;
            }
            bool blocked = (is_sys && !page->status.is_admin) ||
                           (current_critical && !page->var_dlg_critical_ack);
            if (cui_button(ui, "Save Variable", .icon = CUI_ICON_SAVE,
                           .variant = CUI_BUTTON_PRIMARY, .disabled = blocked)) {
                char verr[192] = { 0 };
                if (!env_validate_var_name(page->var_dlg_name, verr, sizeof verr)) {
                    snprintf(page->var_dlg_error, sizeof page->var_dlg_error, "%s", verr);
                } else if (page->service) {
                    env_reg_type rtype = (page->var_dlg_type == 1) ? ENV_TYPE_EXPAND_SZ : ENV_TYPE_SZ;
                    const char *old_name = page->var_dlg_editing ? page->var_dlg_orig_name : NULL;
                    if (env_service_set_var(page->service, page->var_dlg_scope, old_name,
                                            page->var_dlg_name, rtype,
                                            page->var_dlg_value ? page->var_dlg_value : "")) {
                        page->var_dlg_open = false;
                    } else {
                        snprintf(page->var_dlg_error, sizeof page->var_dlg_error,
                                 "Could not queue variable update.");
                    }
                }
            }
        }
    }
}

static void draw_delete_critical_dialog(env_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    cui_dialog(ui, "Delete Critical System Variable?", &page->del_critical_open,
               .description = "This variable is required by Windows core components.",
               .width = 480) {
        cui_column(ui, .width = CUI_FILL, .gap = 12) {
            char head[128];
            snprintf(head, sizeof head, "Deleting '%s' can break Windows", page->del_critical_name);
            cui_alert(ui, head,
                      .description = env_critical_var_reason(page->del_critical_name),
                      .tone = CUI_TONE_DANGER);
            cui_checkbox(ui, "Yes, I understand the risk and want to delete this system variable",
                         &page->del_critical_ack);
        }

        cui_dialog_footer(ui) {
            if (cui_button(ui, "Cancel", .variant = CUI_BUTTON_SECONDARY)) {
                page->del_critical_open = false;
            }
            if (cui_button(ui, "Delete Anyway", .icon = CUI_ICON_TRASH_2,
                           .variant = CUI_BUTTON_DANGER,
                           .disabled = !page->del_critical_ack)) {
                if (page->service &&
                    env_service_delete_var(page->service, page->del_critical_scope,
                                           page->del_critical_name)) {
                    page->del_critical_open = false;
                } else {
                    notify_user(chrome, ui, "Could not queue deletion.", CUI_TONE_DANGER);
                }
            }
        }
    }
}

static void draw_import_dialog(env_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    if (page->import_dlg_open && page->import_diff_dirty) {
        page->import_diff_dirty = false;
        env_compute_import_diff(&page->user_vars, &page->system_vars, &page->import_snap,
                                page->import_include_user,
                                page->import_include_system && page->status.is_admin,
                                &page->import_diff);
    }

    cui_dialog(ui, "Import Environment Snapshot", &page->import_dlg_open,
               .description = "Preview changes before writing to the Windows Registry. "
                              "An automatic backup is saved to env-backup.json first.",
               .width = 640) {
        cui_column(ui, .width = CUI_FILL, .gap = 10) {
            cui_text(ui, page->import_file_path, .font = CUI_FONT_MONO, .size = 11,
                     .color = CUI_COLOR_TEXT_MUTED, .nowrap = true, .width = CUI_FILL);

            cui_row(ui, .width = CUI_FILL, .gap = 16, .wrap = true, .align = CUI_ALIGN_CENTER) {
                char u_cb[64], s_cb[64];
                snprintf(u_cb, sizeof u_cb, "User Variables (%zu in file)",
                         page->import_snap.user_vars.count);
                if (cui_checkbox(ui, u_cb, &page->import_include_user,
                                 .disabled = page->import_snap.user_vars.count == 0)) {
                    page->import_diff_dirty = true;
                }

                snprintf(s_cb, sizeof s_cb, "System Variables (%zu in file)",
                         page->import_snap.system_vars.count);
                if (cui_checkbox(ui, s_cb, &page->import_include_system,
                                 .disabled = !page->status.is_admin ||
                                             page->import_snap.system_vars.count == 0)) {
                    page->import_diff_dirty = true;
                }
            }

            if (!page->status.is_admin && page->import_snap.system_vars.count > 0) {
                cui_alert(ui, "System variables require Administrator privileges",
                          .description = "User variables can be imported now. Restart as Administrator to also import System variables.",
                          .tone = CUI_TONE_WARNING);
            }

            cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true) {
                char buf[48];
                snprintf(buf, sizeof buf, "%zu New", page->import_diff.add_count);
                cui_badge(ui, buf, .tone = CUI_TONE_SUCCESS, .dot = true, .size = CUI_SIZE_SM);
                snprintf(buf, sizeof buf, "%zu Modified", page->import_diff.modify_count);
                cui_badge(ui, buf, .tone = CUI_TONE_WARNING, .dot = true, .size = CUI_SIZE_SM);
                snprintf(buf, sizeof buf, "%zu Unchanged", page->import_diff.unchanged_count);
                cui_badge(ui, buf, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
            }

            cui_scroll(ui, .id = "env-import-diff-scroll", .width = CUI_FILL,
                       .height = CUI_PX(240), .pad = 8, .gap = 6) {
                size_t shown = 0;
                for (size_t i = 0; i < page->import_diff.count; ++i) {
                    const env_import_diff_item *d = &page->import_diff.items[i];
                    if (d->kind == ENV_DIFF_UNCHANGED) continue;
                    shown++;
                    cui_row(ui, .width = CUI_FILL, .pad_x = 8, .pad_y = 6, .gap = 8, .radius = 6,
                            .bg = CUI_COLOR_SURFACE_MUTED, .align = CUI_ALIGN_CENTER) {
                        cui_badge(ui, d->kind == ENV_DIFF_ADD ? "Add" : "Update",
                                  .tone = d->kind == ENV_DIFF_ADD ? CUI_TONE_SUCCESS : CUI_TONE_WARNING,
                                  .size = CUI_SIZE_SM);
                        cui_badge(ui, env_scope_short_label(d->scope),
                                  .tone = (d->scope == ENV_SCOPE_SYSTEM) ? CUI_TONE_INFO : CUI_TONE_NEUTRAL,
                                  .size = CUI_SIZE_SM);
                        cui_column(ui, .width = CUI_FILL, .gap = 2) {
                            cui_row(ui, .gap = 6, .align = CUI_ALIGN_CENTER) {
                                cui_text(ui, d->name, .font = CUI_FONT_MONO, .size = 12, .nowrap = true);
                                if (d->is_critical) {
                                    cui_badge(ui, "Critical", .tone = CUI_TONE_DANGER, .size = CUI_SIZE_SM);
                                }
                                cui_text(ui, env_reg_type_label(d->new_type), .size = 10,
                                         .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
                            }
                            cui_text(ui, (d->new_value && d->new_value[0]) ? d->new_value : "(empty)",
                                     .font = CUI_FONT_MONO, .size = 10,
                                     .color = CUI_COLOR_TEXT_SECONDARY,
                                     .nowrap = true, .width = CUI_FILL);
                        }
                    }
                }
                if (shown == 0) {
                    cui_secondary(ui, "All selected variables already match current registry values.");
                }
            }

            if (page->import_error[0]) {
                cui_alert(ui, page->import_error, .tone = CUI_TONE_DANGER);
            }
        }

        cui_dialog_footer(ui) {
            if (cui_button(ui, "Cancel", .variant = CUI_BUTTON_SECONDARY)) {
                page->import_dlg_open = false;
            }
            size_t actionable = page->import_diff.add_count + page->import_diff.modify_count;
            if (cui_button(ui, "Apply Import", .icon = CUI_ICON_UPLOAD,
                           .variant = CUI_BUTTON_PRIMARY,
                           .disabled = actionable == 0 || page->status.action_busy)) {
                bool do_u = page->import_include_user && page->import_snap.user_vars.count > 0;
                bool do_s = page->import_include_system && page->status.is_admin &&
                            page->import_snap.system_vars.count > 0;
                if (page->service && env_service_import_snapshot(page->service, &page->import_snap,
                                                                 do_u, do_s)) {
                    page->import_dlg_open = false;
                } else {
                    notify_user(chrome, ui, "Could not queue snapshot import.", CUI_TONE_DANGER);
                }
            }
        }
    }
}

/* ---------------- Bottom Activity Bar ---------------- */

static void draw_activity_bar(env_page_state *page, cui_ctx *ui, float pad_x) {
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
            snprintf(msg, sizeof msg, "Updating Windows environment variables…");
        }
        cui_text(ui, msg, .font = CUI_FONT_MEDIUM, .size = 12, .nowrap = true);
        cui_spacer(ui);
        cui_progress(ui, 0.0f, .indeterminate = true, .width = CUI_PX(88), .height = 5);
    }
}

/* ---------------- Main Page Draw ---------------- */

void env_page_draw(env_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    if (!page || !ui) return;
    sync_service_state(page, ui, chrome, true);

    float pad_x = narrow ? 14.0f : 22.0f;
    float vp_w = cui_viewport_size(ui).x;
    bool compact_bar = narrow || vp_w < 1040.0f;

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL) {
        /* Top Tab Bar & Actions */
        cui_row(ui, .width = CUI_FILL, .pad_x = pad_x, .pad_y = 8,
                .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
            char t_path[40], t_user[40], t_sys[40];
            size_t active_path_cnt = page->staged_path[page->path_scope == 1 ? 1 : 0].count;
            if (page->status.loaded) {
                snprintf(t_path, sizeof t_path, "PATH Manager (%zu)", active_path_cnt);
                snprintf(t_user, sizeof t_user, "User Variables (%zu)", page->user_vars.count);
                snprintf(t_sys, sizeof t_sys, "System Variables (%zu)", page->system_vars.count);
            } else {
                snprintf(t_path, sizeof t_path, "PATH Manager");
                snprintf(t_user, sizeof t_user, "User Variables");
                snprintf(t_sys, sizeof t_sys, "System Variables");
            }

            const char *tab_labels[ENV_TAB_COUNT] = { t_path, t_user, t_sys };
            static const char *const tab_icons[ENV_TAB_COUNT] = {
                CUI_ICON_LIST, CUI_ICON_USER, CUI_ICON_SERVER
            };
            cui_tabs(ui, "env-tabs", tab_labels, ENV_TAB_COUNT, &page->active_tab,
                     .variant = CUI_TABS_PILL, .icons = tab_icons);

            cui_spacer(ui);

            cui_row(ui, .gap = 6, .align = CUI_ALIGN_CENTER) {
                if (page->active_tab == ENV_TAB_PATH) {
                    env_scope pscope = (page->path_scope == 1) ? ENV_SCOPE_SYSTEM : ENV_SCOPE_USER;
                    bool blocked = (pscope == ENV_SCOPE_SYSTEM && !page->status.is_admin);
                    if (cui_button(ui, compact_bar ? "Add" : "Add Folder", .icon = CUI_ICON_PLUS,
                                   .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM,
                                   .disabled = blocked,
                                   .tooltip = "Browse for a folder to add to PATH")) {
                        trigger_browse_add_folder(page, ui, chrome, pscope);
                    }
                } else {
                    env_scope vscope = (page->active_tab == ENV_TAB_SYSTEM)
                                           ? ENV_SCOPE_SYSTEM
                                           : ENV_SCOPE_USER;
                    bool blocked = (vscope == ENV_SCOPE_SYSTEM && !page->status.is_admin);
                    if (cui_button(ui, compact_bar ? "Add" : "Add Variable", .icon = CUI_ICON_PLUS,
                                   .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM,
                                   .disabled = blocked,
                                   .tooltip = blocked ? "Restart as Administrator to add System variables"
                                                      : "Create a new environment variable")) {
                        open_add_var_dialog(page, vscope);
                    }
                }

                if (compact_bar) {
                    if (cui_icon_button(ui, CUI_ICON_ARCHIVE, .size = CUI_SIZE_SM,
                                        .tooltip = page->status.has_backup
                                                       ? "Save backup snapshot (env-backup.json exists)"
                                                       : "Save backup snapshot to env-backup.json")) {
                        if (page->service) env_service_request_backup(page->service);
                    }
                    if (cui_icon_button(ui, CUI_ICON_UPLOAD, .size = CUI_SIZE_SM,
                                        .tooltip = "Import JSON snapshot…")) {
                        trigger_import_json(page, ui, chrome);
                    }
                    if (cui_icon_button(ui, CUI_ICON_DOWNLOAD, .size = CUI_SIZE_SM,
                                        .tooltip = "Export JSON snapshot (Ctrl+S)")) {
                        env_page_trigger_export(page, ui, chrome);
                    }
                    if (cui_icon_button(ui, CUI_ICON_REFRESH_CW, .size = CUI_SIZE_SM,
                                        .loading = page->status.scan_busy,
                                        .tooltip = "Refresh from Windows Registry")) {
                        if (page->service) env_service_request_scan(page->service);
                    }
                } else {
                    if (cui_button(ui, "Backup", .icon = CUI_ICON_ARCHIVE,
                                   .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                                   .tooltip = page->status.has_backup
                                                  ? "Update backup snapshot at env-backup.json"
                                                  : "Save backup snapshot to env-backup.json")) {
                        if (page->service) env_service_request_backup(page->service);
                    }
                    if (cui_button(ui, "Import", .icon = CUI_ICON_UPLOAD,
                                   .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                                   .tooltip = "Import variables from a JSON snapshot")) {
                        trigger_import_json(page, ui, chrome);
                    }
                    if (cui_icon_button(ui, CUI_ICON_DOWNLOAD, .size = CUI_SIZE_SM,
                                        .tooltip = "Export JSON snapshot (Ctrl+S)")) {
                        env_page_trigger_export(page, ui, chrome);
                    }
                    if (cui_button(ui, "Refresh", .icon = CUI_ICON_REFRESH_CW,
                                   .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                                   .loading = page->status.scan_busy,
                                   .tooltip = "Reload variables from Windows Registry")) {
                        if (page->service) env_service_request_scan(page->service);
                    }
                }
            }
        }
        cui_separator(ui);

        /* Active Tab Body */
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .pad_x = pad_x, .pad_top = 12, .pad_bottom = 12, .gap = 10) {
            if (page->status.last_error[0]) {
                cui_alert(ui, page->status.last_error, .tone = CUI_TONE_DANGER);
            }

            switch (page->active_tab) {
            case ENV_TAB_PATH:
                draw_path_tab(page, ui, chrome, narrow);
                break;
            case ENV_TAB_USER:
                draw_vars_tab(page, ui, chrome, ENV_SCOPE_USER, narrow);
                break;
            case ENV_TAB_SYSTEM:
                draw_vars_tab(page, ui, chrome, ENV_SCOPE_SYSTEM, narrow);
                break;
            default:
                page->active_tab = ENV_TAB_PATH;
                draw_path_tab(page, ui, chrome, narrow);
                break;
            }
        }

        draw_activity_bar(page, ui, pad_x);
    }

    draw_path_entry_dialog(page, ui, chrome);
    draw_var_dialog(page, ui);
    draw_delete_critical_dialog(page, ui, chrome);
    draw_import_dialog(page, ui, chrome);
}

/* ---------------- Command Palette Integration ---------------- */

static void cmd_env_refresh(cui_ctx *ui, void *user) {
    (void)ui;
    env_page_state *page = user;
    if (page && page->service) env_service_request_scan(page->service);
}

static void cmd_env_add_path(cui_ctx *ui, void *user) {
    (void)ui;
    env_page_state *page = user;
    if (!page) return;
    page->active_tab = ENV_TAB_PATH;
    env_scope sc = (page->path_scope == 1 && page->status.is_admin)
                       ? ENV_SCOPE_SYSTEM
                       : ENV_SCOPE_USER;
    open_add_path_dialog(page, sc);
}

static void cmd_env_clean_path(cui_ctx *ui, void *user) {
    env_page_state *page = user;
    if (!page) return;
    page->active_tab = ENV_TAB_PATH;
    int s = (page->path_scope == 1) ? 1 : 0;
    env_scope sc = (s == 1) ? ENV_SCOPE_SYSTEM : ENV_SCOPE_USER;
    if (sc == ENV_SCOPE_SYSTEM && !page->status.is_admin) {
        notify_user(NULL, ui, "Restart as Administrator to clean System PATH.", CUI_TONE_WARNING);
        return;
    }
    size_t r_dup = env_path_list_deduplicate(&page->staged_path[s]);
    size_t r_miss = env_path_list_remove_missing(&page->staged_path[s]);
    refresh_path_dirty(page, sc);
    char msg[128];
    if (r_dup + r_miss > 0) {
        snprintf(msg, sizeof msg,
                 "Staged cleanup: removed %zu duplicate(s) and %zu missing path(s). Click Apply to save.",
                 r_dup, r_miss);
        notify_user(NULL, ui, msg, CUI_TONE_INFO);
    } else {
        notify_user(NULL, ui, "No duplicate or missing PATH entries found.", CUI_TONE_SUCCESS);
    }
}

static void cmd_env_add_user_var(cui_ctx *ui, void *user) {
    (void)ui;
    env_page_state *page = user;
    if (!page) return;
    page->active_tab = ENV_TAB_USER;
    open_add_var_dialog(page, ENV_SCOPE_USER);
}

static void cmd_env_add_system_var(cui_ctx *ui, void *user) {
    env_page_state *page = user;
    if (!page) return;
    page->active_tab = ENV_TAB_SYSTEM;
    if (!page->status.is_admin) {
        notify_user(NULL, ui, "Restart as Administrator to add System variables.", CUI_TONE_WARNING);
        return;
    }
    open_add_var_dialog(page, ENV_SCOPE_SYSTEM);
}

static void cmd_env_backup(cui_ctx *ui, void *user) {
    (void)ui;
    env_page_state *page = user;
    if (page && page->service) env_service_request_backup(page->service);
}

static void cmd_env_export(cui_ctx *ui, void *user) {
    env_page_state *page = user;
    if (page && ui) env_page_trigger_export(page, ui, NULL);
}

static void cmd_env_import(cui_ctx *ui, void *user) {
    env_page_state *page = user;
    if (page && ui) trigger_import_json(page, ui, NULL);
}

void env_page_provide_palette_commands(env_page_state *page, app_palette_builder *builder) {
    if (!page || !builder) return;
    app_palette_add(builder, &(app_palette_command){
        .title = "Environment: Refresh Variables",
        .icon = CUI_ICON_REFRESH_CW,
        .group = "Environment",
        .on_trigger = cmd_env_refresh,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Environment: Add PATH Entry…",
        .icon = CUI_ICON_FOLDER_OPEN,
        .group = "Environment",
        .on_trigger = cmd_env_add_path,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Environment: Remove Missing & Duplicate PATH Entries",
        .icon = CUI_ICON_SPARKLES,
        .group = "Environment",
        .on_trigger = cmd_env_clean_path,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Environment: Add User Variable…",
        .icon = CUI_ICON_PLUS,
        .group = "Environment",
        .on_trigger = cmd_env_add_user_var,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Environment: Add System Variable…",
        .icon = CUI_ICON_SERVER,
        .group = "Environment",
        .on_trigger = cmd_env_add_system_var,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Environment: Save Backup Snapshot",
        .icon = CUI_ICON_ARCHIVE,
        .group = "Environment",
        .on_trigger = cmd_env_backup,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Environment: Export JSON Snapshot…",
        .icon = CUI_ICON_DOWNLOAD,
        .group = "Environment",
        .on_trigger = cmd_env_export,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Environment: Import JSON Snapshot…",
        .icon = CUI_ICON_UPLOAD,
        .group = "Environment",
        .on_trigger = cmd_env_import,
        .user = page,
    });
}
