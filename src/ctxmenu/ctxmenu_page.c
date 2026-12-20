#include "ctxmenu_page.h"
#include "winkit_common.h"
#include <cui/cui_app.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- Scratch & Lookup Helpers ---------------- */

static bool ensure_view_scratch(ctxmenu_page_state *page, size_t needed) {
    if (needed <= page->view_cap) return true;
    size_t next = page->view_cap ? page->view_cap * 2 : 64;
    while (next < needed) next *= 2;
    int *idx = realloc(page->view_indices, next * sizeof(int));
    if (!idx) return false;
    page->view_indices = idx;
    page->view_cap = next;
    return true;
}

static const ctxmenu_verb_item *find_verb_by_id(const ctxmenu_page_state *page, const char *id) {
    if (!page || !id || !id[0]) return NULL;
    for (size_t i = 0; i < page->verbs.count; ++i) {
        if (winkit_str_eq_ci(page->verbs.items[i].id, id)) return &page->verbs.items[i];
    }
    return NULL;
}

static const ctxmenu_ext_item *find_ext_by_id(const ctxmenu_page_state *page, const char *id) {
    if (!page || !id || !id[0]) return NULL;
    for (size_t i = 0; i < page->exts.count; ++i) {
        if (winkit_str_eq_ci(page->exts.items[i].id, id)) return &page->exts.items[i];
    }
    return NULL;
}

static const ctxmenu_sendto_item *find_sendto_by_id(const ctxmenu_page_state *page, const char *id) {
    if (!page || !id || !id[0]) return NULL;
    for (size_t i = 0; i < page->sendto.count; ++i) {
        if (winkit_str_eq_ci(page->sendto.items[i].id, id)) return &page->sendto.items[i];
    }
    return NULL;
}

static const ctxmenu_shellnew_item *find_shellnew_by_id(const ctxmenu_page_state *page, const char *id) {
    if (!page || !id || !id[0]) return NULL;
    for (size_t i = 0; i < page->shellnew.count; ++i) {
        if (winkit_str_eq_ci(page->shellnew.items[i].id, id)) return &page->shellnew.items[i];
    }
    return NULL;
}

static const char *active_tab_slug(int tab) {
    switch (tab) {
    case CTXMENU_TAB_EXTS:    return "shell-extensions";
    case CTXMENU_TAB_SENDTO:  return "sendto";
    case CTXMENU_TAB_NEWMENU: return "new-menu";
    default:                  return "context-menu";
    }
}

static void trigger_relaunch_admin(const ctxmenu_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    if (chrome) {
        app_chrome_relaunch_as_admin(chrome, ui, active_tab_slug(page ? page->active_tab : 0));
    }
}

static void open_inspect(ctxmenu_page_state *page, ctxmenu_inspect_kind kind, const char *id) {
    if (!page || !id || !id[0]) return;
    page->inspect_kind = kind;
    snprintf(page->inspect_id, sizeof page->inspect_id, "%s", id);
    page->inspector_open = true;
}

static const ctxmenu_target k_add_verb_targets[] = {
    CTXMENU_TARGET_FILES,
    CTXMENU_TARGET_ALL_FS,
    CTXMENU_TARGET_FOLDER,
    CTXMENU_TARGET_FOLDER_BG,
    CTXMENU_TARGET_DESKTOP_BG,
    CTXMENU_TARGET_DRIVE,
};

static void init_subitem_slot(ctxmenu_subitem_form *slot, ctxmenu_target target) {
    if (!slot) return;
    memset(slot, 0, sizeof *slot);
    snprintf(slot->args, sizeof slot->args, "%s", ctxmenu_target_default_arg(target));
}

static void open_add_verb_dialog(ctxmenu_page_state *page, int mode) {
    if (!page) return;
    page->add_verb_mode = (mode == 1) ? 1 : 0;
    page->add_verb_name[0] = '\0';
    page->add_verb_target = 3; /* Folder Background default — very common customization */
    page->add_verb_prev_target = 3;
    page->add_verb_exe[0] = '\0';
    snprintf(page->add_verb_args, sizeof page->add_verb_args, "%s",
             ctxmenu_target_default_arg(k_add_verb_targets[page->add_verb_target]));
    page->add_verb_icon[0] = '\0';
    page->add_verb_position = 0;
    page->add_verb_scope = 0; /* HKCU (no admin required) */
    page->add_verb_shift_only = false;
    page->add_subitem_count = 1;
    init_subitem_slot(&page->add_subitems[0], k_add_verb_targets[page->add_verb_target]);
    page->add_verb_error[0] = '\0';
    page->add_verb_open = true;
}

static void open_add_subitem_dialog(ctxmenu_page_state *page, const ctxmenu_verb_item *parent) {
    if (!page || !parent) return;
    snprintf(page->add_subitem_parent_id, sizeof page->add_subitem_parent_id, "%s", parent->id);
    page->add_subitem_label[0] = '\0';
    page->add_subitem_exe[0] = '\0';
    snprintf(page->add_subitem_args, sizeof page->add_subitem_args, "%s",
             ctxmenu_target_default_arg(parent->target));
    page->add_subitem_icon[0] = '\0';
    page->add_subitem_error[0] = '\0';
    page->add_subitem_open = true;
}

static void open_add_sendto_dialog(ctxmenu_page_state *page) {
    if (!page) return;
    page->add_sendto_name[0] = '\0';
    page->add_sendto_target[0] = '\0';
    page->add_sendto_args[0] = '\0';
    page->add_sendto_error[0] = '\0';
    page->add_sendto_open = true;
}

static void open_add_new_dialog(ctxmenu_page_state *page) {
    if (!page) return;
    page->add_new_ext[0] = '\0';
    page->add_new_label[0] = '\0';
    page->add_new_scope = 0; /* HKCU */
    page->add_new_error[0] = '\0';
    page->add_new_open = true;
}

static void draw_search_input(ctxmenu_page_state *page, cui_ctx *ui, const char *id,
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

static void draw_admin_notice(const ctxmenu_page_state *page, cui_ctx *ui, app_chrome *chrome,
                              const char *reason) {
    if (page->status.is_admin) return;
    cui_row(ui, .width = CUI_FILL, .pad_x = 12, .pad_y = 7, .gap = 10, .radius = 8,
            .bg = CUI_COLOR_SURFACE_MUTED, .border = 1,
            .border_color = CUI_COLOR_BORDER_SUBTLE, .align = CUI_ALIGN_CENTER, .wrap = true) {
        cui_icon(ui, CUI_ICON_SHIELD, 15, CUI_COLOR_WARNING);
        cui_text(ui, reason, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY, .width = CUI_FILL);
        if (cui_button(ui, "Restart as Administrator", .icon = CUI_ICON_SHIELD,
                       .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
            trigger_relaunch_admin(page, ui, chrome);
        }
    }
}

static bool ext_unblock_needs_admin(const ctxmenu_ext_item *e) {
    if (!e || e->enabled) return false;
    return e->blocked_hklm || (e->disabled_by_dash && e->is_hklm_reg);
}

static void fill_stem_from_path(const char *path, const char *prefix, char *out, size_t cap) {
    if (!path || !path[0] || !out || cap == 0 || out[0]) return;
    const char *slash = strrchr(path, '\\');
    const char *stem = (slash && slash[1]) ? slash + 1 : path;
    snprintf(out, cap, "%s%s", prefix ? prefix : "", stem);
    char *dot = strrchr(out, '.');
    if (dot && (!slash || dot > out + (prefix ? strlen(prefix) : 0))) {
        *dot = '\0';
    }
}

static void cancel_async_browse(ctxmenu_page_state *page) {
    if (!page || !page->picker) return;
    ctxmenu_picker_release(page->picker);
    page->picker = NULL;
    page->picker_slot = CTXMENU_BROWSE_NONE;
    page->picker_subitem_idx = -1;
}

static void start_async_browse(ctxmenu_page_state *page, ctxmenu_browse_slot slot,
                               int subitem_idx, const char *title,
                               const char *filter_name, const char *filter_spec,
                               bool pick_folder) {
    if (!page || page->picker) return;
    void *hwnd = cui_app_native_window(NULL);
    ctxmenu_file_picker *p = ctxmenu_picker_start(title, filter_name, filter_spec, pick_folder, hwnd);
    if (!p) return;
    page->picker = p;
    page->picker_slot = slot;
    page->picker_subitem_idx = subitem_idx;
}

static void poll_async_browse(ctxmenu_page_state *page, cui_ctx *ui) {
    if (!page || !page->picker) return;
    bool accepted = false;
    char chosen[1024] = { 0 };
    if (!ctxmenu_picker_poll(page->picker, &accepted, chosen, sizeof chosen)) {
        if (ui) cui_request_wakeup(ui, 0.05f);
        return;
    }

    ctxmenu_browse_slot slot = page->picker_slot;
    int sub_idx = page->picker_subitem_idx;
    ctxmenu_picker_release(page->picker);
    page->picker = NULL;
    page->picker_slot = CTXMENU_BROWSE_NONE;
    page->picker_subitem_idx = -1;

    if (!accepted || !chosen[0]) {
        if (ui) cui_request_redraw(ui);
        return;
    }

    switch (slot) {
    case CTXMENU_BROWSE_VERB_EXE:
        if (page->add_verb_open) {
            snprintf(page->add_verb_exe, sizeof page->add_verb_exe, "%s", chosen);
            if (!page->add_verb_icon[0]) {
                snprintf(page->add_verb_icon, sizeof page->add_verb_icon, "%s", chosen);
            }
            fill_stem_from_path(chosen, "Open with ", page->add_verb_name, sizeof page->add_verb_name);
        }
        break;
    case CTXMENU_BROWSE_VERB_ICON:
        if (page->add_verb_open) {
            snprintf(page->add_verb_icon, sizeof page->add_verb_icon, "%s", chosen);
        }
        break;
    case CTXMENU_BROWSE_SUBITEM_FORM_EXE:
        if (page->add_verb_open && sub_idx >= 0 && sub_idx < page->add_subitem_count) {
            ctxmenu_subitem_form *sf = &page->add_subitems[sub_idx];
            snprintf(sf->exe, sizeof sf->exe, "%s", chosen);
            if (!sf->icon[0]) snprintf(sf->icon, sizeof sf->icon, "%s", chosen);
            fill_stem_from_path(chosen, "", sf->label, sizeof sf->label);
        }
        break;
    case CTXMENU_BROWSE_ADD_SUBITEM_EXE:
        if (page->add_subitem_open) {
            snprintf(page->add_subitem_exe, sizeof page->add_subitem_exe, "%s", chosen);
            if (!page->add_subitem_icon[0]) {
                snprintf(page->add_subitem_icon, sizeof page->add_subitem_icon, "%s", chosen);
            }
            fill_stem_from_path(chosen, "", page->add_subitem_label, sizeof page->add_subitem_label);
        }
        break;
    case CTXMENU_BROWSE_SENDTO_FILE:
        if (page->add_sendto_open) {
            snprintf(page->add_sendto_target, sizeof page->add_sendto_target, "%s", chosen);
            fill_stem_from_path(chosen, "", page->add_sendto_name, sizeof page->add_sendto_name);
        }
        break;
    case CTXMENU_BROWSE_SENDTO_FOLDER:
        if (page->add_sendto_open) {
            snprintf(page->add_sendto_target, sizeof page->add_sendto_target, "%s", chosen);
            if (!page->add_sendto_name[0]) {
                const char *slash = strrchr(chosen, '\\');
                snprintf(page->add_sendto_name, sizeof page->add_sendto_name, "%s",
                         (slash && slash[1]) ? slash + 1 : chosen);
            }
        }
        break;
    default:
        break;
    }

    if (ui) cui_request_redraw(ui);
}

/* ---------------- Service Synchronization ---------------- */

static void sync_service_state(ctxmenu_page_state *page, cui_ctx *ui, app_chrome *chrome,
                               bool start_if_needed) {
    if (!page) return;
    poll_async_browse(page, ui);
    if (!page->service) return;

    if (start_if_needed && !page->initial_scan_started && !page->screenshot_mode) {
        page->initial_scan_started = true;
        ctxmenu_service_request_scan_all(page->service);
    }

    ctxmenu_service_get_status(page->service, &page->status);

    if (page->status.verbs_gen != page->synced_verbs_gen) {
        page->synced_verbs_gen = page->status.verbs_gen;
        ctxmenu_service_copy_verbs(page->service, &page->verbs);
        ctxmenu_service_copy_subitems(page->service, &page->subitems);
    }
    if (page->status.exts_gen != page->synced_exts_gen) {
        page->synced_exts_gen = page->status.exts_gen;
        ctxmenu_service_copy_exts(page->service, &page->exts);
    }
    if (page->status.sendto_gen != page->synced_sendto_gen) {
        page->synced_sendto_gen = page->status.sendto_gen;
        ctxmenu_service_copy_sendto(page->service, &page->sendto);
    }
    if (page->status.shellnew_gen != page->synced_shellnew_gen) {
        page->synced_shellnew_gen = page->status.shellnew_gen;
        ctxmenu_service_copy_shellnew(page->service, &page->shellnew);
    }

    ctxmenu_event ev;
    while (ctxmenu_service_pop_event(page->service, &ev)) {
        if (chrome && ui) {
            cui_tone tone = (ev.level == CTXMENU_EVENT_OK)   ? CUI_TONE_SUCCESS
                          : (ev.level == CTXMENU_EVENT_WARN) ? CUI_TONE_WARNING
                                                             : CUI_TONE_DANGER;
            app_chrome_notify(chrome, ui, ev.message, tone);
        }
    }

    if (ui && ctxmenu_service_is_busy(page->service)) {
        cui_request_wakeup(ui, 0.08f);
    }
}

/* ---------------- Lifecycle ---------------- */

void ctxmenu_page_init(ctxmenu_page_state *page, bool screenshot_mode, const char *settings_dir) {
    if (!page) return;
    memset(page, 0, sizeof *page);
    page->screenshot_mode = screenshot_mode;
    page->active_tab = CTXMENU_TAB_VERBS;

    page->verbs_sort.column = 0;
    page->verbs_sort.descending = false;
    page->exts_sort.column = 0;
    page->exts_sort.descending = false;
    page->sendto_sort.column = 0;
    page->sendto_sort.descending = false;
    page->newmenu_sort.column = 0;
    page->newmenu_sort.descending = false;

    ctxmenu_verb_list_init(&page->verbs);
    ctxmenu_subitem_list_init(&page->subitems);
    ctxmenu_ext_list_init(&page->exts);
    ctxmenu_sendto_list_init(&page->sendto);
    ctxmenu_shellnew_list_init(&page->shellnew);

    page->service = ctxmenu_service_create(settings_dir);
    if (page->service) {
        ctxmenu_service_get_status(page->service, &page->status);
    }
}

void ctxmenu_page_shutdown(ctxmenu_page_state *page) {
    if (!page) return;
    cancel_async_browse(page);
    if (page->service) {
        ctxmenu_service_destroy(page->service);
        page->service = NULL;
    }
    ctxmenu_verb_list_free(&page->verbs);
    ctxmenu_subitem_list_free(&page->subitems);
    ctxmenu_ext_list_free(&page->exts);
    ctxmenu_sendto_list_free(&page->sendto);
    ctxmenu_shellnew_list_free(&page->shellnew);
    free(page->view_indices);
    memset(page, 0, sizeof *page);
}

void ctxmenu_page_tick_background(ctxmenu_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    sync_service_state(page, ui, chrome, false);
}

void ctxmenu_page_focus_search(ctxmenu_page_state *page) {
    if (page) page->focus_search_pending = true;
}

const char *ctxmenu_page_sidebar_badge(ctxmenu_page_state *page) {
    if (!page) return NULL;
    size_t pending = page->status.queued_actions + (page->status.action_busy ? 1 : 0);
    if (pending > 0) {
        snprintf(page->badge_buf, sizeof page->badge_buf, "%zu", pending);
        return page->badge_buf;
    }
    return NULL;
}

void ctxmenu_page_trigger_export(ctxmenu_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    if (!page || !ui) return;
    char path[4096] = { 0 };
    if (!cui_app_file_dialog(NULL, &(cui_file_dialog_opts){
            .kind = CUI_FILE_SAVE,
            .title = "Export Context Menu Snapshot",
            .filter_name = "JSON",
            .filter = "json",
            .default_name = "winkit-context-menu.json",
        }, path, sizeof path)) {
        return;
    }
    char *json = ctxmenu_export_snapshot_json(page->status.classic_menu_enabled,
                                              &page->verbs, &page->subitems, &page->exts,
                                              &page->sendto, &page->shellnew);
    bool ok = json && ctxmenu_service_write_utf8_file(path, json);
    free(json);
    if (chrome) {
        app_chrome_notify(chrome, ui,
                          ok ? "Exported Context Menu snapshot."
                             : "Could not export snapshot file.",
                          ok ? CUI_TONE_SUCCESS : CUI_TONE_DANGER);
    }
}

/* ---------------- Sorting Comparators ---------------- */

typedef struct {
    const ctxmenu_verb_list *verbs;
    const ctxmenu_ext_list *exts;
    const ctxmenu_sendto_list *sendto;
    const ctxmenu_shellnew_list *shellnew;
    int col;
    bool desc;
} sort_ctx;

static sort_ctx g_sort;

static int cmp_verb_idx(const void *pa, const void *pb) {
    int ia = *(const int *)pa;
    int ib = *(const int *)pb;
    const ctxmenu_verb_item *a = &g_sort.verbs->items[ia];
    const ctxmenu_verb_item *b = &g_sort.verbs->items[ib];
    int cmp = 0;
    switch (g_sort.col) {
    case 0: cmp = winkit_str_cmp_ci(a->display_name, b->display_name); break;
    case 1: cmp = (int)a->target - (int)b->target; break;
    case 2: cmp = winkit_str_cmp_ci(a->command, b->command); break;
    case 3: cmp = (a->enabled == b->enabled) ? 0 : (a->enabled ? -1 : 1); break;
    default: cmp = winkit_str_cmp_ci(a->display_name, b->display_name); break;
    }
    if (cmp == 0) cmp = winkit_str_cmp_ci(a->display_name, b->display_name);
    if (cmp == 0) cmp = ia - ib;
    return g_sort.desc ? -cmp : cmp;
}

static int cmp_ext_idx(const void *pa, const void *pb) {
    int ia = *(const int *)pa;
    int ib = *(const int *)pb;
    const ctxmenu_ext_item *a = &g_sort.exts->items[ia];
    const ctxmenu_ext_item *b = &g_sort.exts->items[ib];
    int cmp = 0;
    switch (g_sort.col) {
    case 0: cmp = winkit_str_cmp_ci(a->name, b->name); break;
    case 1: cmp = (int)a->kind - (int)b->kind; break;
    case 2: cmp = (a->targets_mask < b->targets_mask) ? -1 : (a->targets_mask > b->targets_mask ? 1 : 0); break;
    case 3: cmp = (a->enabled == b->enabled) ? 0 : (a->enabled ? -1 : 1); break;
    default: cmp = winkit_str_cmp_ci(a->name, b->name); break;
    }
    if (cmp == 0) cmp = winkit_str_cmp_ci(a->name, b->name);
    if (cmp == 0) cmp = ia - ib;
    return g_sort.desc ? -cmp : cmp;
}

static int cmp_sendto_idx(const void *pa, const void *pb) {
    int ia = *(const int *)pa;
    int ib = *(const int *)pb;
    const ctxmenu_sendto_item *a = &g_sort.sendto->items[ia];
    const ctxmenu_sendto_item *b = &g_sort.sendto->items[ib];
    int cmp = 0;
    switch (g_sort.col) {
    case 0: cmp = winkit_str_cmp_ci(a->display_name, b->display_name); break;
    case 1: cmp = winkit_str_cmp_ci(a->target_path, b->target_path); break;
    case 2: cmp = (a->enabled == b->enabled) ? 0 : (a->enabled ? -1 : 1); break;
    default: cmp = winkit_str_cmp_ci(a->display_name, b->display_name); break;
    }
    if (cmp == 0) cmp = winkit_str_cmp_ci(a->display_name, b->display_name);
    if (cmp == 0) cmp = ia - ib;
    return g_sort.desc ? -cmp : cmp;
}

static int cmp_shellnew_idx(const void *pa, const void *pb) {
    int ia = *(const int *)pa;
    int ib = *(const int *)pb;
    const ctxmenu_shellnew_item *a = &g_sort.shellnew->items[ia];
    const ctxmenu_shellnew_item *b = &g_sort.shellnew->items[ib];
    int cmp = 0;
    switch (g_sort.col) {
    case 0: cmp = winkit_str_cmp_ci(a->display_name, b->display_name); break;
    case 1: cmp = winkit_str_cmp_ci(a->extension, b->extension); break;
    case 2: cmp = winkit_str_cmp_ci(a->handler_kind, b->handler_kind); break;
    case 3: cmp = (a->enabled == b->enabled) ? 0 : (a->enabled ? -1 : 1); break;
    default: cmp = winkit_str_cmp_ci(a->extension, b->extension); break;
    }
    if (cmp == 0) cmp = winkit_str_cmp_ci(a->extension, b->extension);
    if (cmp == 0) cmp = ia - ib;
    return g_sort.desc ? -cmp : cmp;
}

/* ---------------- Style & Explorer Strip ---------------- */

static void draw_style_and_explorer_strip(ctxmenu_page_state *page, cui_ctx *ui, bool narrow) {
    if (!page->status.is_windows11 && !page->status.explorer_restart_recommended) return;

    cui_row(ui, .width = CUI_FILL, .pad_x = 12, .pad_y = 7, .gap = 10, .radius = 8,
            .bg = CUI_COLOR_SURFACE_MUTED, .border = 1,
            .border_color = page->status.explorer_restart_recommended
                ? CUI_COLOR_WARNING : CUI_COLOR_BORDER_SUBTLE,
            .align = CUI_ALIGN_CENTER, .wrap = true) {
        if (page->status.is_windows11) {
            cui_icon(ui, CUI_ICON_MENU, 15, CUI_COLOR_TEXT_SECONDARY);
            cui_text(ui, "Windows 11 Menu Style", .font = CUI_FONT_MEDIUM, .size = 12);
            cui_badge(ui, page->status.classic_menu_enabled ? "Classic Full" : "Modern",
                      .tone = page->status.classic_menu_enabled ? CUI_TONE_TEAL : CUI_TONE_NEUTRAL,
                      .size = CUI_SIZE_SM);
            bool classic_val = page->status.classic_menu_enabled;
            if (cui_switch(ui, "Use classic full context menu", &classic_val)) {
                ctxmenu_service_set_classic_menu(page->service, classic_val);
            }
        } else {
            cui_icon(ui, CUI_ICON_INFO, 15, CUI_COLOR_WARNING);
            cui_text(ui, "Restart Windows Explorer so context menu changes take effect immediately.",
                     .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
        }

        if (!narrow) cui_spacer(ui);

        if (page->status.explorer_restart_recommended) {
            if (cui_button(ui, "Restart Explorer", .icon = CUI_ICON_REFRESH_CW,
                           .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM,
                           .tooltip = "Restart explorer.exe to apply pending context menu changes")) {
                ctxmenu_service_restart_explorer(page->service);
            }
        } else if (page->status.is_windows11) {
            if (cui_button(ui, "Restart Explorer", .icon = CUI_ICON_REFRESH_CW,
                           .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                           .tooltip = "Restart explorer.exe to reload shell context menus")) {
                ctxmenu_service_restart_explorer(page->service);
            }
        }
    }
}

/* ---------------- Tab 0: Shell Verbs ---------------- */

static void draw_verbs_tab(ctxmenu_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    (void)narrow;
    size_t enabled_cnt = 0, disabled_cnt = 0, shift_cnt = 0, missing_cnt = 0;
    size_t hklm_cnt = 0, prog_cnt = 0;
    for (size_t i = 0; i < page->verbs.count; ++i) {
        const ctxmenu_verb_item *v = &page->verbs.items[i];
        if (v->programmatic_only) prog_cnt++;
        if (v->programmatic_only && !page->verbs_show_programmatic) continue;
        if (v->enabled) enabled_cnt++; else disabled_cnt++;
        if (v->extended_shift) shift_cnt++;
        if (v->target_missing) missing_cnt++;
        if (v->needs_admin) hklm_cnt++;
    }

    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
        char buf[64];
        snprintf(buf, sizeof buf, "%zu Enabled", enabled_cnt);
        cui_badge(ui, buf, .tone = CUI_TONE_SUCCESS, .dot = true, .size = CUI_SIZE_SM);
        snprintf(buf, sizeof buf, "%zu Disabled", disabled_cnt);
        cui_badge(ui, buf, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
        if (shift_cnt > 0) {
            snprintf(buf, sizeof buf, "%zu Shift+Click", shift_cnt);
            cui_badge(ui, buf, .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
        }
        if (missing_cnt > 0) {
            snprintf(buf, sizeof buf, "%zu Missing Target%s", missing_cnt, missing_cnt == 1 ? "" : "s");
            cui_badge(ui, buf, .tone = CUI_TONE_WARNING, .icon = CUI_ICON_TRIANGLE_ALERT,
                      .size = CUI_SIZE_SM);
        }
        cui_spacer(ui);
        if (page->status.verbs_loaded && cui_viewport_size(ui).x >= 1060.0f) {
            cui_muted(ui, "Disabling uses reversible LegacyDisable without deleting keys");
        }
    }

    if (!page->status.is_admin && hklm_cnt > 0) {
        draw_admin_notice(page, ui, chrome,
                          "System-wide (HKLM) shell verbs require Administrator privileges to toggle or delete. You can still add Current User (HKCU) entries.");
    }

    /* Filter bar */
    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
        cui_box(ui, .width = CUI_FILL, .min_width = 150.0f) {
            draw_search_input(page, ui, "ctx-verbs-search",
                              page->verbs_filter, sizeof page->verbs_filter,
                              "Filter shell verbs, commands, or publishers…");
        }
        static const char *const st_items[] = { "All", "Enabled", "Disabled" };
        cui_segmented(ui, "ctx-verbs-status", st_items, 3,
                      &page->verbs_status_filter, .size = CUI_SIZE_SM);

        static const char *const tgt_items[] = {
            "All Contexts", "Files (*)", "Files & Folders", "Folders",
            "Folder BG", "Desktop BG", "Drives", "All Folders"
        };
        cui_select(ui, "ctx-verbs-target", tgt_items, 8,
                   &page->verbs_target_filter, .width = CUI_PX(140));

        cui_chip(ui, "Third-Party", &page->verbs_third_party_only, .icon = CUI_ICON_FILTER);

        if (prog_cnt > 0) {
            char hbuf[40];
            snprintf(hbuf, sizeof hbuf, "System Hidden (%zu)", prog_cnt);
            cui_chip(ui, hbuf, &page->verbs_show_programmatic, .icon = CUI_ICON_EYE);
        }
    }

    if (page->status.verbs_busy && !page->status.verbs_loaded) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 10,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_spinner(ui, 24);
            cui_secondary(ui, "Scanning Windows right-click shell verbs…");
        }
        return;
    }

    if (!ensure_view_scratch(page, page->verbs.count)) return;
    size_t view_count = 0;
    for (size_t i = 0; i < page->verbs.count; ++i) {
        const ctxmenu_verb_item *v = &page->verbs.items[i];
        if (v->programmatic_only && !page->verbs_show_programmatic) continue;
        if (page->verbs_status_filter == 1 && !v->enabled) continue;
        if (page->verbs_status_filter == 2 && v->enabled) continue;
        if (page->verbs_target_filter > 0 && (int)v->target != (page->verbs_target_filter - 1)) continue;
        if (page->verbs_third_party_only && v->is_microsoft) continue;
        if (!winkit_str_contains_ci(v->display_name, page->verbs_filter) &&
            !winkit_str_contains_ci(v->key_name, page->verbs_filter) &&
            !winkit_str_contains_ci(v->command, page->verbs_filter) &&
            !winkit_str_contains_ci(v->publisher, page->verbs_filter) &&
            !winkit_str_contains_ci(ctxmenu_target_label(v->target), page->verbs_filter) &&
            !winkit_str_contains_ci(v->reg_path, page->verbs_filter)) {
            continue;
        }
        page->view_indices[view_count++] = (int)i;
    }

    if (view_count > 1) {
        g_sort.verbs = &page->verbs;
        g_sort.col = page->verbs_sort.column;
        g_sort.desc = page->verbs_sort.descending;
        qsort(page->view_indices, view_count, sizeof(int), cmp_verb_idx);
    }

    if (view_count == 0) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            if (page->verbs.count == 0) {
                if (cui_empty_state(ui, "No shell verbs found",
                                    .icon = CUI_ICON_TERMINAL,
                                    .description = "Add a custom right-click menu action for files, folders, or the desktop.",
                                    .action = "Add Entry")) {
                    open_add_verb_dialog(page, 0);
                }
            } else {
                cui_empty_state(ui, "No matching shell verbs",
                                .icon = CUI_ICON_FILTER,
                                .description = "Clear the search or adjust status and context filters.");
            }
        }
        return;
    }

    static const cui_grid_column cols[] = {
        { "Menu Item", 215, CUI_TEXT_LEFT, true,  false, 0 },
        { "Context",   154, CUI_TEXT_LEFT, true,  false, 2 },
        { "Command",   204, CUI_TEXT_LEFT, true,  false, 3 },
        { "Status",    160, CUI_TEXT_LEFT, true,  false, 1 },
        { "Actions",   108, CUI_TEXT_END,  false, true,  0 },
    };

    int first = 0, last = 0;
    if (cui_data_grid_begin(ui, "ctx-verbs-grid", cols, 5, (int)view_count, &first, &last,
                            .height = CUI_FILL, .row_height = 46, .striped = true,
                            .sort = &page->verbs_sort)) {
        for (int r = first; r < last; ++r) {
            const ctxmenu_verb_item *v = &page->verbs.items[page->view_indices[r]];
            bool clicked_row = cui_data_grid_row(ui, r);
            bool row_action = false;

            /* Col 0: Menu Item */
            cui_data_grid_cell(ui);
            cui_icon(ui,
                     v->target_missing ? CUI_ICON_TRIANGLE_ALERT
                     : v->has_subcommands ? CUI_ICON_LIST
                     : CUI_ICON_TERMINAL,
                     15,
                     v->target_missing ? CUI_COLOR_WARNING : CUI_COLOR_TEXT_SECONDARY);
            cui_column(ui, .width = CUI_FILL, .gap = 1) {
                cui_text(ui, v->display_name, .font = CUI_FONT_MEDIUM, .size = 12,
                         .nowrap = true, .width = CUI_FILL);
                const char *sub = v->publisher[0] ? v->publisher : v->key_name;
                cui_text(ui, sub, .size = 11, .color = CUI_COLOR_TEXT_MUTED,
                         .nowrap = true, .width = CUI_FILL);
            }

            /* Col 1: Context */
            cui_data_grid_cell(ui);
            cui_badge(ui, ctxmenu_target_short_label(v->target),
                      .icon = v->needs_admin ? CUI_ICON_SHIELD : NULL,
                      .tone = v->needs_admin ? CUI_TONE_INFO : CUI_TONE_TEAL,
                      .size = CUI_SIZE_SM);

            /* Col 2: Command */
            cui_data_grid_cell(ui);
            cui_text(ui, v->command[0] ? v->command : "—",
                     .font = CUI_FONT_MONO, .size = 11,
                     .color = v->target_missing ? CUI_COLOR_WARNING : CUI_COLOR_TEXT_SECONDARY,
                     .nowrap = true, .width = CUI_FILL);

            /* Col 3: Status + Inline Toggle */
            cui_data_grid_cell(ui);
            cui_push_id(ui, v->id);
            bool sw_val = v->enabled;
            bool blocked_admin = v->needs_admin && !page->status.is_admin;
            if (cui_switch(ui, "##toggle", &sw_val, .disabled = blocked_admin)) {
                row_action = true;
                ctxmenu_service_set_verb_enabled(page->service, v, sw_val);
            }
            if (blocked_admin) {
                cui_tooltip(ui, "Requires Administrator privileges (HKLM)");
            }
            if (v->target_missing) {
                cui_badge(ui, "Missing", .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
            } else if (!v->enabled) {
                cui_badge(ui, "Disabled", .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
            } else if (v->extended_shift) {
                cui_badge(ui, "Shift+Click", .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
            } else {
                cui_badge(ui, "Active", .tone = CUI_TONE_SUCCESS, .size = CUI_SIZE_SM);
            }
            cui_pop_id(ui);

            /* Col 4: Actions */
            cui_data_grid_cell(ui);
            cui_push_id(ui, v->id);
            if (cui_icon_button(ui, CUI_ICON_INFO, .size = CUI_SIZE_SM,
                                .tooltip = "Inspect verb details")) {
                row_action = true;
                open_inspect(page, CTXMENU_INSPECT_VERB, v->id);
            }
            if (!v->is_protected) {
                if (blocked_admin) {
                    cui_icon_button(ui, CUI_ICON_TRASH_2, .size = CUI_SIZE_SM, .disabled = true,
                                    .tooltip = "Requires Administrator privileges");
                } else {
                    if (cui_confirm_button(ui, CUI_ICON_TRASH_2,
                                           .confirm_label = "Delete",
                                           .variant = CUI_BUTTON_GHOST,
                                           .size = CUI_SIZE_SM)) {
                        row_action = true;
                        ctxmenu_service_delete_verb(page->service, v);
                    }
                    cui_tooltip(ui, "Delete registry verb key");
                }
            } else {
                cui_icon_button(ui, CUI_ICON_LOCK, .size = CUI_SIZE_SM, .disabled = true,
                                .tooltip = "Protected system verb");
            }
            cui_pop_id(ui);

            if (clicked_row && !row_action) {
                open_inspect(page, CTXMENU_INSPECT_VERB, v->id);
            }
        }
        cui_data_grid_end(ui);
    }
}

/* ---------------- Tab 1: Shell Extensions ---------------- */

static void draw_exts_tab(ctxmenu_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    (void)narrow;
    size_t active_cnt = 0, blocked_cnt = 0, win11_cnt = 0, missing_cnt = 0, hklm_blk_cnt = 0;
    for (size_t i = 0; i < page->exts.count; ++i) {
        const ctxmenu_ext_item *e = &page->exts.items[i];
        if (e->enabled) active_cnt++; else blocked_cnt++;
        if (e->kind == CTXMENU_EXT_WIN11_PACKAGED) win11_cnt++;
        if (e->dll_missing) missing_cnt++;
        if (ext_unblock_needs_admin(e)) hklm_blk_cnt++;
    }

    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
        char buf[64];
        snprintf(buf, sizeof buf, "%zu Active", active_cnt);
        cui_badge(ui, buf, .tone = CUI_TONE_SUCCESS, .dot = true, .size = CUI_SIZE_SM);
        snprintf(buf, sizeof buf, "%zu Blocked", blocked_cnt);
        cui_badge(ui, buf, .tone = blocked_cnt ? CUI_TONE_WARNING : CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
        if (win11_cnt > 0) {
            snprintf(buf, sizeof buf, "%zu Win11 Packaged", win11_cnt);
            cui_badge(ui, buf, .tone = CUI_TONE_VIOLET, .size = CUI_SIZE_SM);
        }
        if (missing_cnt > 0) {
            snprintf(buf, sizeof buf, "%zu Missing DLL", missing_cnt);
            cui_badge(ui, buf, .tone = CUI_TONE_WARNING, .icon = CUI_ICON_TRIANGLE_ALERT,
                      .size = CUI_SIZE_SM);
        }
        cui_spacer(ui);
        if (page->status.exts_loaded && cui_viewport_size(ui).x >= 1080.0f) {
            cui_muted(ui, "Blocks safely via HKCU Shell Extensions\\Blocked (no Admin required)");
        }
    }

    if (!page->status.is_admin && hklm_blk_cnt > 0) {
        draw_admin_notice(page, ui, chrome,
                          "One or more extensions are blocked machine-wide (HKLM). Restart as Administrator to unblock them.");
    }

    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
        cui_box(ui, .width = CUI_FILL, .min_width = 150.0f) {
            draw_search_input(page, ui, "ctx-exts-search",
                              page->exts_filter, sizeof page->exts_filter,
                              "Filter extensions, CLSIDs, DLLs, or publishers…");
        }
        static const char *const st_items[] = { "All", "Active", "Blocked" };
        cui_segmented(ui, "ctx-exts-status", st_items, 3,
                      &page->exts_status_filter, .size = CUI_SIZE_SM);

        static const char *const kind_items[] = {
            "All Types", "Classic COM", "Win11 Packaged", "Blocked Policy"
        };
        cui_select(ui, "ctx-exts-kind", kind_items, 4,
                   &page->exts_kind_filter, .width = CUI_PX(146));

        cui_chip(ui, "Third-Party", &page->exts_third_party_only, .icon = CUI_ICON_FILTER);
    }

    if (page->status.exts_busy && !page->status.exts_loaded) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 10,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_spinner(ui, 24);
            cui_secondary(ui, "Scanning COM context menu handlers and Windows 11 packaged extensions…");
        }
        return;
    }

    if (!ensure_view_scratch(page, page->exts.count)) return;
    size_t view_count = 0;
    for (size_t i = 0; i < page->exts.count; ++i) {
        const ctxmenu_ext_item *e = &page->exts.items[i];
        if (page->exts_status_filter == 1 && !e->enabled) continue;
        if (page->exts_status_filter == 2 && e->enabled) continue;
        if (page->exts_kind_filter == 1 && e->kind != CTXMENU_EXT_CLASSIC_COM) continue;
        if (page->exts_kind_filter == 2 && e->kind != CTXMENU_EXT_WIN11_PACKAGED) continue;
        if (page->exts_kind_filter == 3 && e->kind != CTXMENU_EXT_BLOCKED_ONLY) continue;
        if (page->exts_third_party_only && e->is_microsoft) continue;

        char tgts[192];
        ctxmenu_format_targets_mask(e->targets_mask, e->custom_types, tgts, sizeof tgts);
        if (!winkit_str_contains_ci(e->name, page->exts_filter) &&
            !winkit_str_contains_ci(e->clsid, page->exts_filter) &&
            !winkit_str_contains_ci(e->dll_path, page->exts_filter) &&
            !winkit_str_contains_ci(e->publisher, page->exts_filter) &&
            !winkit_str_contains_ci(e->description, page->exts_filter) &&
            !winkit_str_contains_ci(e->package_name, page->exts_filter) &&
            !winkit_str_contains_ci(e->key_names, page->exts_filter) &&
            !winkit_str_contains_ci(tgts, page->exts_filter)) {
            continue;
        }
        page->view_indices[view_count++] = (int)i;
    }

    if (view_count > 1) {
        g_sort.exts = &page->exts;
        g_sort.col = page->exts_sort.column;
        g_sort.desc = page->exts_sort.descending;
        qsort(page->view_indices, view_count, sizeof(int), cmp_ext_idx);
    }

    if (view_count == 0) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_empty_state(ui, "No matching shell extensions",
                            .icon = CUI_ICON_LAYERS,
                            .description = "Clear the search or adjust status and type filters.");
        }
        return;
    }

    static const cui_grid_column cols[] = {
        { "Extension",  215, CUI_TEXT_LEFT, true,  false, 0 },
        { "Type",       132, CUI_TEXT_LEFT, true,  false, 2 },
        { "Applies To", 172, CUI_TEXT_LEFT, true,  false, 3 },
        { "Status",     186, CUI_TEXT_LEFT, true,  false, 1 },
        { "Actions",     96, CUI_TEXT_END,  false, true,  0 },
    };

    int first = 0, last = 0;
    if (cui_data_grid_begin(ui, "ctx-exts-grid", cols, 5, (int)view_count, &first, &last,
                            .height = CUI_FILL, .row_height = 46, .striped = true,
                            .sort = &page->exts_sort)) {
        for (int r = first; r < last; ++r) {
            const ctxmenu_ext_item *e = &page->exts.items[page->view_indices[r]];
            bool clicked_row = cui_data_grid_row(ui, r);
            bool row_action = false;

            /* Col 0: Extension */
            cui_data_grid_cell(ui);
            cui_icon(ui,
                     e->dll_missing ? CUI_ICON_TRIANGLE_ALERT
                     : e->kind == CTXMENU_EXT_WIN11_PACKAGED ? CUI_ICON_PACKAGE
                     : CUI_ICON_LAYERS,
                     15,
                     e->dll_missing ? CUI_COLOR_WARNING : CUI_COLOR_TEXT_SECONDARY);
            cui_column(ui, .width = CUI_FILL, .gap = 1) {
                cui_text(ui, e->name, .font = CUI_FONT_MEDIUM, .size = 12,
                         .nowrap = true, .width = CUI_FILL);
                const char *sub = e->publisher[0] ? e->publisher
                                : (e->description[0] ? e->description : e->clsid);
                cui_text(ui, sub, .size = 11, .color = CUI_COLOR_TEXT_MUTED,
                         .nowrap = true, .width = CUI_FILL);
            }

            /* Col 1: Kind */
            cui_data_grid_cell(ui);
            cui_badge(ui, ctxmenu_ext_kind_label(e->kind),
                      .tone = e->kind == CTXMENU_EXT_WIN11_PACKAGED ? CUI_TONE_VIOLET
                            : e->kind == CTXMENU_EXT_BLOCKED_ONLY ? CUI_TONE_WARNING
                            : CUI_TONE_NEUTRAL,
                      .size = CUI_SIZE_SM);

            /* Col 2: Applies To */
            cui_data_grid_cell(ui);
            char tgts[192];
            ctxmenu_format_targets_mask(e->targets_mask, e->custom_types, tgts, sizeof tgts);
            cui_text(ui, tgts, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY,
                     .nowrap = true, .width = CUI_FILL);

            /* Col 3: Status + Toggle */
            cui_data_grid_cell(ui);
            cui_push_id(ui, e->id);
            bool sw_val = e->enabled;
            bool blocked_admin = ext_unblock_needs_admin(e) && !page->status.is_admin;
            if (cui_switch(ui, "##toggle", &sw_val, .disabled = blocked_admin)) {
                row_action = true;
                ctxmenu_service_set_ext_enabled(page->service, e, sw_val);
            }
            if (blocked_admin) {
                cui_tooltip(ui, "Blocked machine-wide (HKLM) — Restart as Administrator to unblock");
            }
            if (e->enabled) {
                cui_badge(ui, e->is_core_shell ? "Core" : "Active",
                          .tone = e->is_core_shell ? CUI_TONE_INFO : CUI_TONE_SUCCESS,
                          .size = CUI_SIZE_SM);
            } else if (e->blocked_hklm) {
                cui_badge(ui, "HKLM Block", .icon = CUI_ICON_SHIELD,
                          .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
            } else if (e->blocked_hkcu) {
                cui_badge(ui, "Blocked", .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
            } else {
                cui_badge(ui, "Disabled (-)", .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
            }
            cui_pop_id(ui);

            /* Col 4: Actions */
            cui_data_grid_cell(ui);
            cui_push_id(ui, e->id);
            if (cui_icon_button(ui, CUI_ICON_INFO, .size = CUI_SIZE_SM,
                                .tooltip = "Inspect extension & CLSID")) {
                row_action = true;
                open_inspect(page, CTXMENU_INSPECT_EXT, e->id);
            }
            if (e->dll_path[0] && !e->dll_missing) {
                if (cui_icon_button(ui, CUI_ICON_FOLDER_OPEN, .size = CUI_SIZE_SM,
                                    .tooltip = "Reveal DLL in Explorer")) {
                    row_action = true;
                    ctxmenu_service_reveal_in_explorer(e->dll_path);
                }
            }
            cui_pop_id(ui);

            if (clicked_row && !row_action) {
                open_inspect(page, CTXMENU_INSPECT_EXT, e->id);
            }
        }
        cui_data_grid_end(ui);
    }
}

/* ---------------- Tab 2: Send To ---------------- */

static void draw_sendto_tab(ctxmenu_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    (void)chrome; (void)narrow;
    size_t enabled_cnt = 0, disabled_cnt = 0, missing_cnt = 0;
    for (size_t i = 0; i < page->sendto.count; ++i) {
        const ctxmenu_sendto_item *s = &page->sendto.items[i];
        if (s->enabled) enabled_cnt++; else disabled_cnt++;
        if (s->target_missing) missing_cnt++;
    }

    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
        char buf[64];
        snprintf(buf, sizeof buf, "%zu Active", enabled_cnt);
        cui_badge(ui, buf, .tone = CUI_TONE_SUCCESS, .dot = true, .size = CUI_SIZE_SM);
        snprintf(buf, sizeof buf, "%zu Disabled", disabled_cnt);
        cui_badge(ui, buf, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
        if (missing_cnt > 0) {
            snprintf(buf, sizeof buf, "%zu Broken Shortcut%s", missing_cnt, missing_cnt == 1 ? "" : "s");
            cui_badge(ui, buf, .tone = CUI_TONE_WARNING, .icon = CUI_ICON_TRIANGLE_ALERT,
                      .size = CUI_SIZE_SM);
        }
        cui_spacer(ui);
        if (page->status.sendto_loaded && cui_viewport_size(ui).x >= 1040.0f) {
            cui_muted(ui, "Per-user shell:sendto — changes apply immediately without Admin");
        }
    }

    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
        cui_box(ui, .width = CUI_FILL, .min_width = 150.0f) {
            draw_search_input(page, ui, "ctx-sendto-search",
                              page->sendto_filter, sizeof page->sendto_filter,
                              "Filter Send To destinations…");
        }
        static const char *const st_items[] = { "All", "Enabled", "Disabled" };
        cui_segmented(ui, "ctx-sendto-status", st_items, 3,
                      &page->sendto_status_filter, .size = CUI_SIZE_SM);

        cui_chip(ui, "Custom Only", &page->sendto_custom_only, .icon = CUI_ICON_FILTER);
    }

    if (page->status.sendto_busy && !page->status.sendto_loaded) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 10,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_spinner(ui, 24);
            cui_secondary(ui, "Scanning Windows Send To folder…");
        }
        return;
    }

    if (!ensure_view_scratch(page, page->sendto.count)) return;
    size_t view_count = 0;
    for (size_t i = 0; i < page->sendto.count; ++i) {
        const ctxmenu_sendto_item *s = &page->sendto.items[i];
        if (page->sendto_status_filter == 1 && !s->enabled) continue;
        if (page->sendto_status_filter == 2 && s->enabled) continue;
        if (page->sendto_custom_only && s->is_builtin) continue;
        if (!winkit_str_contains_ci(s->display_name, page->sendto_filter) &&
            !winkit_str_contains_ci(s->file_name, page->sendto_filter) &&
            !winkit_str_contains_ci(s->target_path, page->sendto_filter) &&
            !winkit_str_contains_ci(s->publisher, page->sendto_filter)) {
            continue;
        }
        page->view_indices[view_count++] = (int)i;
    }

    if (view_count > 1) {
        g_sort.sendto = &page->sendto;
        g_sort.col = page->sendto_sort.column;
        g_sort.desc = page->sendto_sort.descending;
        qsort(page->view_indices, view_count, sizeof(int), cmp_sendto_idx);
    }

    if (view_count == 0) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            if (page->sendto.count == 0) {
                if (cui_empty_state(ui, "No Send To destinations found",
                                    .icon = CUI_ICON_SEND,
                                    .description = "Add an app or folder shortcut to the right-click Send To submenu.",
                                    .action = "Add Shortcut")) {
                    open_add_sendto_dialog(page);
                }
            } else {
                cui_empty_state(ui, "No matching Send To items",
                                .icon = CUI_ICON_FILTER,
                                .description = "Clear the search or adjust status filters.");
            }
        }
        return;
    }

    static const cui_grid_column cols[] = {
        { "Destination", 220, CUI_TEXT_LEFT, true,  false, 0 },
        { "Target",      260, CUI_TEXT_LEFT, true,  false, 2 },
        { "Status",      155, CUI_TEXT_LEFT, true,  false, 1 },
        { "Actions",     116, CUI_TEXT_END,  false, true,  0 },
    };

    int first = 0, last = 0;
    if (cui_data_grid_begin(ui, "ctx-sendto-grid", cols, 4, (int)view_count, &first, &last,
                            .height = CUI_FILL, .row_height = 46, .striped = true,
                            .sort = &page->sendto_sort)) {
        for (int r = first; r < last; ++r) {
            const ctxmenu_sendto_item *s = &page->sendto.items[page->view_indices[r]];
            bool clicked_row = cui_data_grid_row(ui, r);
            bool row_action = false;

            /* Col 0: Destination */
            cui_data_grid_cell(ui);
            cui_icon(ui,
                     s->target_missing ? CUI_ICON_TRIANGLE_ALERT
                     : s->is_builtin ? CUI_ICON_SEND : CUI_ICON_LINK,
                     15,
                     s->target_missing ? CUI_COLOR_WARNING : CUI_COLOR_TEXT_SECONDARY);
            cui_column(ui, .width = CUI_FILL, .gap = 1) {
                cui_text(ui, s->display_name, .font = CUI_FONT_MEDIUM, .size = 12,
                         .nowrap = true, .width = CUI_FILL);
                const char *sub = s->publisher[0] ? s->publisher : s->file_name;
                cui_text(ui, sub, .size = 11, .color = CUI_COLOR_TEXT_MUTED,
                         .nowrap = true, .width = CUI_FILL);
            }

            /* Col 1: Target */
            cui_data_grid_cell(ui);
            cui_text(ui, s->target_path[0] ? s->target_path : s->file_name,
                     .font = s->is_shortcut ? CUI_FONT_MONO : CUI_FONT_BODY,
                     .size = s->is_shortcut ? 11.0f : 12.0f,
                     .color = s->target_missing ? CUI_COLOR_WARNING : CUI_COLOR_TEXT_SECONDARY,
                     .nowrap = true, .width = CUI_FILL);

            /* Col 2: Status + Toggle */
            cui_data_grid_cell(ui);
            cui_push_id(ui, s->id);
            bool sw_val = s->enabled;
            if (cui_switch(ui, "##toggle", &sw_val)) {
                row_action = true;
                ctxmenu_service_set_sendto_enabled(page->service, s, sw_val);
            }
            if (s->target_missing) {
                cui_badge(ui, "Broken", .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
            } else if (!s->enabled) {
                cui_badge(ui, "Disabled", .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
            } else if (s->is_builtin) {
                cui_badge(ui, "Built-in", .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
            } else {
                cui_badge(ui, "Active", .tone = CUI_TONE_SUCCESS, .size = CUI_SIZE_SM);
            }
            cui_pop_id(ui);

            /* Col 3: Actions */
            cui_data_grid_cell(ui);
            cui_push_id(ui, s->id);
            if (cui_icon_button(ui, CUI_ICON_INFO, .size = CUI_SIZE_SM,
                                .tooltip = "Inspect Send To shortcut")) {
                row_action = true;
                open_inspect(page, CTXMENU_INSPECT_SENDTO, s->id);
            }
            if (cui_confirm_button(ui, CUI_ICON_TRASH_2,
                                   .confirm_label = "Delete",
                                   .variant = CUI_BUTTON_GHOST,
                                   .size = CUI_SIZE_SM)) {
                row_action = true;
                ctxmenu_service_delete_sendto(page->service, s);
            }
            cui_tooltip(ui, s->is_builtin
                ? "Delete built-in Send To file (consider disabling instead)"
                : "Delete shortcut");
            cui_pop_id(ui);

            if (clicked_row && !row_action) {
                open_inspect(page, CTXMENU_INSPECT_SENDTO, s->id);
            }
        }
        cui_data_grid_end(ui);
    }
}

/* ---------------- Tab 3: New Menu (ShellNew) ---------------- */

static void draw_newmenu_tab(ctxmenu_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    (void)narrow;
    size_t active_cnt = 0, disabled_cnt = 0, hklm_cnt = 0;
    for (size_t i = 0; i < page->shellnew.count; ++i) {
        const ctxmenu_shellnew_item *n = &page->shellnew.items[i];
        if (n->enabled) active_cnt++; else disabled_cnt++;
        if (n->needs_admin) hklm_cnt++;
    }

    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
        char buf[64];
        snprintf(buf, sizeof buf, "%zu Active", active_cnt);
        cui_badge(ui, buf, .tone = CUI_TONE_SUCCESS, .dot = true, .size = CUI_SIZE_SM);
        snprintf(buf, sizeof buf, "%zu Disabled", disabled_cnt);
        cui_badge(ui, buf, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
        cui_spacer(ui);
        if (page->status.shellnew_loaded && cui_viewport_size(ui).x >= 1040.0f) {
            cui_muted(ui, "Controls file types under right-click New > (reversibly renames ShellNew)");
        }
    }

    if (!page->status.is_admin && hklm_cnt > 0) {
        draw_admin_notice(page, ui, chrome,
                          "System-wide (HKLM) New menu entries require Administrator privileges to toggle. You can still add Current User (HKCU) file types.");
    }

    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
        cui_box(ui, .width = CUI_FILL, .min_width = 150.0f) {
            draw_search_input(page, ui, "ctx-newmenu-search",
                              page->newmenu_filter, sizeof page->newmenu_filter,
                              "Filter file types, extensions, or ProgIDs…");
        }
        static const char *const st_items[] = { "All", "Active", "Disabled" };
        cui_segmented(ui, "ctx-newmenu-status", st_items, 3,
                      &page->newmenu_status_filter, .size = CUI_SIZE_SM);
    }

    if (page->status.shellnew_busy && !page->status.shellnew_loaded) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 10,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_spinner(ui, 24);
            cui_secondary(ui, "Scanning New submenu (ShellNew) file templates…");
        }
        return;
    }

    if (!ensure_view_scratch(page, page->shellnew.count)) return;
    size_t view_count = 0;
    for (size_t i = 0; i < page->shellnew.count; ++i) {
        const ctxmenu_shellnew_item *n = &page->shellnew.items[i];
        if (page->newmenu_status_filter == 1 && !n->enabled) continue;
        if (page->newmenu_status_filter == 2 && n->enabled) continue;
        if (!winkit_str_contains_ci(n->display_name, page->newmenu_filter) &&
            !winkit_str_contains_ci(n->extension, page->newmenu_filter) &&
            !winkit_str_contains_ci(n->prog_id, page->newmenu_filter) &&
            !winkit_str_contains_ci(n->handler_kind, page->newmenu_filter) &&
            !winkit_str_contains_ci(n->detail, page->newmenu_filter)) {
            continue;
        }
        page->view_indices[view_count++] = (int)i;
    }

    if (view_count > 1) {
        g_sort.shellnew = &page->shellnew;
        g_sort.col = page->newmenu_sort.column;
        g_sort.desc = page->newmenu_sort.descending;
        qsort(page->view_indices, view_count, sizeof(int), cmp_shellnew_idx);
    }

    if (view_count == 0) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            if (page->shellnew.count == 0) {
                if (cui_empty_state(ui, "No New menu templates found",
                                    .icon = CUI_ICON_FILE_TEXT,
                                    .description = "Add a file extension like .md or .json to the right-click New submenu.",
                                    .action = "Add File Type")) {
                    open_add_new_dialog(page);
                }
            } else {
                cui_empty_state(ui, "No matching New menu entries",
                                .icon = CUI_ICON_FILTER,
                                .description = "Clear the search or adjust the status filter.");
            }
        }
        return;
    }

    static const cui_grid_column cols[] = {
        { "File Type",  205, CUI_TEXT_LEFT, true,  false, 0 },
        { "Extension",  136, CUI_TEXT_LEFT, true,  false, 2 },
        { "Template",   215, CUI_TEXT_LEFT, true,  false, 3 },
        { "Status",     140, CUI_TEXT_LEFT, true,  false, 1 },
        { "Actions",    108, CUI_TEXT_END,  false, true,  0 },
    };

    int first = 0, last = 0;
    if (cui_data_grid_begin(ui, "ctx-newmenu-grid", cols, 5, (int)view_count, &first, &last,
                            .height = CUI_FILL, .row_height = 46, .striped = true,
                            .sort = &page->newmenu_sort)) {
        for (int r = first; r < last; ++r) {
            const ctxmenu_shellnew_item *n = &page->shellnew.items[page->view_indices[r]];
            bool clicked_row = cui_data_grid_row(ui, r);
            bool row_action = false;

            /* Col 0: File Type */
            cui_data_grid_cell(ui);
            cui_icon(ui, CUI_ICON_FILE_TEXT, 15, CUI_COLOR_TEXT_SECONDARY);
            cui_column(ui, .width = CUI_FILL, .gap = 1) {
                cui_text(ui, n->display_name, .font = CUI_FONT_MEDIUM, .size = 12,
                         .nowrap = true, .width = CUI_FILL);
                cui_text(ui, n->prog_id[0] ? n->prog_id : ctxmenu_hive_label(n->hive),
                         .size = 11, .color = CUI_COLOR_TEXT_MUTED,
                         .nowrap = true, .width = CUI_FILL);
            }

            /* Col 1: Extension */
            cui_data_grid_cell(ui);
            cui_badge(ui, n->extension,
                      .icon = n->needs_admin ? CUI_ICON_SHIELD : NULL,
                      .tone = n->needs_admin ? CUI_TONE_INFO : CUI_TONE_TEAL,
                      .size = CUI_SIZE_SM);

            /* Col 2: Template */
            cui_data_grid_cell(ui);
            cui_badge(ui, n->handler_kind, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
            if (n->detail[0]) {
                cui_text(ui, n->detail, .size = 11, .color = CUI_COLOR_TEXT_MUTED,
                         .nowrap = true, .width = CUI_FILL);
            }

            /* Col 3: Status + Toggle */
            cui_data_grid_cell(ui);
            cui_push_id(ui, n->id);
            bool sw_val = n->enabled;
            bool blocked_admin = n->needs_admin && !page->status.is_admin;
            if (cui_switch(ui, "##toggle", &sw_val, .disabled = blocked_admin)) {
                row_action = true;
                ctxmenu_service_set_shellnew_enabled(page->service, n, sw_val);
            }
            if (blocked_admin) {
                cui_tooltip(ui, "Requires Administrator privileges (HKLM)");
            }
            cui_badge(ui, n->enabled ? "Active" : "Disabled",
                      .tone = n->enabled ? CUI_TONE_SUCCESS : CUI_TONE_NEUTRAL,
                      .size = CUI_SIZE_SM);
            cui_pop_id(ui);

            /* Col 4: Actions */
            cui_data_grid_cell(ui);
            cui_push_id(ui, n->id);
            if (cui_icon_button(ui, CUI_ICON_INFO, .size = CUI_SIZE_SM,
                                .tooltip = "Inspect ShellNew entry")) {
                row_action = true;
                open_inspect(page, CTXMENU_INSPECT_SHELLNEW, n->id);
            }
            if (!n->is_protected) {
                if (blocked_admin) {
                    cui_icon_button(ui, CUI_ICON_TRASH_2, .size = CUI_SIZE_SM, .disabled = true,
                                    .tooltip = "Requires Administrator privileges");
                } else {
                    if (cui_confirm_button(ui, CUI_ICON_TRASH_2,
                                           .confirm_label = "Delete",
                                           .variant = CUI_BUTTON_GHOST,
                                           .size = CUI_SIZE_SM)) {
                        row_action = true;
                        ctxmenu_service_delete_shellnew(page->service, n);
                    }
                    cui_tooltip(ui, "Delete ShellNew registry key");
                }
            } else {
                cui_icon_button(ui, CUI_ICON_LOCK, .size = CUI_SIZE_SM, .disabled = true,
                                .tooltip = "Protected system New menu entry");
            }
            cui_pop_id(ui);

            if (clicked_row && !row_action) {
                open_inspect(page, CTXMENU_INSPECT_SHELLNEW, n->id);
            }
        }
        cui_data_grid_end(ui);
    }
}

/* ---------------- Slide-Over Detail Inspector ---------------- */

static void draw_inspector_sheet(ctxmenu_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    if (!page->inspector_open) return;

    const char *sheet_title = "Entry Details";
    if (page->inspect_kind == CTXMENU_INSPECT_VERB) sheet_title = "Shell Verb Details";
    else if (page->inspect_kind == CTXMENU_INSPECT_EXT) sheet_title = "Shell Extension Details";
    else if (page->inspect_kind == CTXMENU_INSPECT_SENDTO) sheet_title = "Send To Details";
    else if (page->inspect_kind == CTXMENU_INSPECT_SHELLNEW) sheet_title = "New Menu Template";

    float width = narrow ? (cui_viewport_size(ui).x - 24.0f) : 450.0f;
    if (width < 320.0f) width = 320.0f;

    cui_sheet(ui, sheet_title, &page->inspector_open, .side = CUI_SIDE_RIGHT, .size = width) {
        cui_scroll(ui, .id = "ctxmenu-inspector-scroll", .width = CUI_FILL, .height = CUI_FILL) {
            cui_column(ui, .width = CUI_FILL, .gap = 12, .pad_bottom = 16) {
                if (page->inspect_kind == CTXMENU_INSPECT_VERB) {
                    const ctxmenu_verb_item *v = find_verb_by_id(page, page->inspect_id);
                    if (!v) {
                        cui_secondary(ui, "This shell verb is no longer present.");
                    } else {
                        bool blocked_admin = v->needs_admin && !page->status.is_admin;
                        cui_heading(ui, v->display_name, 4);
                        cui_row(ui, .gap = 6, .wrap = true) {
                            cui_badge(ui, v->enabled ? "Enabled" : "Disabled",
                                      .tone = v->enabled ? CUI_TONE_SUCCESS : CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                            cui_badge(ui, ctxmenu_target_short_label(v->target),
                                      .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
                            cui_badge(ui, ctxmenu_hive_label(v->hive),
                                      .icon = v->needs_admin ? CUI_ICON_SHIELD : NULL,
                                      .tone = v->needs_admin ? CUI_TONE_WARNING : CUI_TONE_TEAL,
                                      .size = CUI_SIZE_SM);
                            if (v->extended_shift) {
                                cui_badge(ui, "Shift+Right-Click", .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
                            }
                            if (v->programmatic_only) {
                                cui_badge(ui, "System Hidden", .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                            }
                        }
                        if (v->target_missing) {
                            cui_alert(ui, "Target executable not found",
                                      .description = "The program referenced by this context menu command does not exist on disk.",
                                      .tone = CUI_TONE_WARNING);
                        }
                        cui_separator(ui);
                        bool en = v->enabled;
                        if (cui_switch(ui, "Enabled in context menu", &en,
                                       .disabled = blocked_admin,
                                       .description = "Toggles Windows' LegacyDisable value on this verb key")) {
                            ctxmenu_service_set_verb_enabled(page->service, v, en);
                        }
                        bool sh = v->extended_shift;
                        if (cui_switch(ui, "Require Shift + Right-Click", &sh,
                                       .disabled = blocked_admin,
                                       .description = "Toggles the Extended registry value so the verb only appears when holding Shift")) {
                            ctxmenu_service_set_verb_extended(page->service, v, sh);
                        }
                        if (v->is_local_submenu || v->subitem_count > 0) {
                            cui_separator(ui);
                            cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                                char shdr[64];
                                snprintf(shdr, sizeof shdr, "Submenu Items (%zu)", v->subitem_count);
                                cui_text(ui, shdr, .font = CUI_FONT_MEDIUM, .size = 12);
                                cui_spacer(ui);
                                if (cui_button(ui, "Add Item", .icon = CUI_ICON_PLUS,
                                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                                               .disabled = blocked_admin,
                                               .tooltip = blocked_admin ? "Requires Administrator privileges"
                                                                        : "Add a new action inside this submenu")) {
                                    open_add_subitem_dialog(page, v);
                                }
                            }
                            size_t shown_subs = 0;
                            for (size_t si = 0; si < page->subitems.count; ++si) {
                                const ctxmenu_subitem *sub = &page->subitems.items[si];
                                if (!winkit_str_eq_ci(sub->parent_id, v->id)) continue;
                                shown_subs++;
                                cui_push_id(ui, sub->id);
                                cui_column(ui, .width = CUI_FILL, .bg = CUI_COLOR_SURFACE_MUTED,
                                           .radius = 8, .pad_x = 10, .pad_y = 8, .gap = 4) {
                                    cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
                                        cui_text(ui, sub->display_name, .font = CUI_FONT_MEDIUM,
                                                 .size = 12, .nowrap = true, .width = CUI_FILL);
                                        bool sub_en = sub->enabled;
                                        if (cui_switch(ui, "##sub-en", &sub_en, .disabled = blocked_admin)) {
                                            ctxmenu_service_set_subitem_enabled(page->service, sub, sub_en);
                                        }
                                        if (blocked_admin) {
                                            cui_icon_button(ui, CUI_ICON_TRASH_2, .size = CUI_SIZE_SM,
                                                            .disabled = true,
                                                            .tooltip = "Requires Administrator privileges");
                                        } else {
                                            if (cui_confirm_button(ui, CUI_ICON_TRASH_2,
                                                                   .confirm_label = "Delete",
                                                                   .variant = CUI_BUTTON_GHOST,
                                                                   .size = CUI_SIZE_SM)) {
                                                ctxmenu_service_delete_subitem(page->service, sub);
                                            }
                                            cui_tooltip(ui, "Delete submenu item");
                                        }
                                    }
                                    cui_text(ui, sub->command[0] ? sub->command : "—",
                                             .font = CUI_FONT_MONO, .size = 11,
                                             .color = sub->target_missing ? CUI_COLOR_WARNING : CUI_COLOR_TEXT_MUTED,
                                             .nowrap = true, .width = CUI_FILL);
                                }
                                cui_pop_id(ui);
                            }
                            if (shown_subs == 0) {
                                cui_secondary(ui, "No child items yet. Click Add Item to populate this submenu.");
                            }
                        }
                        cui_separator(ui);
                        draw_kv_row(ui, "Registry Key", v->key_name, true);
                        draw_kv_row(ui, "Context", ctxmenu_target_label(v->target), false);
                        draw_kv_row(ui, "Raw Label", v->raw_label, false);
                        draw_kv_row(ui, "Position", v->position[0] ? v->position : "Default", false);
                        draw_kv_row(ui, "Publisher", v->publisher, false);
                        draw_kv_row(ui, "Description", v->description, false);
                        draw_kv_row(ui, "Command", v->command, true);
                        if (v->delegate_clsid[0]) draw_kv_row(ui, "DelegateExecute", v->delegate_clsid, true);
                        draw_kv_row(ui, "Target File", v->target_path, true);
                        draw_kv_row(ui, "Icon", v->icon_path, true);
                        draw_kv_row(ui, "Registry Path", v->reg_path, true);

                        cui_separator(ui);
                        cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true) {
                            if (cui_button(ui, "Open in Regedit", .icon = CUI_ICON_EXTERNAL_LINK,
                                           .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                                ctxmenu_service_open_in_regedit(v->reg_path);
                            }
                            if (v->target_path[0] && !v->target_missing) {
                                if (cui_button(ui, "Reveal Target", .icon = CUI_ICON_FOLDER_OPEN,
                                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                                    ctxmenu_service_reveal_in_explorer(v->target_path);
                                }
                            }
                            if (cui_copy_button(ui, "copy-verb-reg", v->reg_path)) {
                                if (chrome) app_chrome_notify(chrome, ui, "Registry path copied.", CUI_TONE_INFO);
                            }
                            if (!v->is_protected) {
                                if (blocked_admin) {
                                    cui_button(ui, "Delete Entry", .icon = CUI_ICON_TRASH_2,
                                               .variant = CUI_BUTTON_DANGER,
                                               .size = CUI_SIZE_SM, .disabled = true,
                                               .tooltip = "Requires Administrator privileges");
                                } else if (cui_confirm_button(ui, "Delete Entry", .icon = CUI_ICON_TRASH_2,
                                                              .confirm_label = "Confirm Delete",
                                                              .variant = CUI_BUTTON_DANGER,
                                                              .size = CUI_SIZE_SM)) {
                                    ctxmenu_service_delete_verb(page->service, v);
                                    page->inspector_open = false;
                                }
                            }
                        }
                    }
                } else if (page->inspect_kind == CTXMENU_INSPECT_EXT) {
                    const ctxmenu_ext_item *e = find_ext_by_id(page, page->inspect_id);
                    if (!e) {
                        cui_secondary(ui, "This shell extension is no longer present.");
                    } else {
                        bool blocked_admin = ext_unblock_needs_admin(e) && !page->status.is_admin;
                        char tgts[256];
                        ctxmenu_format_targets_mask(e->targets_mask, e->custom_types, tgts, sizeof tgts);

                        cui_heading(ui, e->name, 4);
                        cui_row(ui, .gap = 6, .wrap = true) {
                            cui_badge(ui, e->enabled ? "Active" : "Blocked",
                                      .tone = e->enabled ? CUI_TONE_SUCCESS : CUI_TONE_WARNING,
                                      .size = CUI_SIZE_SM);
                            cui_badge(ui, ctxmenu_ext_kind_label(e->kind),
                                      .tone = e->kind == CTXMENU_EXT_WIN11_PACKAGED ? CUI_TONE_VIOLET : CUI_TONE_NEUTRAL,
                                      .size = CUI_SIZE_SM);
                            if (e->blocked_hkcu) cui_badge(ui, "HKCU Blocked", .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                            if (e->blocked_hklm) cui_badge(ui, "HKLM Blocked", .icon = CUI_ICON_SHIELD, .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
                        }
                        if (e->is_core_shell) {
                            cui_alert(ui, "Core Windows shell handler",
                                      .description = "Blocking essential Explorer handlers (such as New, Open With, or Send to) removes standard right-click submenus.",
                                      .tone = CUI_TONE_WARNING);
                        }
                        if (e->dll_missing) {
                            cui_alert(ui, "Extension DLL not found",
                                      .description = "The COM server DLL referenced by this CLSID is missing on disk.",
                                      .tone = CUI_TONE_WARNING);
                        }
                        cui_separator(ui);
                        bool en = e->enabled;
                        if (cui_switch(ui, "Enabled in File Explorer", &en,
                                       .disabled = blocked_admin,
                                       .description = "Blocking writes this CLSID to HKCU\\...\\Shell Extensions\\Blocked")) {
                            ctxmenu_service_set_ext_enabled(page->service, e, en);
                        }
                        cui_separator(ui);
                        draw_kv_row(ui, "CLSID", e->clsid, true);
                        draw_kv_row(ui, "Applies To", tgts, false);
                        draw_kv_row(ui, "Publisher", e->publisher, false);
                        draw_kv_row(ui, "Description", e->description, false);
                        draw_kv_row(ui, "Handler Keys", e->key_names, true);
                        if (e->package_name[0]) draw_kv_row(ui, "MSIX Package", e->package_name, true);
                        draw_kv_row(ui, "Server DLL", e->dll_path, true);
                        draw_kv_row(ui, "Registrations", e->reg_locations, true);

                        cui_separator(ui);
                        cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true) {
                            if (cui_copy_button(ui, "copy-ext-clsid", e->clsid)) {
                                if (chrome) app_chrome_notify(chrome, ui, "CLSID copied to clipboard.", CUI_TONE_INFO);
                            }
                            if (e->dll_path[0] && !e->dll_missing) {
                                if (cui_button(ui, "Reveal DLL", .icon = CUI_ICON_FOLDER_OPEN,
                                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                                    ctxmenu_service_reveal_in_explorer(e->dll_path);
                                }
                            }
                            char first_reg[384] = { 0 };
                            if (winkit_str_starts_with_ci(e->reg_locations, "HKCU\\") ||
                                winkit_str_starts_with_ci(e->reg_locations, "HKLM\\")) {
                                const char *nl = strchr(e->reg_locations, '\n');
                                size_t len = nl ? (size_t)(nl - e->reg_locations) : strlen(e->reg_locations);
                                if (len >= sizeof first_reg) len = sizeof first_reg - 1;
                                memcpy(first_reg, e->reg_locations, len);
                                first_reg[len] = '\0';
                            } else {
                                snprintf(first_reg, sizeof first_reg, "HKCR\\CLSID\\%s", e->clsid);
                            }
                            if (cui_button(ui, "Open in Regedit", .icon = CUI_ICON_EXTERNAL_LINK,
                                           .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                                ctxmenu_service_open_in_regedit(first_reg);
                            }
                        }
                    }
                } else if (page->inspect_kind == CTXMENU_INSPECT_SENDTO) {
                    const ctxmenu_sendto_item *s = find_sendto_by_id(page, page->inspect_id);
                    if (!s) {
                        cui_secondary(ui, "This Send To entry is no longer present.");
                    } else {
                        cui_heading(ui, s->display_name, 4);
                        cui_row(ui, .gap = 6, .wrap = true) {
                            cui_badge(ui, s->enabled ? "Active" : "Disabled",
                                      .tone = s->enabled ? CUI_TONE_SUCCESS : CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                            if (s->is_builtin) cui_badge(ui, "Built-in", .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
                        }
                        cui_separator(ui);
                        bool en = s->enabled;
                        if (cui_switch(ui, "Enabled in Send To menu", &en,
                                       .description = "Moves shortcut cleanly out of shell:sendto when disabled")) {
                            ctxmenu_service_set_sendto_enabled(page->service, s, en);
                        }
                        cui_separator(ui);
                        draw_kv_row(ui, "File Name", s->file_name, true);
                        draw_kv_row(ui, "Target", s->target_path, s->is_shortcut);
                        if (s->arguments[0]) draw_kv_row(ui, "Arguments", s->arguments, true);
                        draw_kv_row(ui, "Publisher", s->publisher, false);
                        draw_kv_row(ui, "Description", s->description, false);
                        draw_kv_row(ui, "Shortcut Path", s->full_path, true);

                        cui_separator(ui);
                        cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true) {
                            if (cui_button(ui, "Reveal File", .icon = CUI_ICON_FOLDER_OPEN,
                                           .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                                ctxmenu_service_reveal_in_explorer(s->full_path);
                            }
                            if (cui_button(ui, "Open SendTo Folder", .icon = CUI_ICON_EXTERNAL_LINK,
                                           .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                                ctxmenu_service_open_sendto_folder();
                            }
                            if (cui_confirm_button(ui, "Delete", .icon = CUI_ICON_TRASH_2,
                                                   .confirm_label = "Confirm Delete",
                                                   .variant = CUI_BUTTON_DANGER, .size = CUI_SIZE_SM)) {
                                ctxmenu_service_delete_sendto(page->service, s);
                                page->inspector_open = false;
                            }
                        }
                    }
                } else if (page->inspect_kind == CTXMENU_INSPECT_SHELLNEW) {
                    const ctxmenu_shellnew_item *n = find_shellnew_by_id(page, page->inspect_id);
                    if (!n) {
                        cui_secondary(ui, "This New menu template is no longer present.");
                    } else {
                        bool blocked_admin = n->needs_admin && !page->status.is_admin;
                        cui_heading(ui, n->display_name, 4);
                        cui_row(ui, .gap = 6, .wrap = true) {
                            cui_badge(ui, n->extension, .tone = CUI_TONE_TEAL, .size = CUI_SIZE_SM);
                            cui_badge(ui, n->enabled ? "Active" : "Disabled",
                                      .tone = n->enabled ? CUI_TONE_SUCCESS : CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                            cui_badge(ui, ctxmenu_hive_label(n->hive),
                                      .icon = n->needs_admin ? CUI_ICON_SHIELD : NULL,
                                      .tone = n->needs_admin ? CUI_TONE_INFO : CUI_TONE_NEUTRAL,
                                      .size = CUI_SIZE_SM);
                        }
                        cui_separator(ui);
                        bool en = n->enabled;
                        if (cui_switch(ui, "Show in New > submenu", &en,
                                       .disabled = blocked_admin,
                                       .description = "Reversibly renames ShellNew <-> ShellNew-")) {
                            ctxmenu_service_set_shellnew_enabled(page->service, n, en);
                        }
                        cui_separator(ui);
                        draw_kv_row(ui, "Extension", n->extension, true);
                        draw_kv_row(ui, "ProgID", n->prog_id, true);
                        draw_kv_row(ui, "Creation Type", n->handler_kind, false);
                        draw_kv_row(ui, "Detail", n->detail, true);
                        draw_kv_row(ui, "Registry Path", n->reg_path, true);

                        cui_separator(ui);
                        cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true) {
                            if (cui_button(ui, "Open in Regedit", .icon = CUI_ICON_EXTERNAL_LINK,
                                           .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                                ctxmenu_service_open_in_regedit(n->reg_path);
                            }
                            if (cui_copy_button(ui, "copy-sn-reg", n->reg_path)) {
                                if (chrome) app_chrome_notify(chrome, ui, "Registry path copied.", CUI_TONE_INFO);
                            }
                            if (!n->is_protected) {
                                if (blocked_admin) {
                                    cui_button(ui, "Delete Template", .icon = CUI_ICON_TRASH_2,
                                               .variant = CUI_BUTTON_DANGER,
                                               .size = CUI_SIZE_SM, .disabled = true,
                                               .tooltip = "Requires Administrator privileges");
                                } else if (cui_confirm_button(ui, "Delete Template", .icon = CUI_ICON_TRASH_2,
                                                              .confirm_label = "Confirm Delete",
                                                              .variant = CUI_BUTTON_DANGER,
                                                              .size = CUI_SIZE_SM)) {
                                    ctxmenu_service_delete_shellnew(page->service, n);
                                    page->inspector_open = false;
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}

/* ---------------- Modal Dialogs ---------------- */

static float dialog_body_max_height(cui_ctx *ui) {
    float max_h = cui_viewport_size(ui).y - 220.0f;
    return max_h < 140.0f ? 140.0f : max_h;
}

static void draw_add_verb_dialog(ctxmenu_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    if (!page->add_verb_open) return;

    float vp_w = cui_viewport_size(ui).x;
    bool compact = vp_w < 540.0f;
    float body_max_h = dialog_body_max_height(ui);
    bool is_submenu = (page->add_verb_mode == 1);

    cui_dialog(ui, "Add Context Menu Entry",
               &page->add_verb_open, .width = 580) {
        cui_column(ui, .id = "ctx-add-verb-body", .width = CUI_FILL,
                   .max_height = body_max_h, .scroll_y = true, .gap = 10) {
            /* Entry Type Switcher */
            static const char *const mode_labels[] = { "Single Action", "Submenu (Cascading)" };
            if (cui_segmented(ui, "ctx-add-verb-mode", mode_labels, 2,
                              &page->add_verb_mode, .full_width = true)) {
                page->add_verb_error[0] = '\0';
                is_submenu = (page->add_verb_mode == 1);
            }

            /* Row 1: Menu/Submenu label + Context target */
            cui_box(ui, .dir = compact ? CUI_COLUMN : CUI_ROW, .width = CUI_FILL,
                    .gap = 10, .align = compact ? CUI_ALIGN_STRETCH : CUI_ALIGN_END) {
                cui_box(ui, .width = CUI_FILL) {
                    cui_input(ui, "ctx-add-verb-name", page->add_verb_name, sizeof page->add_verb_name,
                              .label = is_submenu ? "Submenu label" : "Menu label",
                              .placeholder = is_submenu ? "e.g. Creative Apps or Dev Tools"
                                                        : "e.g. Open in VS Code",
                              .width = CUI_FILL);
                }
                cui_column(ui, .width = compact ? CUI_FILL : CUI_PX(204), .gap = 4) {
                    cui_text(ui, "Show when right-clicking", .font = CUI_FONT_MEDIUM, .size = 12);
                    static const char *const tgt_labels[] = {
                        "All Files (*)", "Files & Folders", "Folders (Directory)",
                        "Folder Background", "Desktop Background", "Drives"
                    };
                    if (cui_select(ui, "ctx-add-verb-target", tgt_labels, 6,
                                   &page->add_verb_target, .width = CUI_FILL)) {
                        const char *prev_def = ctxmenu_target_default_arg(k_add_verb_targets[page->add_verb_prev_target]);
                        const char *new_def = ctxmenu_target_default_arg(k_add_verb_targets[page->add_verb_target]);
                        if (strcmp(page->add_verb_args, prev_def) == 0 || !page->add_verb_args[0]) {
                            snprintf(page->add_verb_args, sizeof page->add_verb_args, "%s", new_def);
                        }
                        for (int i = 0; i < page->add_subitem_count; ++i) {
                            if (strcmp(page->add_subitems[i].args, prev_def) == 0 || !page->add_subitems[i].args[0]) {
                                snprintf(page->add_subitems[i].args, sizeof page->add_subitems[i].args, "%s", new_def);
                            }
                        }
                        page->add_verb_prev_target = page->add_verb_target;
                    }
                }
            }

            if (!is_submenu) {
                /* Single Action fields */
                cui_column(ui, .width = CUI_FILL, .gap = 4) {
                    cui_text(ui, "Program or script", .font = CUI_FONT_MEDIUM, .size = 12);
                    cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                        cui_input(ui, "ctx-add-verb-exe", page->add_verb_exe, sizeof page->add_verb_exe,
                                  .placeholder = "C:\\Path\\To\\Program.exe",
                                  .width = CUI_FILL);
                        bool busy_here = (page->picker != NULL && page->picker_slot == CTXMENU_BROWSE_VERB_EXE);
                        if (cui_button(ui, "Browse…", .icon = CUI_ICON_FOLDER_OPEN,
                                       .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_MD,
                                       .loading = busy_here,
                                       .disabled = (page->picker != NULL && !busy_here))) {
                            start_async_browse(page, CTXMENU_BROWSE_VERB_EXE, -1,
                                               "Choose Program or Script",
                                               "Programs & Shortcuts", "*.exe;*.lnk;*.bat;*.cmd;*.ps1;*.vbs",
                                               false);
                        }
                    }
                }

                cui_box(ui, .dir = compact ? CUI_COLUMN : CUI_ROW, .width = CUI_FILL,
                        .gap = 10, .align = compact ? CUI_ALIGN_STRETCH : CUI_ALIGN_END) {
                    cui_box(ui, .width = CUI_FILL) {
                        cui_input(ui, "ctx-add-verb-args", page->add_verb_args, sizeof page->add_verb_args,
                                  .label = "Arguments (%1 = item, %V = folder)",
                                  .placeholder = "Optional (e.g. \"%1\" or \"%V\")",
                                  .width = CUI_FILL);
                    }
                    cui_column(ui, .width = compact ? CUI_FILL : CUI_PX(128), .gap = 4) {
                        cui_text(ui, "Position", .font = CUI_FONT_MEDIUM, .size = 12);
                        static const char *const pos_items[] = { "Default", "Top", "Bottom" };
                        cui_select(ui, "ctx-add-verb-pos", pos_items, 3,
                                   &page->add_verb_position, .width = CUI_FILL);
                    }
                }

                cui_input(ui, "ctx-add-verb-icon", page->add_verb_icon, sizeof page->add_verb_icon,
                          .label = "Icon path (optional)",
                          .placeholder = "Defaults to program executable",
                          .width = CUI_FILL);
            } else {
                /* Submenu header icon + Position */
                cui_box(ui, .dir = compact ? CUI_COLUMN : CUI_ROW, .width = CUI_FILL,
                        .gap = 10, .align = compact ? CUI_ALIGN_STRETCH : CUI_ALIGN_END) {
                    cui_column(ui, .width = CUI_FILL, .gap = 4) {
                        cui_text(ui, "Submenu icon (optional)", .font = CUI_FONT_MEDIUM, .size = 12);
                        cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
                            cui_input(ui, "ctx-add-verb-icon", page->add_verb_icon, sizeof page->add_verb_icon,
                                      .placeholder = "Optional .exe, .ico, or shell32.dll,index",
                                      .width = CUI_FILL);
                            bool busy_icon = (page->picker != NULL && page->picker_slot == CTXMENU_BROWSE_VERB_ICON);
                            if (cui_icon_button(ui, CUI_ICON_FOLDER_OPEN, .size = CUI_SIZE_MD,
                                                .loading = busy_icon,
                                                .disabled = (page->picker != NULL && !busy_icon),
                                                .tooltip = "Browse for icon or executable")) {
                                start_async_browse(page, CTXMENU_BROWSE_VERB_ICON, -1,
                                                   "Choose Submenu Icon",
                                                   "Icons & Programs", "*.ico;*.exe;*.dll;*.lnk",
                                                   false);
                            }
                        }
                    }
                    cui_column(ui, .width = compact ? CUI_FILL : CUI_PX(128), .gap = 4) {
                        cui_text(ui, "Position", .font = CUI_FONT_MEDIUM, .size = 12);
                        static const char *const pos_items[] = { "Default", "Top", "Bottom" };
                        cui_select(ui, "ctx-add-verb-pos", pos_items, 3,
                                   &page->add_verb_position, .width = CUI_FILL);
                    }
                }
            }

            /* Scope & Shift-only */
            cui_column(ui, .width = CUI_FILL, .gap = 5) {
                cui_text(ui, "Scope", .font = CUI_FONT_MEDIUM, .size = 12);
                static const char *const scopes[] = { "Current User (HKCU)", "All Users (HKLM)" };
                cui_segmented(ui, "ctx-add-verb-scope", scopes, 2, &page->add_verb_scope, .full_width = true);
                if (page->add_verb_scope == 1 && !page->status.is_admin) {
                    cui_alert(ui, "Administrator privileges required for All Users",
                              .description = "Switch to Current User (HKCU), or restart WinKit as Administrator.",
                              .tone = CUI_TONE_WARNING);
                }
            }

            cui_checkbox(ui, "Only show when holding Shift + Right-Click (Extended)",
                         &page->add_verb_shift_only);

            if (!is_submenu) {
                char preview[1024] = { 0 };
                if (ctxmenu_build_command_line(page->add_verb_exe, page->add_verb_args, preview, sizeof preview)) {
                    cui_column(ui, .width = CUI_FILL, .bg = CUI_COLOR_SURFACE_MUTED,
                               .radius = 8, .pad_x = 10, .pad_y = 6, .gap = 2) {
                        cui_text(ui, "Command preview", .size = 11, .color = CUI_COLOR_TEXT_MUTED);
                        cui_text(ui, preview, .font = CUI_FONT_MONO, .size = 11,
                                 .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true, .width = CUI_FILL);
                    }
                }
            } else {
                /* Submenu Items Builder */
                cui_separator(ui);
                cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                    char hdr[64];
                    snprintf(hdr, sizeof hdr, "Submenu Items (%d / %d)",
                             page->add_subitem_count, CTXMENU_MAX_SUBITEMS);
                    cui_text(ui, hdr, .font = CUI_FONT_MEDIUM, .size = 12);
                    cui_spacer(ui);
                    if (cui_button(ui, "Add Item", .icon = CUI_ICON_PLUS,
                                   .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                                   .disabled = page->add_subitem_count >= CTXMENU_MAX_SUBITEMS)) {
                        if (page->add_subitem_count < CTXMENU_MAX_SUBITEMS) {
                            init_subitem_slot(&page->add_subitems[page->add_subitem_count],
                                              k_add_verb_targets[page->add_verb_target]);
                            page->add_subitem_count++;
                        }
                    }
                }

                int move_up = -1, move_dn = -1, remove_at = -1;
                for (int i = 0; i < page->add_subitem_count; ++i) {
                    ctxmenu_subitem_form *sf = &page->add_subitems[i];
                    cui_push_id_int(ui, i);
                    cui_column(ui, .width = CUI_FILL, .bg = CUI_COLOR_SURFACE_MUTED,
                               .radius = 8, .pad = 10, .gap = 6) {
                        cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
                            char num[16];
                            snprintf(num, sizeof num, "#%d", i + 1);
                            cui_badge(ui, num, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                            cui_input(ui, "sub-label", sf->label, sizeof sf->label,
                                      .placeholder = "Item label (e.g. Blender 5.3)",
                                      .size = CUI_SIZE_SM, .width = CUI_FILL);
                            bool picker_active = (page->picker != NULL);
                            if (cui_icon_button(ui, CUI_ICON_ARROW_UP, .size = CUI_SIZE_SM,
                                                .disabled = (i == 0 || picker_active), .tooltip = "Move up")) {
                                move_up = i;
                            }
                            if (cui_icon_button(ui, CUI_ICON_ARROW_DOWN, .size = CUI_SIZE_SM,
                                                .disabled = (i + 1 >= page->add_subitem_count || picker_active),
                                                .tooltip = "Move down")) {
                                move_dn = i;
                            }
                            if (cui_icon_button(ui, CUI_ICON_X, .size = CUI_SIZE_SM,
                                                .disabled = (page->add_subitem_count <= 1 || picker_active),
                                                .tooltip = "Remove item")) {
                                remove_at = i;
                            }
                        }
                        cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
                            cui_input(ui, "sub-exe", sf->exe, sizeof sf->exe,
                                      .placeholder = "C:\\Path\\To\\Program.exe",
                                      .size = CUI_SIZE_SM, .width = CUI_FILL);
                            bool busy_sub = (page->picker != NULL &&
                                             page->picker_slot == CTXMENU_BROWSE_SUBITEM_FORM_EXE &&
                                             page->picker_subitem_idx == i);
                            if (cui_button(ui, "Browse…", .icon = CUI_ICON_FOLDER_OPEN,
                                           .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                                           .loading = busy_sub,
                                           .disabled = (page->picker != NULL && !busy_sub))) {
                                start_async_browse(page, CTXMENU_BROWSE_SUBITEM_FORM_EXE, i,
                                                   "Choose Program or Script",
                                                   "Programs & Shortcuts", "*.exe;*.lnk;*.bat;*.cmd;*.ps1;*.vbs",
                                                   false);
                            }
                        }
                        cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
                            cui_input(ui, "sub-args", sf->args, sizeof sf->args,
                                      .placeholder = "Arguments (optional, e.g. \"%1\" or \"%V\")",
                                      .size = CUI_SIZE_SM, .width = CUI_FILL);
                            cui_input(ui, "sub-icon", sf->icon, sizeof sf->icon,
                                      .placeholder = "Icon (optional)",
                                      .size = CUI_SIZE_SM, .width = CUI_PX(168));
                        }
                    }
                    cui_pop_id(ui);
                }

                if (move_up > 0) {
                    ctxmenu_subitem_form tmp = page->add_subitems[move_up - 1];
                    page->add_subitems[move_up - 1] = page->add_subitems[move_up];
                    page->add_subitems[move_up] = tmp;
                } else if (move_dn >= 0 && move_dn + 1 < page->add_subitem_count) {
                    ctxmenu_subitem_form tmp = page->add_subitems[move_dn + 1];
                    page->add_subitems[move_dn + 1] = page->add_subitems[move_dn];
                    page->add_subitems[move_dn] = tmp;
                } else if (remove_at >= 0 && page->add_subitem_count > 1) {
                    for (int j = remove_at; j + 1 < page->add_subitem_count; ++j) {
                        page->add_subitems[j] = page->add_subitems[j + 1];
                    }
                    page->add_subitem_count--;
                }
            }

            if (page->add_verb_error[0]) {
                cui_alert(ui, page->add_verb_error, .tone = CUI_TONE_DANGER);
            }
        }

        cui_dialog_footer(ui) {
            if (cui_button(ui, "Cancel", .variant = CUI_BUTTON_SECONDARY)) {
                page->add_verb_open = false;
            }
            bool admin_blocked = (page->add_verb_scope == 1 && !page->status.is_admin);
            if (cui_button(ui, is_submenu ? "Create Submenu" : "Add Entry",
                           .icon = CUI_ICON_PLUS,
                           .variant = CUI_BUTTON_PRIMARY,
                           .disabled = admin_blocked)) {
                char safe_key[128] = { 0 };
                const char *pos = (page->add_verb_position == 1) ? "Top"
                                : (page->add_verb_position == 2) ? "Bottom" : "";
                ctxmenu_target tgt = k_add_verb_targets[page->add_verb_target];
                ctxmenu_hive hive = page->add_verb_scope == 1 ? CTXMENU_HIVE_HKLM : CTXMENU_HIVE_HKCU;

                if (!page->add_verb_name[0] || !ctxmenu_sanitize_key_name(page->add_verb_name, safe_key, sizeof safe_key)) {
                    snprintf(page->add_verb_error, sizeof page->add_verb_error,
                             is_submenu ? "Please enter a valid submenu label."
                                        : "Please enter a valid menu label.");
                } else if (!is_submenu) {
                    char cmd[1024] = { 0 };
                    if (!ctxmenu_build_command_line(page->add_verb_exe, page->add_verb_args, cmd, sizeof cmd)) {
                        snprintf(page->add_verb_error, sizeof page->add_verb_error, "Please choose a program or script path.");
                    } else {
                        page->add_verb_error[0] = '\0';
                        if (ctxmenu_service_add_verb(page->service, tgt, hive,
                                                     page->add_verb_name, cmd,
                                                     page->add_verb_icon, pos,
                                                     page->add_verb_shift_only)) {
                            page->add_verb_open = false;
                        } else if (chrome) {
                            app_chrome_notify(chrome, ui, "Could not queue context menu entry.", CUI_TONE_DANGER);
                        }
                    }
                } else {
                    ctxmenu_subitem_draft drafts[CTXMENU_MAX_SUBITEMS];
                    size_t draft_cnt = 0;
                    bool valid = true;
                    for (int i = 0; i < page->add_subitem_count; ++i) {
                        const ctxmenu_subitem_form *sf = &page->add_subitems[i];
                        char sk[128] = { 0 };
                        char cmd[1024] = { 0 };
                        if (!sf->label[0] || !ctxmenu_sanitize_key_name(sf->label, sk, sizeof sk)) {
                            snprintf(page->add_verb_error, sizeof page->add_verb_error,
                                     "Submenu item #%d needs a valid label.", i + 1);
                            valid = false;
                            break;
                        }
                        if (!ctxmenu_build_command_line(sf->exe, sf->args, cmd, sizeof cmd)) {
                            snprintf(page->add_verb_error, sizeof page->add_verb_error,
                                     "Submenu item #%d needs a program or script path.", i + 1);
                            valid = false;
                            break;
                        }
                        memset(&drafts[draft_cnt], 0, sizeof drafts[draft_cnt]);
                        snprintf(drafts[draft_cnt].label, sizeof drafts[draft_cnt].label, "%s", sf->label);
                        snprintf(drafts[draft_cnt].command, sizeof drafts[draft_cnt].command, "%s", cmd);
                        snprintf(drafts[draft_cnt].icon_path, sizeof drafts[draft_cnt].icon_path, "%s", sf->icon);
                        draft_cnt++;
                    }
                    if (valid && draft_cnt == 0) {
                        snprintf(page->add_verb_error, sizeof page->add_verb_error,
                                 "Add at least one submenu item.");
                        valid = false;
                    }
                    if (valid) {
                        page->add_verb_error[0] = '\0';
                        if (ctxmenu_service_add_submenu(page->service, tgt, hive,
                                                        page->add_verb_name,
                                                        page->add_verb_icon, pos,
                                                        page->add_verb_shift_only,
                                                        drafts, draft_cnt)) {
                            page->add_verb_open = false;
                        } else if (chrome) {
                            app_chrome_notify(chrome, ui, "Could not queue cascading submenu.", CUI_TONE_DANGER);
                        }
                    }
                }
            }
        }
    }
}

static void draw_add_subitem_dialog(ctxmenu_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    if (!page->add_subitem_open) return;

    const ctxmenu_verb_item *parent = find_verb_by_id(page, page->add_subitem_parent_id);
    if (!parent) {
        page->add_subitem_open = false;
        return;
    }

    float body_max_h = dialog_body_max_height(ui);
    char title[192];
    snprintf(title, sizeof title, "Add Item to \"%s\"", parent->display_name);

    cui_dialog(ui, title, &page->add_subitem_open, .width = 500) {
        cui_column(ui, .id = "ctx-add-subitem-body", .width = CUI_FILL,
                   .max_height = body_max_h, .scroll_y = true, .gap = 10) {
            cui_input(ui, "ctx-subitem-label", page->add_subitem_label, sizeof page->add_subitem_label,
                      .label = "Item label",
                      .placeholder = "e.g. Open in Blender",
                      .width = CUI_FILL);

            cui_column(ui, .width = CUI_FILL, .gap = 4) {
                cui_text(ui, "Program or script", .font = CUI_FONT_MEDIUM, .size = 12);
                cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                    cui_input(ui, "ctx-subitem-exe", page->add_subitem_exe, sizeof page->add_subitem_exe,
                              .placeholder = "C:\\Path\\To\\Program.exe",
                              .width = CUI_FILL);
                    bool busy_sub = (page->picker != NULL && page->picker_slot == CTXMENU_BROWSE_ADD_SUBITEM_EXE);
                    if (cui_button(ui, "Browse…", .icon = CUI_ICON_FOLDER_OPEN,
                                   .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_MD,
                                   .loading = busy_sub,
                                   .disabled = (page->picker != NULL && !busy_sub))) {
                        start_async_browse(page, CTXMENU_BROWSE_ADD_SUBITEM_EXE, -1,
                                           "Choose Program or Script",
                                           "Programs & Shortcuts", "*.exe;*.lnk;*.bat;*.cmd;*.ps1;*.vbs",
                                           false);
                    }
                }
            }

            cui_input(ui, "ctx-subitem-args", page->add_subitem_args, sizeof page->add_subitem_args,
                      .label = "Arguments (optional)",
                      .placeholder = "e.g. \"%1\" or \"%V\"",
                      .width = CUI_FILL);

            cui_input(ui, "ctx-subitem-icon", page->add_subitem_icon, sizeof page->add_subitem_icon,
                      .label = "Icon path (optional)",
                      .placeholder = "Defaults to program executable",
                      .width = CUI_FILL);

            if (page->add_subitem_error[0]) {
                cui_alert(ui, page->add_subitem_error, .tone = CUI_TONE_DANGER);
            }
        }

        cui_dialog_footer(ui) {
            if (cui_button(ui, "Cancel", .variant = CUI_BUTTON_SECONDARY)) {
                page->add_subitem_open = false;
            }
            if (cui_button(ui, "Add Item", .icon = CUI_ICON_PLUS, .variant = CUI_BUTTON_PRIMARY)) {
                char sk[128] = { 0 };
                char cmd[1024] = { 0 };
                if (!page->add_subitem_label[0] || !ctxmenu_sanitize_key_name(page->add_subitem_label, sk, sizeof sk)) {
                    snprintf(page->add_subitem_error, sizeof page->add_subitem_error, "Please enter a valid item label.");
                } else if (!ctxmenu_build_command_line(page->add_subitem_exe, page->add_subitem_args, cmd, sizeof cmd)) {
                    snprintf(page->add_subitem_error, sizeof page->add_subitem_error, "Please choose a program or script path.");
                } else {
                    page->add_subitem_error[0] = '\0';
                    if (ctxmenu_service_add_subitem(page->service, parent,
                                                    page->add_subitem_label, cmd,
                                                    page->add_subitem_icon)) {
                        page->add_subitem_open = false;
                    } else if (chrome) {
                        app_chrome_notify(chrome, ui, "Could not queue submenu item.", CUI_TONE_DANGER);
                    }
                }
            }
        }
    }
}

static void draw_add_sendto_dialog(ctxmenu_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    if (!page->add_sendto_open) return;

    float body_max_h = dialog_body_max_height(ui);

    cui_dialog(ui, "Add Send To Shortcut", &page->add_sendto_open, .width = 500) {
        cui_column(ui, .id = "ctx-add-sendto-body", .width = CUI_FILL,
                   .max_height = body_max_h, .scroll_y = true, .gap = 10) {
            cui_input(ui, "ctx-add-st-name", page->add_sendto_name, sizeof page->add_sendto_name,
                      .label = "Shortcut name",
                      .placeholder = "e.g. Notepad++ or Projects Folder",
                      .width = CUI_FILL);

            cui_column(ui, .width = CUI_FILL, .gap = 4) {
                cui_text(ui, "Target program or folder", .font = CUI_FONT_MEDIUM, .size = 12);
                cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
                    cui_input(ui, "ctx-add-st-target", page->add_sendto_target, sizeof page->add_sendto_target,
                              .placeholder = "C:\\Path\\To\\App.exe or Folder",
                              .width = CUI_FILL);
                    bool busy_file = (page->picker != NULL && page->picker_slot == CTXMENU_BROWSE_SENDTO_FILE);
                    bool busy_dir = (page->picker != NULL && page->picker_slot == CTXMENU_BROWSE_SENDTO_FOLDER);
                    if (cui_button(ui, "File…", .icon = CUI_ICON_FILE,
                                   .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_MD,
                                   .loading = busy_file,
                                   .disabled = (page->picker != NULL && !busy_file))) {
                        start_async_browse(page, CTXMENU_BROWSE_SENDTO_FILE, -1,
                                           "Choose Target Program",
                                           "Programs & Shortcuts", "*.exe;*.lnk;*.bat;*.cmd;*.ps1",
                                           false);
                    }
                    if (cui_button(ui, "Folder…", .icon = CUI_ICON_FOLDER_OPEN,
                                   .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_MD,
                                   .loading = busy_dir,
                                   .disabled = (page->picker != NULL && !busy_dir))) {
                        start_async_browse(page, CTXMENU_BROWSE_SENDTO_FOLDER, -1,
                                           "Choose Destination Folder",
                                           NULL, NULL, true);
                    }
                }
            }

            cui_input(ui, "ctx-add-st-args", page->add_sendto_args, sizeof page->add_sendto_args,
                      .label = "Arguments (optional)",
                      .placeholder = "Optional command-line flags",
                      .width = CUI_FILL);

            if (page->add_sendto_error[0]) {
                cui_alert(ui, page->add_sendto_error, .tone = CUI_TONE_DANGER);
            }
        }

        cui_dialog_footer(ui) {
            if (cui_button(ui, "Cancel", .variant = CUI_BUTTON_SECONDARY)) {
                page->add_sendto_open = false;
            }
            if (cui_button(ui, "Add Shortcut", .icon = CUI_ICON_PLUS,
                           .variant = CUI_BUTTON_PRIMARY)) {
                char safe[128] = { 0 };
                if (!ctxmenu_sanitize_key_name(page->add_sendto_name, safe, sizeof safe)) {
                    snprintf(page->add_sendto_error, sizeof page->add_sendto_error, "Please enter a valid shortcut name.");
                } else if (!page->add_sendto_target[0]) {
                    snprintf(page->add_sendto_error, sizeof page->add_sendto_error, "Please specify a target file or folder.");
                } else {
                    page->add_sendto_error[0] = '\0';
                    if (ctxmenu_service_add_sendto_shortcut(page->service, page->add_sendto_name,
                                                            page->add_sendto_target, page->add_sendto_args)) {
                        page->add_sendto_open = false;
                    } else if (chrome) {
                        app_chrome_notify(chrome, ui, "Could not queue Send To shortcut.", CUI_TONE_DANGER);
                    }
                }
            }
        }
    }
}

static void draw_add_new_dialog(ctxmenu_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    if (!page->add_new_open) return;

    float body_max_h = dialog_body_max_height(ui);

    cui_dialog(ui, "Add File Type to New Menu", &page->add_new_open, .width = 460) {
        cui_column(ui, .id = "ctx-add-new-body", .width = CUI_FILL,
                   .max_height = body_max_h, .scroll_y = true, .gap = 10) {
            cui_row(ui, .width = CUI_FILL, .gap = 6, .wrap = true, .align = CUI_ALIGN_CENTER) {
                cui_text(ui, "Quick presets:", .size = 11, .color = CUI_COLOR_TEXT_MUTED);
                static const struct { const char *ext; const char *label; } presets[] = {
                    { ".md",   "Markdown Document" },
                    { ".json", "JSON File" },
                    { ".ps1",  "PowerShell Script" },
                    { ".bat",  "Batch Script" },
                    { ".html", "HTML Document" },
                };
                for (size_t i = 0; i < sizeof presets / sizeof presets[0]; ++i) {
                    if (cui_button(ui, presets[i].ext, .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                        snprintf(page->add_new_ext, sizeof page->add_new_ext, "%s", presets[i].ext);
                        snprintf(page->add_new_label, sizeof page->add_new_label, "%s", presets[i].label);
                    }
                }
            }

            cui_input(ui, "ctx-add-new-ext", page->add_new_ext, sizeof page->add_new_ext,
                      .label = "File extension",
                      .placeholder = "e.g. .md, .json, .yaml",
                      .width = CUI_FILL);

            cui_input(ui, "ctx-add-new-label", page->add_new_label, sizeof page->add_new_label,
                      .label = "Menu label (optional)",
                      .placeholder = "e.g. Markdown Document",
                      .width = CUI_FILL);

            cui_column(ui, .width = CUI_FILL, .gap = 5) {
                cui_text(ui, "Scope", .font = CUI_FONT_MEDIUM, .size = 12);
                static const char *const scopes[] = { "Current User (HKCU)", "All Users (HKLM)" };
                cui_segmented(ui, "ctx-add-new-scope", scopes, 2, &page->add_new_scope, .full_width = true);
                if (page->add_new_scope == 1 && !page->status.is_admin) {
                    cui_alert(ui, "Administrator privileges required for All Users",
                              .description = "Switch to Current User (HKCU), or restart WinKit as Administrator.",
                              .tone = CUI_TONE_WARNING);
                }
            }

            if (page->add_new_error[0]) {
                cui_alert(ui, page->add_new_error, .tone = CUI_TONE_DANGER);
            }
        }

        cui_dialog_footer(ui) {
            if (cui_button(ui, "Cancel", .variant = CUI_BUTTON_SECONDARY)) {
                page->add_new_open = false;
            }
            bool admin_blocked = (page->add_new_scope == 1 && !page->status.is_admin);
            if (cui_button(ui, "Add File Type", .icon = CUI_ICON_PLUS,
                           .variant = CUI_BUTTON_PRIMARY,
                           .disabled = admin_blocked)) {
                char ext_norm[64] = { 0 };
                if (!ctxmenu_normalize_extension(page->add_new_ext, ext_norm, sizeof ext_norm)) {
                    snprintf(page->add_new_error, sizeof page->add_new_error,
                             "Please enter a valid extension (letters/numbers only, e.g. .md).");
                } else {
                    page->add_new_error[0] = '\0';
                    ctxmenu_hive hive = page->add_new_scope == 1 ? CTXMENU_HIVE_HKLM : CTXMENU_HIVE_HKCU;
                    if (ctxmenu_service_add_shellnew(page->service, ext_norm,
                                                     page->add_new_label, hive)) {
                        page->add_new_open = false;
                    } else if (chrome) {
                        app_chrome_notify(chrome, ui, "Could not queue New menu file type.", CUI_TONE_DANGER);
                    }
                }
            }
        }
    }
}

/* ---------------- Bottom Activity Bar ---------------- */

static void draw_activity_bar(ctxmenu_page_state *page, cui_ctx *ui, float pad_x) {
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
            snprintf(msg, sizeof msg, "Updating Windows context menu…");
        }
        cui_text(ui, msg, .font = CUI_FONT_MEDIUM, .size = 12, .nowrap = true);
        cui_spacer(ui);
        cui_progress(ui, 0.0f, .indeterminate = true, .width = CUI_PX(88), .height = 5);
    }
}

/* ---------------- Main Page Draw ---------------- */

void ctxmenu_page_draw(ctxmenu_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    if (!page || !ui) return;
    sync_service_state(page, ui, chrome, true);

    float pad_x = narrow ? 14.0f : 22.0f;
    float vp_w = cui_viewport_size(ui).x;
    bool compact_bar = narrow || vp_w < 1080.0f;

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL) {
        /* Top tab bar + contextual actions */
        cui_row(ui, .width = CUI_FILL, .pad_x = pad_x, .pad_y = 8,
                .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
            char t_verbs[32], t_exts[32], t_st[32], t_new[32];

            if (page->status.verbs_loaded) {
                size_t vis_verbs = 0;
                for (size_t i = 0; i < page->verbs.count; ++i) {
                    if (!page->verbs.items[i].programmatic_only || page->verbs_show_programmatic) vis_verbs++;
                }
                snprintf(t_verbs, sizeof t_verbs, "Shell Verbs (%zu)", vis_verbs);
            } else {
                snprintf(t_verbs, sizeof t_verbs, "Shell Verbs");
            }

            if (page->status.exts_loaded)
                snprintf(t_exts, sizeof t_exts, "Extensions (%zu)", page->exts.count);
            else
                snprintf(t_exts, sizeof t_exts, "Extensions");

            if (page->status.sendto_loaded)
                snprintf(t_st, sizeof t_st, "Send To (%zu)", page->sendto.count);
            else
                snprintf(t_st, sizeof t_st, "Send To");

            if (page->status.shellnew_loaded)
                snprintf(t_new, sizeof t_new, "New Menu (%zu)", page->shellnew.count);
            else
                snprintf(t_new, sizeof t_new, "New Menu");

            const char *tab_labels[CTXMENU_TAB_COUNT] = { t_verbs, t_exts, t_st, t_new };
            static const char *const tab_icons[CTXMENU_TAB_COUNT] = {
                CUI_ICON_TERMINAL, CUI_ICON_LAYERS, CUI_ICON_SEND, CUI_ICON_FILE_TEXT
            };

            cui_tabs(ui, "ctxmenu-tabs", tab_labels, CTXMENU_TAB_COUNT, &page->active_tab,
                     .variant = CUI_TABS_PILL, .icons = tab_icons);

            cui_spacer(ui);

            cui_row(ui, .gap = 6, .align = CUI_ALIGN_CENTER) {
                bool active_busy =
                    (page->active_tab == CTXMENU_TAB_VERBS && page->status.verbs_busy) ||
                    (page->active_tab == CTXMENU_TAB_EXTS && page->status.exts_busy) ||
                    (page->active_tab == CTXMENU_TAB_SENDTO && page->status.sendto_busy) ||
                    (page->active_tab == CTXMENU_TAB_NEWMENU && page->status.shellnew_busy);

                if (page->active_tab == CTXMENU_TAB_VERBS) {
                    if (cui_button(ui, compact_bar ? "Add" : "Add Entry", .icon = CUI_ICON_PLUS,
                                   .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM,
                                   .tooltip = "Add a custom right-click action or cascading submenu")) {
                        open_add_verb_dialog(page, 0);
                    }
                } else if (page->active_tab == CTXMENU_TAB_SENDTO) {
                    if (cui_button(ui, compact_bar ? "Add" : "Add Shortcut", .icon = CUI_ICON_PLUS,
                                   .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM,
                                   .tooltip = "Add an application or folder shortcut to Send To")) {
                        open_add_sendto_dialog(page);
                    }
                    if (cui_icon_button(ui, CUI_ICON_FOLDER_OPEN, .size = CUI_SIZE_SM,
                                        .tooltip = "Open Windows SendTo folder (shell:sendto)")) {
                        ctxmenu_service_open_sendto_folder();
                    }
                } else if (page->active_tab == CTXMENU_TAB_NEWMENU) {
                    if (cui_button(ui, compact_bar ? "Add" : "Add File Type", .icon = CUI_ICON_PLUS,
                                   .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM,
                                   .tooltip = "Add a new file extension to the New > context submenu")) {
                        open_add_new_dialog(page);
                    }
                }

                if (compact_bar) {
                    if (cui_icon_button(ui, CUI_ICON_REFRESH_CW, .size = CUI_SIZE_SM,
                                        .loading = active_busy,
                                        .tooltip = "Refresh current tab")) {
                        if (page->active_tab == CTXMENU_TAB_VERBS)
                            ctxmenu_service_request_scan_verbs(page->service);
                        else if (page->active_tab == CTXMENU_TAB_EXTS)
                            ctxmenu_service_request_scan_exts(page->service);
                        else if (page->active_tab == CTXMENU_TAB_SENDTO)
                            ctxmenu_service_request_scan_sendto(page->service);
                        else
                            ctxmenu_service_request_scan_shellnew(page->service);
                    }
                } else {
                    if (cui_button(ui, "Refresh", .icon = CUI_ICON_REFRESH_CW,
                                   .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                                   .loading = active_busy,
                                   .tooltip = "Refresh current tab")) {
                        if (page->active_tab == CTXMENU_TAB_VERBS)
                            ctxmenu_service_request_scan_verbs(page->service);
                        else if (page->active_tab == CTXMENU_TAB_EXTS)
                            ctxmenu_service_request_scan_exts(page->service);
                        else if (page->active_tab == CTXMENU_TAB_SENDTO)
                            ctxmenu_service_request_scan_sendto(page->service);
                        else
                            ctxmenu_service_request_scan_shellnew(page->service);
                    }
                }

                if (cui_icon_button(ui, CUI_ICON_DOWNLOAD, .size = CUI_SIZE_SM,
                                    .tooltip = "Export JSON snapshot (Ctrl+S)")) {
                    ctxmenu_page_trigger_export(page, ui, chrome);
                }
            }
        }
        cui_separator(ui);

        /* Active tab body */
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .pad_x = pad_x, .pad_top = 12, .pad_bottom = 12, .gap = 10) {
            draw_style_and_explorer_strip(page, ui, narrow);

            switch (page->active_tab) {
            case CTXMENU_TAB_VERBS:
                draw_verbs_tab(page, ui, chrome, narrow);
                break;
            case CTXMENU_TAB_EXTS:
                draw_exts_tab(page, ui, chrome, narrow);
                break;
            case CTXMENU_TAB_SENDTO:
                draw_sendto_tab(page, ui, chrome, narrow);
                break;
            case CTXMENU_TAB_NEWMENU:
                draw_newmenu_tab(page, ui, chrome, narrow);
                break;
            default:
                page->active_tab = CTXMENU_TAB_VERBS;
                draw_verbs_tab(page, ui, chrome, narrow);
                break;
            }
        }

        draw_activity_bar(page, ui, pad_x);
    }

    draw_inspector_sheet(page, ui, chrome, narrow);
    draw_add_verb_dialog(page, ui, chrome);
    draw_add_subitem_dialog(page, ui, chrome);
    draw_add_sendto_dialog(page, ui, chrome);
    draw_add_new_dialog(page, ui, chrome);
}

/* ---------------- Command Palette Integration ---------------- */

static void cmd_refresh_all(cui_ctx *ui, void *user) {
    (void)ui;
    ctxmenu_page_state *page = user;
    if (page && page->service) ctxmenu_service_request_scan_all(page->service);
}

static void cmd_add_verb(cui_ctx *ui, void *user) {
    (void)ui;
    ctxmenu_page_state *page = user;
    if (page) {
        page->active_tab = CTXMENU_TAB_VERBS;
        open_add_verb_dialog(page, 0);
    }
}

static void cmd_add_submenu(cui_ctx *ui, void *user) {
    (void)ui;
    ctxmenu_page_state *page = user;
    if (page) {
        page->active_tab = CTXMENU_TAB_VERBS;
        open_add_verb_dialog(page, 1);
    }
}

static void cmd_add_sendto(cui_ctx *ui, void *user) {
    (void)ui;
    ctxmenu_page_state *page = user;
    if (page) {
        page->active_tab = CTXMENU_TAB_SENDTO;
        open_add_sendto_dialog(page);
    }
}

static void cmd_add_new(cui_ctx *ui, void *user) {
    (void)ui;
    ctxmenu_page_state *page = user;
    if (page) {
        page->active_tab = CTXMENU_TAB_NEWMENU;
        open_add_new_dialog(page);
    }
}

static void cmd_restart_explorer(cui_ctx *ui, void *user) {
    (void)ui;
    ctxmenu_page_state *page = user;
    if (page && page->service) ctxmenu_service_restart_explorer(page->service);
}

static void cmd_open_sendto(cui_ctx *ui, void *user) {
    (void)ui; (void)user;
    ctxmenu_service_open_sendto_folder();
}

static void cmd_export(cui_ctx *ui, void *user) {
    ctxmenu_page_state *page = user;
    if (page && ui) ctxmenu_page_trigger_export(page, ui, NULL);
}

void ctxmenu_page_provide_palette_commands(ctxmenu_page_state *page, app_palette_builder *builder) {
    if (!page || !builder) return;
    app_palette_add(builder, &(app_palette_command){
        .title = "Context Menu: Refresh All",
        .icon = CUI_ICON_REFRESH_CW,
        .group = "Context Menu",
        .on_trigger = cmd_refresh_all,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Context Menu: Add Custom Shell Verb…",
        .icon = CUI_ICON_PLUS,
        .group = "Context Menu",
        .on_trigger = cmd_add_verb,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Context Menu: Create Cascading Submenu…",
        .icon = CUI_ICON_LIST,
        .group = "Context Menu",
        .on_trigger = cmd_add_submenu,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Context Menu: Add Send To Shortcut…",
        .icon = CUI_ICON_SEND,
        .group = "Context Menu",
        .on_trigger = cmd_add_sendto,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Context Menu: Add New Menu File Type…",
        .icon = CUI_ICON_FILE_TEXT,
        .group = "Context Menu",
        .on_trigger = cmd_add_new,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Context Menu: Restart Windows Explorer",
        .icon = CUI_ICON_REFRESH_CW,
        .group = "Context Menu",
        .on_trigger = cmd_restart_explorer,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Context Menu: Open SendTo Folder (shell:sendto)",
        .icon = CUI_ICON_FOLDER_OPEN,
        .group = "Context Menu",
        .on_trigger = cmd_open_sendto,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Context Menu: Export JSON Snapshot…",
        .icon = CUI_ICON_DOWNLOAD,
        .group = "Context Menu",
        .on_trigger = cmd_export,
        .user = page,
    });
}
