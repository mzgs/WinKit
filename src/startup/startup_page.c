#include "startup_page.h"
#include "winkit_common.h"
#include <cui/cui_app.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- Scratch & Lookup Helpers ---------------- */

static bool ensure_view_scratch(startup_page_state *page, size_t needed) {
    if (needed <= page->view_cap) return true;
    size_t next = page->view_cap ? page->view_cap * 2 : 64;
    while (next < needed) next *= 2;
    int *idx = realloc(page->view_indices, next * sizeof(int));
    if (!idx) return false;
    page->view_indices = idx;
    page->view_cap = next;
    return true;
}

static const startup_item *find_startup_by_id(const startup_page_state *page, const char *id) {
    if (!page || !id || !id[0]) return NULL;
    for (size_t i = 0; i < page->startups.count; ++i) {
        if (winkit_str_eq_ci(page->startups.items[i].id, id)) return &page->startups.items[i];
    }
    return NULL;
}

static const sched_task_item *find_task_by_path(const startup_page_state *page, const char *path) {
    if (!page || !path || !path[0]) return NULL;
    for (size_t i = 0; i < page->tasks.count; ++i) {
        if (winkit_str_eq_ci(page->tasks.items[i].full_path, path)) return &page->tasks.items[i];
    }
    return NULL;
}

static const win_service_item *find_service_by_name(const startup_page_state *page, const char *name) {
    if (!page || !name || !name[0]) return NULL;
    for (size_t i = 0; i < page->services.count; ++i) {
        if (winkit_str_eq_ci(page->services.items[i].name, name)) return &page->services.items[i];
    }
    return NULL;
}

static const win_process_item *find_process_by_pid(const startup_page_state *page, uint32_t pid) {
    if (!page) return NULL;
    for (size_t i = 0; i < page->processes.count; ++i) {
        if (page->processes.items[i].pid == pid) return &page->processes.items[i];
    }
    return NULL;
}

static int start_type_to_select_idx(win_service_start_type st) {
    switch (st) {
    case SVC_START_AUTO:         return 0;
    case SVC_START_AUTO_DELAYED: return 1;
    case SVC_START_MANUAL:       return 2;
    case SVC_START_DISABLED:     return 3;
    default:                     return 2;
    }
}

static win_service_start_type select_idx_to_start_type(int idx) {
    switch (idx) {
    case 0:  return SVC_START_AUTO;
    case 1:  return SVC_START_AUTO_DELAYED;
    case 2:  return SVC_START_MANUAL;
    case 3:  return SVC_START_DISABLED;
    default: return SVC_START_MANUAL;
    }
}

static const char *active_tab_slug(int tab) {
    switch (tab) {
    case STARTUP_TAB_TASKS:     return "tasks";
    case STARTUP_TAB_SERVICES:  return "services";
    case STARTUP_TAB_PROCESSES: return "processes";
    default:                    return "startup";
    }
}

static void trigger_relaunch_admin(const startup_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    if (chrome) {
        app_chrome_relaunch_as_admin(chrome, ui, active_tab_slug(page ? page->active_tab : 0));
    }
}

static void open_inspect_startup(startup_page_state *page, const startup_item *it) {
    if (!page || !it) return;
    page->inspect_kind = STARTUP_INSPECT_STARTUP;
    snprintf(page->inspect_key, sizeof page->inspect_key, "%s", it->id);
    page->inspect_pid = 0;
    page->inspector_open = true;
}

static void open_inspect_task(startup_page_state *page, const sched_task_item *t) {
    if (!page || !t) return;
    page->inspect_kind = STARTUP_INSPECT_TASK;
    snprintf(page->inspect_key, sizeof page->inspect_key, "%s", t->full_path);
    page->inspect_pid = 0;
    page->inspector_open = true;
}

static void open_inspect_service(startup_page_state *page, const win_service_item *s) {
    if (!page || !s) return;
    page->inspect_kind = STARTUP_INSPECT_SERVICE;
    snprintf(page->inspect_key, sizeof page->inspect_key, "%s", s->name);
    page->inspect_pid = 0;
    page->inspect_svc_start_idx = start_type_to_select_idx(s->start_type);
    snprintf(page->inspect_svc_start_for, sizeof page->inspect_svc_start_for, "%s", s->name);
    page->inspector_open = true;
}

static void open_inspect_process(startup_page_state *page, const win_process_item *p) {
    if (!page || !p) return;
    page->inspect_kind = STARTUP_INSPECT_PROCESS;
    snprintf(page->inspect_key, sizeof page->inspect_key, "%s", p->name);
    page->inspect_pid = p->pid;
    page->inspect_proc_ctrl_pid = p->pid;
    page->inspect_proc_prio_idx = startup_priority_class_to_index(p->priority_class);
    page->inspect_proc_affinity = p->affinity_mask;
    page->inspect_proc_synced_prio = p->priority_class;
    page->inspect_proc_synced_affinity = p->affinity_mask;
    page->inspector_open = true;
}

static void open_add_startup_dialog(startup_page_state *page) {
    if (!page) return;
    page->add_name[0] = '\0';
    page->add_exe[0] = '\0';
    page->add_args[0] = '\0';
    page->add_scope = 0;
    page->add_error[0] = '\0';
    page->add_dialog_open = true;
}

static void draw_search_input(startup_page_state *page, cui_ctx *ui, const char *id,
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
        cui_text(ui, label, .size = 11, .color = CUI_COLOR_TEXT_MUTED, .width = CUI_PX(112));
        cui_text(ui, (value && value[0]) ? value : "—",
                 .font = mono ? CUI_FONT_MONO : CUI_FONT_BODY,
                 .size = mono ? 11.0f : 12.0f,
                 .color = (value && value[0]) ? CUI_COLOR_FOREGROUND : CUI_COLOR_TEXT_MUTED,
                 .selectable = true,
                 .width = CUI_FILL);
    }
}

static cui_tone sched_state_tone(sched_task_state st) {
    switch (st) {
    case SCHED_STATE_RUNNING:  return CUI_TONE_SUCCESS;
    case SCHED_STATE_READY:    return CUI_TONE_INFO;
    case SCHED_STATE_QUEUED:   return CUI_TONE_WARNING;
    case SCHED_STATE_DISABLED: return CUI_TONE_NEUTRAL;
    default:                   return CUI_TONE_NEUTRAL;
    }
}

static cui_tone svc_state_tone(win_service_state st) {
    switch (st) {
    case SVC_STATE_RUNNING:          return CUI_TONE_SUCCESS;
    case SVC_STATE_START_PENDING:
    case SVC_STATE_STOP_PENDING:
    case SVC_STATE_CONTINUE_PENDING:
    case SVC_STATE_PAUSE_PENDING:    return CUI_TONE_INFO;
    case SVC_STATE_PAUSED:           return CUI_TONE_WARNING;
    default:                         return CUI_TONE_NEUTRAL;
    }
}

static cui_tone svc_start_tone(win_service_start_type st) {
    switch (st) {
    case SVC_START_AUTO:         return CUI_TONE_INFO;
    case SVC_START_AUTO_DELAYED: return CUI_TONE_TEAL;
    case SVC_START_MANUAL:       return CUI_TONE_NEUTRAL;
    case SVC_START_DISABLED:     return CUI_TONE_WARNING;
    default:                     return CUI_TONE_NEUTRAL;
    }
}

static int sig_status_rank(winkit_sig_status st) {
    switch (st) {
    case WINKIT_SIG_INVALID:      return 0;
    case WINKIT_SIG_UNSIGNED:     return 1;
    case WINKIT_SIG_SIGNED_VALID: return 2;
    case WINKIT_SIG_NOT_FOUND:    return 3;
    default:                      return 4;
    }
}

static void draw_sig_badge_cell(cui_ctx *ui, winkit_sig_status st, const char *signer) {
    switch (st) {
    case WINKIT_SIG_SIGNED_VALID:
        cui_badge(ui, "Signed", .tone = CUI_TONE_SUCCESS, .size = CUI_SIZE_SM);
        if (signer && signer[0]) {
            char tip[192];
            snprintf(tip, sizeof tip, "Verified: %s", signer);
            cui_tooltip(ui, tip);
        }
        break;
    case WINKIT_SIG_UNSIGNED:
        cui_badge(ui, "Unsigned", .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
        cui_tooltip(ui, "No valid Authenticode or Windows catalog signature found");
        break;
    case WINKIT_SIG_INVALID:
        cui_badge(ui, "Invalid", .tone = CUI_TONE_DANGER, .size = CUI_SIZE_SM);
        if (signer && signer[0]) {
            char tip[192];
            snprintf(tip, sizeof tip, "Invalid or untrusted signature (%s)", signer);
            cui_tooltip(ui, tip);
        } else {
            cui_tooltip(ui, "Digital signature failed verification");
        }
        break;
    default:
        cui_text(ui, "—", .size = 11, .color = CUI_COLOR_TEXT_MUTED);
        break;
    }
}

static void draw_sig_badge_header(cui_ctx *ui, winkit_sig_status st, const char *signer) {
    if (st == WINKIT_SIG_SIGNED_VALID || st == WINKIT_SIG_UNSIGNED || st == WINKIT_SIG_INVALID) {
        draw_sig_badge_cell(ui, st, signer);
    }
}

static const char *startup_delete_confirm_desc(startup_source src) {
    if (startup_source_is_folder(src)) {
        return "Moves the shortcut/file to the Recycle Bin.";
    }
    if (src == STARTUP_SRC_IFEO) {
        return "Deletes the Debugger redirect value from this Image File Execution Options key.";
    }
    if (src == STARTUP_SRC_BHO) {
        return "Deletes this Browser Helper Object CLSID registration from the Windows Registry.";
    }
    return "Deletes this Run value from the Windows Registry.";
}

/* ---------------- Service Synchronization ---------------- */

static void sync_service_state(startup_page_state *page, cui_ctx *ui, app_chrome *chrome,
                               bool start_if_needed) {
    if (!page || !page->service) return;

    if (start_if_needed && !page->initial_scan_started && !page->screenshot_mode) {
        page->initial_scan_started = true;
        startup_service_request_scan_startup(page->service);
        startup_service_request_scan_services(page->service);
        startup_service_request_scan_tasks(page->service);
        if (page->active_tab == STARTUP_TAB_PROCESSES) {
            startup_service_request_scan_processes(page->service);
        }
    }

    startup_service_get_status(page->service, &page->status);

    if (start_if_needed && !page->screenshot_mode &&
        page->active_tab == STARTUP_TAB_PROCESSES &&
        !page->status.processes_loaded && !page->status.processes_busy) {
        startup_service_request_scan_processes(page->service);
        if (ui) page->procs_last_poll_time = cui_time(ui);
        startup_service_get_status(page->service, &page->status);
    }

    if (page->status.startup_gen != page->synced_startup_gen) {
        page->synced_startup_gen = page->status.startup_gen;
        startup_service_copy_startups(page->service, &page->startups);
    }
    if (page->status.tasks_gen != page->synced_tasks_gen) {
        page->synced_tasks_gen = page->status.tasks_gen;
        startup_service_copy_tasks(page->service, &page->tasks);
    }
    if (page->status.services_gen != page->synced_services_gen) {
        page->synced_services_gen = page->status.services_gen;
        startup_service_copy_services(page->service, &page->services);
    }
    if (page->status.processes_gen != page->synced_processes_gen) {
        page->synced_processes_gen = page->status.processes_gen;
        startup_service_copy_processes(page->service, &page->processes);
        if (ui) page->procs_last_poll_time = cui_time(ui);
    }

    startup_event ev;
    while (startup_service_pop_event(page->service, &ev)) {
        if (chrome && ui) {
            cui_tone tone = (ev.level == STARTUP_EVENT_OK)   ? CUI_TONE_SUCCESS
                          : (ev.level == STARTUP_EVENT_WARN) ? CUI_TONE_WARNING
                                                             : CUI_TONE_DANGER;
            app_chrome_notify(chrome, ui, ev.message, tone);
        }
    }

    if (ui && startup_service_is_busy(page->service)) {
        cui_request_wakeup(ui, 0.08f);
    }
}

static void schedule_processes_live_poll(startup_page_state *page, cui_ctx *ui) {
    if (!page || !ui || !page->service || page->screenshot_mode) return;
    if (page->active_tab != STARTUP_TAB_PROCESSES || !page->procs_live_monitoring) return;

    if (startup_service_is_busy(page->service)) {
        cui_request_wakeup(ui, 0.08f);
        return;
    }

    if (!page->status.processes_loaded) {
        startup_service_request_scan_processes(page->service);
        page->procs_last_poll_time = cui_time(ui);
        cui_request_wakeup(ui, 0.08f);
        return;
    }

    double now = cui_time(ui);
    double interval = page->status.has_cpu_sample ? 1.0 : 0.35;
    double elapsed = now - page->procs_last_poll_time;
    if (elapsed < 0.0 || elapsed >= interval) {
        startup_service_request_scan_processes(page->service);
        page->procs_last_poll_time = now;
        cui_request_wakeup(ui, 0.08f);
    } else {
        float wait = (float)(interval - elapsed);
        if (wait < 0.05f) wait = 0.05f;
        if (wait > 1.05f) wait = 1.05f;
        cui_request_wakeup(ui, wait);
    }
}

/* ---------------- Lifecycle ---------------- */

void startup_page_init(startup_page_state *page, bool screenshot_mode) {
    if (!page) return;
    memset(page, 0, sizeof *page);
    page->screenshot_mode = screenshot_mode;
    page->active_tab = STARTUP_TAB_STARTUP;

    page->startup_sort.column = 0;
    page->startup_sort.descending = false;
    page->tasks_sort.column = 0;
    page->tasks_sort.descending = false;
    page->services_sort.column = 1; /* Status first so Running rises cleanly */
    page->services_sort.descending = false;
    page->procs_live_monitoring = true;
    page->procs_sort.column = 2; /* CPU % descending (with Memory tie-breaker) */
    page->procs_sort.descending = true;

    startup_item_list_init(&page->startups);
    sched_task_list_init(&page->tasks);
    win_service_list_init(&page->services);
    win_process_list_init(&page->processes);

    page->service = startup_service_create();
    if (page->service) {
        startup_service_get_status(page->service, &page->status);
    }
}

void startup_page_shutdown(startup_page_state *page) {
    if (!page) return;
    if (page->service) {
        startup_service_destroy(page->service);
        page->service = NULL;
    }
    startup_item_list_free(&page->startups);
    sched_task_list_free(&page->tasks);
    win_service_list_free(&page->services);
    win_process_list_free(&page->processes);
    free(page->view_indices);
    memset(page, 0, sizeof *page);
}

void startup_page_tick_background(startup_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    sync_service_state(page, ui, chrome, false);
}

void startup_page_focus_search(startup_page_state *page) {
    if (page) page->focus_search_pending = true;
}

const char *startup_page_sidebar_badge(startup_page_state *page) {
    if (!page) return NULL;
    size_t pending = page->status.queued_actions + (page->status.action_busy ? 1 : 0);
    if (pending > 0) {
        snprintf(page->badge_buf, sizeof page->badge_buf, "%zu", pending);
        return page->badge_buf;
    }
    if (!page->status.startup_loaded) return NULL;
    size_t enabled = 0;
    for (size_t i = 0; i < page->startups.count; ++i) {
        if (page->startups.items[i].enabled) enabled++;
    }
    if (enabled == 0) return NULL;
    if (enabled > 99) snprintf(page->badge_buf, sizeof page->badge_buf, "99+");
    else snprintf(page->badge_buf, sizeof page->badge_buf, "%zu", enabled);
    return page->badge_buf;
}

void startup_page_trigger_export(startup_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    if (!page || !ui) return;
    char path[4096] = { 0 };
    if (!cui_app_file_dialog(NULL, &(cui_file_dialog_opts){
            .kind = CUI_FILE_SAVE,
            .title = "Export Startup & Services Snapshot",
            .filter_name = "JSON",
            .filter = "json",
            .default_name = "winkit-startup-services.json",
        }, path, sizeof path)) {
        return;
    }
    char *json = startup_export_snapshot_json(&page->startups, &page->tasks,
                                              &page->services, &page->processes);
    bool ok = json && startup_service_write_utf8_file(path, json);
    free(json);
    if (chrome) {
        app_chrome_notify(chrome, ui,
                          ok ? "Exported Startup & Services snapshot."
                             : "Could not export snapshot file.",
                          ok ? CUI_TONE_SUCCESS : CUI_TONE_DANGER);
    }
}

/* ---------------- Sorting Comparators ---------------- */

typedef struct {
    const startup_item_list *startups;
    const sched_task_list *tasks;
    const win_service_list *services;
    const win_process_list *processes;
    int col;
    bool desc;
} sort_ctx;

static sort_ctx g_sort;

static int cmp_startup_idx(const void *pa, const void *pb) {
    int ia = *(const int *)pa;
    int ib = *(const int *)pb;
    const startup_item *a = &g_sort.startups->items[ia];
    const startup_item *b = &g_sort.startups->items[ib];
    int cmp = 0;
    switch (g_sort.col) {
    case 0: cmp = winkit_str_cmp_ci(a->name, b->name); break;
    case 1: cmp = (int)a->source - (int)b->source; break;
    case 2: cmp = sig_status_rank(a->sig_status) - sig_status_rank(b->sig_status); break;
    case 3: cmp = winkit_str_cmp_ci(a->command, b->command); break;
    case 4:
        cmp = (a->enabled == b->enabled) ? 0 : (a->enabled ? -1 : 1);
        break;
    default: cmp = winkit_str_cmp_ci(a->name, b->name); break;
    }
    if (cmp == 0) cmp = winkit_str_cmp_ci(a->name, b->name);
    if (cmp == 0) cmp = ia - ib;
    return g_sort.desc ? -cmp : cmp;
}

static int task_state_rank(sched_task_state st) {
    switch (st) {
    case SCHED_STATE_RUNNING:  return 0;
    case SCHED_STATE_QUEUED:   return 1;
    case SCHED_STATE_READY:    return 2;
    case SCHED_STATE_DISABLED: return 3;
    default:                   return 4;
    }
}

static int cmp_task_idx(const void *pa, const void *pb) {
    int ia = *(const int *)pa;
    int ib = *(const int *)pb;
    const sched_task_item *a = &g_sort.tasks->items[ia];
    const sched_task_item *b = &g_sort.tasks->items[ib];
    int cmp = 0;
    switch (g_sort.col) {
    case 0: cmp = winkit_str_cmp_ci(a->name, b->name); break;
    case 1: cmp = winkit_str_cmp_ci(a->triggers, b->triggers); break;
    case 2: cmp = sig_status_rank(a->sig_status) - sig_status_rank(b->sig_status); break;
    case 3: cmp = task_state_rank(a->state) - task_state_rank(b->state); break;
    case 4: cmp = strcmp(a->next_run[0] ? a->next_run : "~", b->next_run[0] ? b->next_run : "~"); break;
    case 5: cmp = strcmp(a->last_run[0] ? a->last_run : " ", b->last_run[0] ? b->last_run : " "); break;
    default: cmp = winkit_str_cmp_ci(a->name, b->name); break;
    }
    if (cmp == 0) cmp = winkit_str_cmp_ci(a->name, b->name);
    if (cmp == 0) cmp = ia - ib;
    return g_sort.desc ? -cmp : cmp;
}

static int svc_state_rank(win_service_state st) {
    switch (st) {
    case SVC_STATE_RUNNING:          return 0;
    case SVC_STATE_START_PENDING:
    case SVC_STATE_STOP_PENDING:
    case SVC_STATE_CONTINUE_PENDING:
    case SVC_STATE_PAUSE_PENDING:    return 1;
    case SVC_STATE_PAUSED:           return 2;
    case SVC_STATE_STOPPED:          return 3;
    default:                         return 4;
    }
}

static int cmp_service_idx(const void *pa, const void *pb) {
    int ia = *(const int *)pa;
    int ib = *(const int *)pb;
    const win_service_item *a = &g_sort.services->items[ia];
    const win_service_item *b = &g_sort.services->items[ib];
    int cmp = 0;
    switch (g_sort.col) {
    case 0: cmp = winkit_str_cmp_ci(a->display_name, b->display_name); break;
    case 1: cmp = svc_state_rank(a->state) - svc_state_rank(b->state); break;
    case 2: cmp = (int)a->start_type - (int)b->start_type; break;
    case 3: cmp = sig_status_rank(a->sig_status) - sig_status_rank(b->sig_status); break;
    case 4: cmp = (a->pid < b->pid) ? -1 : (a->pid > b->pid ? 1 : 0); break;
    default: cmp = winkit_str_cmp_ci(a->display_name, b->display_name); break;
    }
    if (cmp == 0) cmp = winkit_str_cmp_ci(a->display_name, b->display_name);
    if (cmp == 0) cmp = ia - ib;
    return g_sort.desc ? -cmp : cmp;
}

static int cmp_proc_idx(const void *pa, const void *pb) {
    int ia = *(const int *)pa;
    int ib = *(const int *)pb;
    const win_process_item *a = &g_sort.processes->items[ia];
    const win_process_item *b = &g_sort.processes->items[ib];
    int cmp = 0;
    switch (g_sort.col) {
    case 0: cmp = winkit_str_cmp_ci(a->name, b->name); break;
    case 1: cmp = (a->pid < b->pid) ? -1 : (a->pid > b->pid ? 1 : 0); break;
    case 2: {
        float ca = a->has_cpu_percent ? a->cpu_percent : -1.0f;
        float cb = b->has_cpu_percent ? b->cpu_percent : -1.0f;
        cmp = (ca < cb) ? -1 : (ca > cb ? 1 : 0);
        if (cmp == 0) {
            cmp = (a->working_set_bytes < b->working_set_bytes) ? -1
                : (a->working_set_bytes > b->working_set_bytes ? 1 : 0);
        }
        break;
    }
    case 3: cmp = (a->working_set_bytes < b->working_set_bytes) ? -1
                : (a->working_set_bytes > b->working_set_bytes ? 1 : 0); break;
    case 4: cmp = sig_status_rank(a->sig_status) - sig_status_rank(b->sig_status); break;
    case 5: cmp = (a->thread_count < b->thread_count) ? -1
                : (a->thread_count > b->thread_count ? 1 : 0); break;
    case 6: cmp = (a->cpu_time_ms < b->cpu_time_ms) ? -1
                : (a->cpu_time_ms > b->cpu_time_ms ? 1 : 0); break;
    default: cmp = winkit_str_cmp_ci(a->name, b->name); break;
    }
    if (cmp == 0) cmp = winkit_str_cmp_ci(a->name, b->name);
    if (cmp == 0) cmp = (a->pid < b->pid) ? -1 : (a->pid > b->pid ? 1 : 0);
    return g_sort.desc ? -cmp : cmp;
}

/* ---------------- Admin Notice Strip ---------------- */

static void draw_admin_notice(const startup_page_state *page, cui_ctx *ui, app_chrome *chrome,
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

/* ---------------- Tab 0: Startup Apps & Autoruns ---------------- */

static void draw_startup_tab(startup_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    (void)narrow;
    size_t enabled_cnt = 0, disabled_cnt = 0, missing_cnt = 0, machine_cnt = 0;
    size_t unsigned_cnt = 0, nonstandard_cnt = 0;
    for (size_t i = 0; i < page->startups.count; ++i) {
        const startup_item *it = &page->startups.items[i];
        if (it->enabled) enabled_cnt++; else disabled_cnt++;
        if (it->target_missing) missing_cnt++;
        if (it->needs_admin) machine_cnt++;
        if (startup_sig_is_unsigned(it->sig_status)) unsigned_cnt++;
        if (it->is_nonstandard) nonstandard_cnt++;
    }

    /* Compact summary strip */
    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
        char buf[64];
        snprintf(buf, sizeof buf, "%zu Enabled", enabled_cnt);
        cui_badge(ui, buf, .tone = CUI_TONE_SUCCESS, .dot = true, .size = CUI_SIZE_SM);
        snprintf(buf, sizeof buf, "%zu Disabled", disabled_cnt);
        cui_badge(ui, buf, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
        if (machine_cnt > 0) {
            snprintf(buf, sizeof buf, "%zu Machine-wide", machine_cnt);
            cui_badge(ui, buf, .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
        }
        if (unsigned_cnt > 0) {
            snprintf(buf, sizeof buf, "%zu Unsigned", unsigned_cnt);
            cui_badge(ui, buf, .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
        }
        if (nonstandard_cnt > 0) {
            snprintf(buf, sizeof buf, "%zu Non-Standard", nonstandard_cnt);
            cui_badge(ui, buf, .tone = CUI_TONE_DANGER, .icon = CUI_ICON_TRIANGLE_ALERT,
                      .size = CUI_SIZE_SM);
        }
        if (missing_cnt > 0) {
            snprintf(buf, sizeof buf, "%zu Missing Target%s", missing_cnt, missing_cnt == 1 ? "" : "s");
            cui_badge(ui, buf, .tone = CUI_TONE_WARNING, .icon = CUI_ICON_TRIANGLE_ALERT,
                      .size = CUI_SIZE_SM);
        }
        cui_spacer(ui);
        if (page->status.startup_loaded && cui_viewport_size(ui).x >= 1040.0f) {
            cui_muted(ui, "Run, Folders, UWP, Winlogon, IFEO & BHO");
        }
    }

    if (!page->status.is_admin && machine_cnt > 0) {
        draw_admin_notice(page, ui, chrome,
                          "Machine-wide (HKLM / All Users / IFEO / BHO) startup entries require Administrator privileges to modify.");
    }

    /* Filter toolbar */
    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
        cui_box(ui, .width = CUI_FILL, .min_width = 150.0f) {
            draw_search_input(page, ui, "startup-search",
                              page->startup_filter, sizeof page->startup_filter,
                              "Filter startup entries…");
        }
        static const char *const st_items[] = { "All", "Enabled", "Disabled" };
        cui_segmented(ui, "startup-status-filter", st_items, 3,
                      &page->startup_status_filter, .size = CUI_SIZE_SM);

        static const char *const src_items[] = {
            "All Sources", "Registry", "Folders", "Store Apps", "Winlogon / IFEO / BHO"
        };
        cui_select(ui, "startup-src-filter", src_items, 5,
                   &page->startup_source_filter, .width = CUI_PX(156));

        cui_chip(ui, "Unsigned Only", &page->startup_unsigned_only, .icon = CUI_ICON_SHIELD);

        if (missing_cnt > 0) {
            cui_chip(ui, "Missing", &page->startup_missing_only,
                     .icon = CUI_ICON_TRIANGLE_ALERT);
        } else {
            page->startup_missing_only = false;
        }
    }

    if (page->status.startup_busy && !page->status.startup_loaded) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 10,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_spinner(ui, 24);
            cui_secondary(ui, "Scanning startup entries, Winlogon, IFEO, BHO, and verifying signatures…");
        }
        return;
    }

    if (!ensure_view_scratch(page, page->startups.count)) return;
    size_t view_count = 0;
    for (size_t i = 0; i < page->startups.count; ++i) {
        const startup_item *it = &page->startups.items[i];
        if (page->startup_status_filter == 1 && !it->enabled) continue;
        if (page->startup_status_filter == 2 && it->enabled) continue;
        if (page->startup_source_filter == 1 && !startup_source_is_registry(it->source)) continue;
        if (page->startup_source_filter == 2 && !startup_source_is_folder(it->source)) continue;
        if (page->startup_source_filter == 3 && it->source != STARTUP_SRC_UWP) continue;
        if (page->startup_source_filter == 4 && !startup_source_is_advanced_autorun(it->source)) continue;
        if (page->startup_unsigned_only && !startup_sig_is_unsigned(it->sig_status)) continue;
        if (page->startup_missing_only && !it->target_missing) continue;
        if (!winkit_str_contains_ci(it->name, page->startup_filter) &&
            !winkit_str_contains_ci(it->publisher, page->startup_filter) &&
            !winkit_str_contains_ci(it->sig_signer, page->startup_filter) &&
            !winkit_str_contains_ci(it->description, page->startup_filter) &&
            !winkit_str_contains_ci(it->command, page->startup_filter) &&
            !winkit_str_contains_ci(it->location, page->startup_filter) &&
            !winkit_str_contains_ci(startup_source_label(it->source), page->startup_filter)) {
            continue;
        }
        page->view_indices[view_count++] = (int)i;
    }

    if (view_count > 1) {
        g_sort.startups = &page->startups;
        g_sort.col = page->startup_sort.column;
        g_sort.desc = page->startup_sort.descending;
        qsort(page->view_indices, view_count, sizeof(int), cmp_startup_idx);
    }

    if (view_count == 0) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            if (page->startups.count == 0) {
                if (cui_empty_state(ui, "No startup items found",
                                    .icon = CUI_ICON_ZAP,
                                    .description = "No Registry Run keys, Startup Folder items, UWP tasks, or autorun keys were detected.",
                                    .action = "Add Startup Entry")) {
                    open_add_startup_dialog(page);
                }
            } else {
                cui_empty_state(ui, "No matching startup entries",
                                .icon = CUI_ICON_FILTER,
                                .description = "Clear the search or adjust source, status, and Unsigned Only filters.");
            }
        }
        return;
    }

    static const cui_grid_column cols[] = {
        { "Application", 200, CUI_TEXT_LEFT, true,  false, 0 },
        { "Source",      118, CUI_TEXT_LEFT, true,  false, 2 },
        { "Signature",    92, CUI_TEXT_LEFT, true,  false, 3 },
        { "Command",     205, CUI_TEXT_LEFT, true,  false, 4 },
        { "Status",      144, CUI_TEXT_LEFT, true,  false, 1 },
        { "Actions",     116, CUI_TEXT_END,  false, true,  0 },
    };

    int first = 0, last = 0;
    if (cui_data_grid_begin(ui, "startup-entries-grid", cols, 6, (int)view_count, &first, &last,
                            .height = CUI_FILL, .row_height = 46, .striped = true,
                            .sort = &page->startup_sort)) {
        for (int r = first; r < last; ++r) {
            const startup_item *it = &page->startups.items[page->view_indices[r]];
            bool clicked_row = cui_data_grid_row(ui, r);
            bool row_action = false;

            /* Col 0: Application */
            cui_data_grid_cell(ui);
            const char *row_icon =
                (it->is_nonstandard || it->target_missing) ? CUI_ICON_TRIANGLE_ALERT
                : it->source == STARTUP_SRC_IFEO ? CUI_ICON_BUG
                : it->source == STARTUP_SRC_WINLOGON ? CUI_ICON_SHIELD
                : it->source == STARTUP_SRC_BHO ? CUI_ICON_GLOBE
                : it->source == STARTUP_SRC_UWP ? CUI_ICON_PACKAGE
                : startup_source_is_folder(it->source) ? CUI_ICON_FOLDER
                : CUI_ICON_ZAP;
            cui_color row_icon_col =
                it->is_nonstandard ? CUI_COLOR_DANGER
                : (it->target_missing || it->source == STARTUP_SRC_IFEO) ? CUI_COLOR_WARNING
                : CUI_COLOR_TEXT_SECONDARY;
            cui_icon(ui, row_icon, 15, row_icon_col);
            cui_column(ui, .width = CUI_FILL, .gap = 1) {
                cui_text(ui, it->name, .font = CUI_FONT_MEDIUM, .size = 12,
                         .nowrap = true, .width = CUI_FILL);
                const char *sub = it->publisher[0] ? it->publisher
                                : (it->sig_signer[0] ? it->sig_signer
                                : (it->description[0] ? it->description : it->location));
                cui_text(ui, sub, .size = 11, .color = CUI_COLOR_TEXT_MUTED,
                         .nowrap = true, .width = CUI_FILL);
            }

            /* Col 1: Source */
            cui_data_grid_cell(ui);
            cui_tone src_tone =
                it->is_nonstandard ? CUI_TONE_DANGER
                : it->source == STARTUP_SRC_IFEO ? CUI_TONE_WARNING
                : it->source == STARTUP_SRC_WINLOGON ? CUI_TONE_TEAL
                : it->source == STARTUP_SRC_UWP ? CUI_TONE_VIOLET
                : it->needs_admin ? CUI_TONE_INFO : CUI_TONE_NEUTRAL;
            cui_badge(ui, startup_source_short_label(it->source),
                      .icon = it->needs_admin ? CUI_ICON_SHIELD : NULL,
                      .tone = src_tone,
                      .size = CUI_SIZE_SM);

            /* Col 2: Signature */
            cui_data_grid_cell(ui);
            draw_sig_badge_cell(ui, it->sig_status, it->sig_signer);

            /* Col 3: Command */
            cui_data_grid_cell(ui);
            cui_text(ui, it->command[0] ? it->command : "—",
                     .font = CUI_FONT_MONO, .size = 11,
                     .color = it->is_nonstandard ? CUI_COLOR_DANGER
                            : it->target_missing ? CUI_COLOR_WARNING : CUI_COLOR_TEXT_SECONDARY,
                     .nowrap = true, .width = CUI_FILL);

            /* Col 4: Status + Inline Toggle */
            cui_data_grid_cell(ui);
            cui_push_id(ui, it->id);
            bool sw_val = it->enabled;
            bool blocked_admin = it->needs_admin && !page->status.is_admin;
            if (it->can_toggle) {
                if (cui_switch(ui, "##toggle", &sw_val, .disabled = blocked_admin)) {
                    row_action = true;
                    startup_service_set_startup_enabled(page->service, it, sw_val);
                }
                if (blocked_admin) {
                    cui_tooltip(ui, "Requires Administrator privileges");
                }
            }
            if (it->is_nonstandard) {
                cui_badge(ui, "Non-Standard", .tone = CUI_TONE_DANGER,
                          .icon = CUI_ICON_TRIANGLE_ALERT, .size = CUI_SIZE_SM);
            } else if (it->target_missing) {
                cui_badge(ui, "Missing", .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
            } else if (it->source == STARTUP_SRC_WINLOGON) {
                cui_badge(ui, "Protected", .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
            } else if (it->policy_locked) {
                cui_badge(ui, it->enabled ? "Policy On" : "Policy Off",
                          .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
            } else {
                cui_badge(ui, it->enabled ? "Enabled" : "Disabled",
                          .tone = it->enabled ? CUI_TONE_SUCCESS : CUI_TONE_NEUTRAL,
                          .size = CUI_SIZE_SM);
            }
            cui_pop_id(ui);

            /* Col 5: Actions */
            cui_data_grid_cell(ui);
            cui_push_id(ui, it->id);
            cui_spacer(ui);
            if (it->target_path[0] && !it->target_missing) {
                if (cui_icon_button(ui, CUI_ICON_FOLDER_OPEN, .size = CUI_SIZE_SM,
                                    .tooltip = "Open file location")) {
                    row_action = true;
                    startup_service_reveal_in_explorer(it->target_path);
                }
            }
            if (cui_icon_button(ui, CUI_ICON_INFO, .size = CUI_SIZE_SM,
                                .tooltip = "Inspect startup entry")) {
                row_action = true;
                open_inspect_startup(page, it);
            }
            if (it->can_delete) {
                if (cui_icon_button(ui, CUI_ICON_TRASH_2, .size = CUI_SIZE_SM,
                                    .color = CUI_COLOR_DANGER,
                                    .disabled = blocked_admin,
                                    .tooltip = blocked_admin
                                        ? "Requires Administrator privileges to delete"
                                        : "Delete startup entry")) {
                    row_action = true;
                    cui_popover_open(ui, "del-startup");
                }
                if (cui_confirm_popover(ui, "del-startup",
                                        .title = "Remove startup entry?",
                                        .description = startup_delete_confirm_desc(it->source),
                                        .confirm_label = "Remove",
                                        .danger = true)) {
                    row_action = true;
                    startup_service_delete_startup_entry(page->service, it);
                }
            }
            cui_pop_id(ui);

            if (clicked_row && !row_action) {
                open_inspect_startup(page, it);
            }
        }
        cui_data_grid_end(ui);
    }
}

/* ---------------- Tab 1: Scheduled Tasks ---------------- */

static void draw_tasks_tab(startup_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    (void)narrow;
    size_t ready_cnt = 0, running_cnt = 0, disabled_cnt = 0, third_party_cnt = 0, unsigned_cnt = 0;
    for (size_t i = 0; i < page->tasks.count; ++i) {
        const sched_task_item *t = &page->tasks.items[i];
        if (t->state == SCHED_STATE_RUNNING) running_cnt++;
        else if (t->enabled) ready_cnt++;
        else disabled_cnt++;
        if (!t->is_microsoft) third_party_cnt++;
        if (startup_sig_is_unsigned(t->sig_status)) unsigned_cnt++;
    }

    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
        char buf[64];
        if (running_cnt > 0) {
            snprintf(buf, sizeof buf, "%zu Running", running_cnt);
            cui_badge(ui, buf, .tone = CUI_TONE_SUCCESS, .dot = true, .size = CUI_SIZE_SM);
        }
        snprintf(buf, sizeof buf, "%zu Ready", ready_cnt);
        cui_badge(ui, buf, .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
        snprintf(buf, sizeof buf, "%zu Disabled", disabled_cnt);
        cui_badge(ui, buf, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
        snprintf(buf, sizeof buf, "%zu Third-Party", third_party_cnt);
        cui_badge(ui, buf, .tone = CUI_TONE_VIOLET, .size = CUI_SIZE_SM);
        if (unsigned_cnt > 0) {
            snprintf(buf, sizeof buf, "%zu Unsigned", unsigned_cnt);
            cui_badge(ui, buf, .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
        }
        cui_spacer(ui);
        if (page->status.tasks_loaded && cui_viewport_size(ui).x >= 1040.0f) {
            cui_muted(ui, "Windows Task Scheduler 2.0");
        }
    }

    if (!page->status.is_admin) {
        draw_admin_notice(page, ui, chrome,
                          "System and elevated scheduled tasks require Administrator privileges to enable, disable, run, or delete.");
    }

    if (page->status.tasks_error[0]) {
        cui_alert(ui, "Scheduled Tasks scan error",
                  .description = page->status.tasks_error,
                  .tone = CUI_TONE_DANGER);
    }

    /* Filter toolbar */
    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
        cui_box(ui, .width = CUI_FILL, .min_width = 150.0f) {
            draw_search_input(page, ui, "tasks-search",
                              page->tasks_filter, sizeof page->tasks_filter,
                              "Filter scheduled tasks…");
        }
        static const char *const st_items[] = { "All", "Enabled", "Disabled", "Running" };
        cui_segmented(ui, "tasks-status-filter", st_items, 4,
                      &page->tasks_status_filter, .size = CUI_SIZE_SM);

        cui_chip(ui, "Third-Party", &page->tasks_third_party_only, .icon = CUI_ICON_FILTER);
        cui_chip(ui, "Unsigned Only", &page->tasks_unsigned_only, .icon = CUI_ICON_SHIELD);
    }

    if (page->status.tasks_busy && !page->status.tasks_loaded) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 10,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_spinner(ui, 24);
            cui_secondary(ui, "Enumerating Windows Scheduled Tasks…");
        }
        return;
    }

    if (!ensure_view_scratch(page, page->tasks.count)) return;
    size_t view_count = 0;
    for (size_t i = 0; i < page->tasks.count; ++i) {
        const sched_task_item *t = &page->tasks.items[i];
        if (page->tasks_third_party_only && t->is_microsoft) continue;
        if (page->tasks_unsigned_only && !startup_sig_is_unsigned(t->sig_status)) continue;
        if (page->tasks_status_filter == 1 && !t->enabled) continue;
        if (page->tasks_status_filter == 2 && t->enabled) continue;
        if (page->tasks_status_filter == 3 && t->state != SCHED_STATE_RUNNING) continue;
        if (!winkit_str_contains_ci(t->name, page->tasks_filter) &&
            !winkit_str_contains_ci(t->full_path, page->tasks_filter) &&
            !winkit_str_contains_ci(t->author, page->tasks_filter) &&
            !winkit_str_contains_ci(t->sig_signer, page->tasks_filter) &&
            !winkit_str_contains_ci(t->triggers, page->tasks_filter) &&
            !winkit_str_contains_ci(t->command, page->tasks_filter) &&
            !winkit_str_contains_ci(t->description, page->tasks_filter)) {
            continue;
        }
        page->view_indices[view_count++] = (int)i;
    }

    if (view_count > 1) {
        g_sort.tasks = &page->tasks;
        g_sort.col = page->tasks_sort.column;
        g_sort.desc = page->tasks_sort.descending;
        qsort(page->view_indices, view_count, sizeof(int), cmp_task_idx);
    }

    if (view_count == 0) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_empty_state(ui,
                            page->tasks.count == 0 ? "No scheduled tasks found" : "No matching scheduled tasks",
                            .icon = page->tasks.count == 0 ? CUI_ICON_CLOCK : CUI_ICON_FILTER,
                            .description = page->tasks.count == 0
                                ? "Click Refresh to query Windows Task Scheduler."
                                : "Try turning off Third-Party / Unsigned Only or clearing the search filter.");
        }
        return;
    }

    static const cui_grid_column cols[] = {
        { "Task",      230, CUI_TEXT_LEFT, true,  false, 0 },
        { "Triggers",  122, CUI_TEXT_LEFT, true,  false, 3 },
        { "Signature",  90, CUI_TEXT_LEFT, true,  false, 2 },
        { "State",      90, CUI_TEXT_LEFT, true,  false, 1 },
        { "Next Run",  122, CUI_TEXT_LEFT, true,  false, 4 },
        { "Last Run",  122, CUI_TEXT_LEFT, true,  false, 5 },
        { "Actions",   132, CUI_TEXT_END,  false, true,  0 },
    };

    int first = 0, last = 0;
    if (cui_data_grid_begin(ui, "sched-tasks-grid", cols, 7, (int)view_count, &first, &last,
                            .height = CUI_FILL, .row_height = 46, .striped = true,
                            .sort = &page->tasks_sort)) {
        for (int r = first; r < last; ++r) {
            const sched_task_item *t = &page->tasks.items[page->view_indices[r]];
            bool clicked_row = cui_data_grid_row(ui, r);
            bool row_action = false;

            /* Col 0: Task */
            cui_data_grid_cell(ui);
            cui_icon(ui, t->state == SCHED_STATE_RUNNING ? CUI_ICON_PLAY : CUI_ICON_CLOCK,
                     15, t->state == SCHED_STATE_RUNNING ? CUI_COLOR_SUCCESS : CUI_COLOR_TEXT_SECONDARY);
            cui_column(ui, .width = CUI_FILL, .gap = 1) {
                cui_text(ui, t->name, .font = CUI_FONT_MEDIUM, .size = 12,
                         .nowrap = true, .width = CUI_FILL);
                cui_text(ui, t->folder_path, .size = 11, .color = CUI_COLOR_TEXT_MUTED,
                         .nowrap = true, .width = CUI_FILL);
            }

            /* Col 1: Triggers */
            cui_data_grid_cell(ui);
            cui_text(ui, t->triggers, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY,
                     .nowrap = true, .width = CUI_FILL);

            /* Col 2: Signature */
            cui_data_grid_cell(ui);
            draw_sig_badge_cell(ui, t->sig_status, t->sig_signer);

            /* Col 3: State */
            cui_data_grid_cell(ui);
            cui_badge(ui, sched_state_label(t->state),
                      .tone = sched_state_tone(t->state),
                      .dot = (t->state == SCHED_STATE_RUNNING),
                      .size = CUI_SIZE_SM);

            /* Col 4: Next Run */
            cui_data_grid_cell(ui);
            cui_text(ui, t->next_run[0] ? t->next_run : "—", .tabular = true, .size = 11,
                     .color = t->next_run[0] ? CUI_COLOR_TEXT_SECONDARY : CUI_COLOR_TEXT_MUTED,
                     .nowrap = true);

            /* Col 5: Last Run */
            cui_data_grid_cell(ui);
            cui_text(ui, t->last_run[0] ? t->last_run : "—", .tabular = true, .size = 11,
                     .color = t->last_run[0] ? CUI_COLOR_TEXT_SECONDARY : CUI_COLOR_TEXT_MUTED,
                     .nowrap = true);

            /* Col 6: Actions */
            cui_data_grid_cell(ui);
            cui_push_id(ui, t->full_path);
            cui_spacer(ui);
            if (t->state == SCHED_STATE_RUNNING) {
                if (cui_icon_button(ui, CUI_ICON_SQUARE, .size = CUI_SIZE_SM,
                                    .color = CUI_COLOR_WARNING,
                                    .tooltip = "Stop running task")) {
                    row_action = true;
                    startup_service_stop_task(page->service, t->full_path, t->name);
                }
            } else {
                if (cui_icon_button(ui, CUI_ICON_PLAY, .size = CUI_SIZE_SM,
                                    .disabled = !t->enabled,
                                    .tooltip = t->enabled ? "Run task now" : "Enable task before running")) {
                    row_action = true;
                    startup_service_run_task(page->service, t->full_path, t->name);
                }
            }
            if (cui_icon_button(ui, t->enabled ? CUI_ICON_PAUSE : CUI_ICON_CHECK,
                                .size = CUI_SIZE_SM,
                                .tooltip = t->enabled ? "Disable scheduled task" : "Enable scheduled task")) {
                row_action = true;
                startup_service_set_task_enabled(page->service, t->full_path, t->name, !t->enabled);
            }
            if (cui_icon_button(ui, CUI_ICON_INFO, .size = CUI_SIZE_SM,
                                .tooltip = "Inspect task details")) {
                row_action = true;
                open_inspect_task(page, t);
            }
            cui_pop_id(ui);

            if (clicked_row && !row_action) {
                open_inspect_task(page, t);
            }
        }
        cui_data_grid_end(ui);
    }
}

/* ---------------- Tab 2: Windows Services ---------------- */

static void draw_services_tab(startup_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    (void)narrow;
    size_t running_cnt = 0, stopped_cnt = 0, disabled_cnt = 0, third_party_cnt = 0, unsigned_cnt = 0;
    for (size_t i = 0; i < page->services.count; ++i) {
        const win_service_item *s = &page->services.items[i];
        if (s->state == SVC_STATE_RUNNING) running_cnt++;
        else if (s->state == SVC_STATE_STOPPED) stopped_cnt++;
        if (s->start_type == SVC_START_DISABLED) disabled_cnt++;
        if (!s->is_microsoft) third_party_cnt++;
        if (startup_sig_is_unsigned(s->sig_status)) unsigned_cnt++;
    }

    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
        char buf[64];
        snprintf(buf, sizeof buf, "%zu Running", running_cnt);
        cui_badge(ui, buf, .tone = CUI_TONE_SUCCESS, .dot = true, .size = CUI_SIZE_SM);
        snprintf(buf, sizeof buf, "%zu Stopped", stopped_cnt);
        cui_badge(ui, buf, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
        snprintf(buf, sizeof buf, "%zu Disabled", disabled_cnt);
        cui_badge(ui, buf, .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
        snprintf(buf, sizeof buf, "%zu Third-Party", third_party_cnt);
        cui_badge(ui, buf, .tone = CUI_TONE_VIOLET, .size = CUI_SIZE_SM);
        if (unsigned_cnt > 0) {
            snprintf(buf, sizeof buf, "%zu Unsigned", unsigned_cnt);
            cui_badge(ui, buf, .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
        }
        cui_spacer(ui);
        if (page->status.services_loaded && cui_viewport_size(ui).x >= 1040.0f) {
            cui_muted(ui, "Click any service to configure Startup Type or Restart");
        }
    }

    if (!page->status.is_admin) {
        draw_admin_notice(page, ui, chrome,
                          "Administrator privileges are required to start, stop, restart, or change Windows service startup types.");
    }

    if (page->status.services_error[0]) {
        cui_alert(ui, "Services scan error",
                  .description = page->status.services_error,
                  .tone = CUI_TONE_DANGER);
    }

    /* Filter toolbar */
    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
        cui_box(ui, .width = CUI_FILL, .min_width = 150.0f) {
            draw_search_input(page, ui, "services-search",
                              page->services_filter, sizeof page->services_filter,
                              "Filter services by name, publisher, or path…");
        }
        static const char *const st_items[] = { "All", "Running", "Stopped", "Disabled" };
        cui_segmented(ui, "services-state-filter", st_items, 4,
                      &page->services_state_filter, .size = CUI_SIZE_SM);

        cui_chip(ui, "Third-Party", &page->services_third_party_only, .icon = CUI_ICON_FILTER);
        cui_chip(ui, "Unsigned Only", &page->services_unsigned_only, .icon = CUI_ICON_SHIELD);
    }

    if (page->status.services_busy && !page->status.services_loaded) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 10,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_spinner(ui, 24);
            cui_secondary(ui, "Querying Windows Service Control Manager…");
        }
        return;
    }

    if (!ensure_view_scratch(page, page->services.count)) return;
    size_t view_count = 0;
    for (size_t i = 0; i < page->services.count; ++i) {
        const win_service_item *s = &page->services.items[i];
        if (page->services_third_party_only && s->is_microsoft) continue;
        if (page->services_unsigned_only && !startup_sig_is_unsigned(s->sig_status)) continue;
        if (page->services_state_filter == 1 && s->state != SVC_STATE_RUNNING) continue;
        if (page->services_state_filter == 2 && s->state != SVC_STATE_STOPPED) continue;
        if (page->services_state_filter == 3 && s->start_type != SVC_START_DISABLED) continue;
        if (!winkit_str_contains_ci(s->display_name, page->services_filter) &&
            !winkit_str_contains_ci(s->name, page->services_filter) &&
            !winkit_str_contains_ci(s->description, page->services_filter) &&
            !winkit_str_contains_ci(s->publisher, page->services_filter) &&
            !winkit_str_contains_ci(s->sig_signer, page->services_filter) &&
            !winkit_str_contains_ci(s->binary_path, page->services_filter) &&
            !winkit_str_contains_ci(s->account, page->services_filter)) {
            continue;
        }
        page->view_indices[view_count++] = (int)i;
    }

    if (view_count > 1) {
        g_sort.services = &page->services;
        g_sort.col = page->services_sort.column;
        g_sort.desc = page->services_sort.descending;
        qsort(page->view_indices, view_count, sizeof(int), cmp_service_idx);
    }

    if (view_count == 0) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_empty_state(ui,
                            page->services.count == 0 ? "No services loaded" : "No matching services",
                            .icon = page->services.count == 0 ? CUI_ICON_SERVER : CUI_ICON_FILTER,
                            .description = "Clear search or adjust the state / Third-Party / Unsigned Only filter.");
        }
        return;
    }

    static const cui_grid_column cols[] = {
        { "Service",   225, CUI_TEXT_LEFT, true,  false, 0 },
        { "Status",     94, CUI_TEXT_LEFT, true,  false, 1 },
        { "Startup",   118, CUI_TEXT_LEFT, true,  false, 2 },
        { "Signature",  90, CUI_TEXT_LEFT, true,  false, 3 },
        { "PID",        64, CUI_TEXT_END,  true,  false, 4 },
        { "Actions",   118, CUI_TEXT_END,  false, true,  0 },
    };

    int first = 0, last = 0;
    if (cui_data_grid_begin(ui, "win-services-grid", cols, 6, (int)view_count, &first, &last,
                            .height = CUI_FILL, .row_height = 46, .striped = true,
                            .sort = &page->services_sort)) {
        for (int r = first; r < last; ++r) {
            const win_service_item *s = &page->services.items[page->view_indices[r]];
            bool clicked_row = cui_data_grid_row(ui, r);
            bool row_action = false;

            /* Col 0: Service */
            cui_data_grid_cell(ui);
            cui_icon(ui, s->is_protected ? CUI_ICON_SHIELD : CUI_ICON_SERVER, 15,
                     s->state == SVC_STATE_RUNNING ? CUI_COLOR_SUCCESS : CUI_COLOR_TEXT_SECONDARY);
            cui_column(ui, .width = CUI_FILL, .gap = 1) {
                cui_text(ui, s->display_name, .font = CUI_FONT_MEDIUM, .size = 12,
                         .nowrap = true, .width = CUI_FILL);
                char sub[256];
                if (s->publisher[0] && !s->is_microsoft) {
                    snprintf(sub, sizeof sub, "%s · %s", s->name, s->publisher);
                } else if (s->is_protected) {
                    snprintf(sub, sizeof sub, "%s · Core Windows", s->name);
                } else {
                    snprintf(sub, sizeof sub, "%s", s->name);
                }
                cui_text(ui, sub, .size = 11, .color = CUI_COLOR_TEXT_MUTED,
                         .nowrap = true, .width = CUI_FILL);
            }

            /* Col 1: Status */
            cui_data_grid_cell(ui);
            cui_badge(ui, win_service_state_label(s->state),
                      .tone = svc_state_tone(s->state),
                      .dot = (s->state == SVC_STATE_RUNNING),
                      .size = CUI_SIZE_SM);

            /* Col 2: Startup Type */
            cui_data_grid_cell(ui);
            cui_badge(ui, win_service_start_label(s->start_type),
                      .tone = svc_start_tone(s->start_type),
                      .size = CUI_SIZE_SM);

            /* Col 3: Signature */
            cui_data_grid_cell(ui);
            draw_sig_badge_cell(ui, s->sig_status, s->sig_signer);

            /* Col 4: PID */
            cui_data_grid_cell(ui);
            cui_spacer(ui);
            if (s->pid > 0) {
                char pbuf[24];
                snprintf(pbuf, sizeof pbuf, "%u", s->pid);
                cui_text(ui, pbuf, .tabular = true, .size = 12,
                         .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
            } else {
                cui_text(ui, "—", .size = 12, .color = CUI_COLOR_TEXT_MUTED);
            }

            /* Col 5: Actions */
            cui_data_grid_cell(ui);
            cui_push_id(ui, s->name);
            cui_spacer(ui);
            bool no_admin = !page->status.is_admin;
            if (s->state == SVC_STATE_RUNNING) {
                if (cui_button(ui, "Stop", .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                               .disabled = no_admin || !s->can_stop,
                               .tooltip = no_admin ? "Requires Administrator privileges"
                                        : !s->can_stop ? "Service does not accept stop control"
                                        : "Stop service")) {
                    row_action = true;
                    if (s->is_protected) {
                        cui_popover_open(ui, "stop-core-svc");
                    } else {
                        startup_service_stop_win_service(page->service, s->name, s->display_name);
                    }
                }
                if (cui_confirm_popover(ui, "stop-core-svc",
                                        .title = "Stop protected Windows service?",
                                        .description = "Stopping a core Windows service can disrupt networking, security, or desktop stability.",
                                        .confirm_label = "Stop Anyway",
                                        .danger = true)) {
                    row_action = true;
                    startup_service_stop_win_service(page->service, s->name, s->display_name);
                }
            } else if (s->state == SVC_STATE_STOPPED) {
                bool disabled_svc = (s->start_type == SVC_START_DISABLED);
                if (cui_button(ui, "Start", .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                               .disabled = no_admin || disabled_svc,
                               .tooltip = no_admin ? "Requires Administrator privileges"
                                        : disabled_svc ? "Change Startup Type from Disabled first"
                                        : "Start service")) {
                    row_action = true;
                    startup_service_start_win_service(page->service, s->name, s->display_name);
                }
            }
            if (cui_icon_button(ui, CUI_ICON_INFO, .size = CUI_SIZE_SM,
                                .tooltip = "Inspect & configure service")) {
                row_action = true;
                open_inspect_service(page, s);
            }
            cui_pop_id(ui);

            if (clicked_row && !row_action) {
                open_inspect_service(page, s);
            }
        }
        cui_data_grid_end(ui);
    }
}

/* ---------------- Tab 3: Running Processes ---------------- */

static void draw_processes_tab(startup_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    (void)chrome;
    (void)narrow;
    uint64_t total_ws = 0;
    size_t third_party_cnt = 0, svc_host_cnt = 0, unsigned_cnt = 0;
    for (size_t i = 0; i < page->processes.count; ++i) {
        const win_process_item *p = &page->processes.items[i];
        total_ws += p->working_set_bytes;
        if (!p->is_microsoft) third_party_cnt++;
        if (p->hosted_service_count > 0) svc_host_cnt++;
        if (startup_sig_is_unsigned(p->sig_status)) unsigned_cnt++;
    }

    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
        char buf[64], mem_buf[32], cpu_buf[24];
        if (page->status.has_cpu_sample) {
            startup_format_cpu_percent(page->status.total_cpu_percent, true, cpu_buf, sizeof cpu_buf);
            snprintf(buf, sizeof buf, "%s CPU", cpu_buf);
            cui_tone cpu_tone = page->status.total_cpu_percent >= 80.0f ? CUI_TONE_DANGER
                              : page->status.total_cpu_percent >= 40.0f ? CUI_TONE_WARNING
                                                                        : CUI_TONE_SUCCESS;
            cui_badge(ui, buf, .tone = cpu_tone, .dot = page->procs_live_monitoring, .size = CUI_SIZE_SM);
        } else {
            cui_badge(ui, "CPU …", .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
        }
        winkit_format_bytes(total_ws, WINKIT_BYTES_DEFAULT, mem_buf, sizeof mem_buf);
        snprintf(buf, sizeof buf, "%s RAM", mem_buf);
        cui_badge(ui, buf, .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
        snprintf(buf, sizeof buf, "%zu Third-Party", third_party_cnt);
        cui_badge(ui, buf, .tone = CUI_TONE_VIOLET, .size = CUI_SIZE_SM);
        if (svc_host_cnt > 0) {
            snprintf(buf, sizeof buf, "%zu Service Hosts", svc_host_cnt);
            cui_badge(ui, buf, .tone = CUI_TONE_TEAL, .size = CUI_SIZE_SM);
        }
        if (unsigned_cnt > 0) {
            snprintf(buf, sizeof buf, "%zu Unsigned", unsigned_cnt);
            cui_badge(ui, buf, .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
        }
        cui_spacer(ui);
        if (cui_button(ui, page->procs_live_monitoring ? "Live" : "Paused",
                       .icon = page->procs_live_monitoring ? CUI_ICON_PAUSE : CUI_ICON_PLAY,
                       .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                       .selected = page->procs_live_monitoring,
                       .tooltip = page->procs_live_monitoring
                           ? "Pause live CPU & process updates"
                           : "Resume live CPU & process updates")) {
            page->procs_live_monitoring = !page->procs_live_monitoring;
            if (page->procs_live_monitoring && page->service) {
                startup_service_request_scan_processes(page->service);
                page->procs_last_poll_time = cui_time(ui);
            }
        }
    }

    if (page->status.processes_error[0]) {
        cui_alert(ui, "Process scan error",
                  .description = page->status.processes_error,
                  .tone = CUI_TONE_DANGER);
    }

    /* Filter toolbar */
    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
        cui_box(ui, .width = CUI_FILL, .min_width = 150.0f) {
            draw_search_input(page, ui, "procs-search",
                              page->procs_filter, sizeof page->procs_filter,
                              "Filter processes by name, PID, or service…");
        }
        static const char *const sc_items[] = { "All", "Third-Party", "Microsoft" };
        cui_segmented(ui, "procs-scope-filter", sc_items, 3,
                      &page->procs_scope_filter, .size = CUI_SIZE_SM);

        cui_chip(ui, "Services", &page->procs_services_only, .icon = CUI_ICON_SERVER);
        cui_chip(ui, "Unsigned Only", &page->procs_unsigned_only, .icon = CUI_ICON_SHIELD);
    }

    if (page->status.processes_busy && !page->status.processes_loaded) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 10,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_spinner(ui, 24);
            cui_secondary(ui, "Capturing running processes snapshot…");
        }
        return;
    }

    if (!ensure_view_scratch(page, page->processes.count)) return;
    size_t view_count = 0;
    for (size_t i = 0; i < page->processes.count; ++i) {
        const win_process_item *p = &page->processes.items[i];
        if (page->procs_scope_filter == 1 && p->is_microsoft) continue;
        if (page->procs_scope_filter == 2 && !p->is_microsoft) continue;
        if (page->procs_services_only && p->hosted_service_count == 0) continue;
        if (page->procs_unsigned_only && !startup_sig_is_unsigned(p->sig_status)) continue;
        char pid_str[24];
        snprintf(pid_str, sizeof pid_str, "%u", p->pid);
        if (!winkit_str_contains_ci(p->name, page->procs_filter) &&
            !winkit_str_contains_ci(pid_str, page->procs_filter) &&
            !winkit_str_contains_ci(p->publisher, page->procs_filter) &&
            !winkit_str_contains_ci(p->sig_signer, page->procs_filter) &&
            !winkit_str_contains_ci(p->description, page->procs_filter) &&
            !winkit_str_contains_ci(p->image_path, page->procs_filter) &&
            !winkit_str_contains_ci(p->hosted_services, page->procs_filter)) {
            continue;
        }
        page->view_indices[view_count++] = (int)i;
    }

    if (view_count > 1) {
        g_sort.processes = &page->processes;
        g_sort.col = page->procs_sort.column;
        g_sort.desc = page->procs_sort.descending;
        qsort(page->view_indices, view_count, sizeof(int), cmp_proc_idx);
    }

    if (view_count == 0) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_empty_state(ui,
                            page->processes.count == 0 ? "No processes loaded" : "No matching processes",
                            .icon = page->processes.count == 0 ? CUI_ICON_ACTIVITY : CUI_ICON_FILTER,
                            .description = "Click Refresh or adjust your filters.");
        }
        return;
    }

    static const cui_grid_column cols[] = {
        { "Process",   188, CUI_TEXT_LEFT, true,  false, 0 },
        { "PID",        70, CUI_TEXT_END,  true,  false, 2 },
        { "CPU",        68, CUI_TEXT_END,  true,  false, 1 },
        { "Memory",     88, CUI_TEXT_END,  true,  false, 1 },
        { "Signature",  90, CUI_TEXT_LEFT, true,  false, 3 },
        { "Threads",    76, CUI_TEXT_END,  true,  false, 4 },
        { "CPU Time",   82, CUI_TEXT_END,  true,  false, 5 },
        { "Actions",   142, CUI_TEXT_END,  false, true,  0 },
    };

    int first = 0, last = 0;
    if (cui_data_grid_begin(ui, "win-procs-grid", cols, 8, (int)view_count, &first, &last,
                            .height = CUI_FILL, .row_height = 44, .striped = true,
                            .sort = &page->procs_sort)) {
        for (int r = first; r < last; ++r) {
            const win_process_item *p = &page->processes.items[page->view_indices[r]];
            bool clicked_row = cui_data_grid_row(ui, r);
            bool row_action = false;

            /* Col 0: Process */
            cui_data_grid_cell(ui);
            cui_icon(ui, p->is_system_critical ? CUI_ICON_SHIELD
                     : p->hosted_service_count > 0 ? CUI_ICON_SERVER
                     : CUI_ICON_ACTIVITY,
                     15, p->is_self ? CUI_COLOR_ACCENT : CUI_COLOR_TEXT_SECONDARY);
            cui_column(ui, .width = CUI_FILL, .gap = 1) {
                cui_text(ui, p->name, .font = CUI_FONT_MEDIUM, .size = 12,
                         .nowrap = true, .width = CUI_FILL);
                char sub[256];
                if (p->hosted_service_count > 0) {
                    snprintf(sub, sizeof sub, "Services: %s", p->hosted_services);
                } else if (p->description[0]) {
                    snprintf(sub, sizeof sub, "%s", p->description);
                } else if (p->publisher[0]) {
                    snprintf(sub, sizeof sub, "%s", p->publisher);
                } else if (p->image_path[0]) {
                    snprintf(sub, sizeof sub, "%s", p->image_path);
                } else {
                    snprintf(sub, sizeof sub, p->is_system_critical ? "Protected system process" : "Background process");
                }
                cui_text(ui, sub, .size = 11, .color = CUI_COLOR_TEXT_MUTED,
                         .nowrap = true, .width = CUI_FILL);
            }

            /* Col 1: PID */
            cui_data_grid_cell(ui);
            cui_spacer(ui);
            char pid_buf[24];
            snprintf(pid_buf, sizeof pid_buf, "%u", p->pid);
            cui_text(ui, pid_buf, .tabular = true, .size = 12,
                     .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);

            /* Col 2: Live CPU % */
            cui_data_grid_cell(ui);
            cui_spacer(ui);
            char cpu_pct_buf[24];
            startup_format_cpu_percent(p->cpu_percent, p->has_cpu_percent,
                                       cpu_pct_buf, sizeof cpu_pct_buf);
            cui_color cpu_col = !p->has_cpu_percent || p->cpu_percent < 0.05f
                ? CUI_COLOR_TEXT_MUTED
                : (p->cpu_percent >= 40.0f ? CUI_COLOR_DANGER
                : (p->cpu_percent >= 15.0f ? CUI_COLOR_WARNING : CUI_COLOR_FOREGROUND));
            cui_text(ui, cpu_pct_buf,
                     .font = (p->has_cpu_percent && p->cpu_percent >= 5.0f) ? CUI_FONT_MEDIUM : CUI_FONT_BODY,
                     .tabular = true, .size = 12, .color = cpu_col, .nowrap = true);

            /* Col 3: Memory */
            cui_data_grid_cell(ui);
            cui_spacer(ui);
            char mem_buf[32];
            winkit_format_bytes(p->working_set_bytes, WINKIT_BYTES_DASH_ZERO, mem_buf, sizeof mem_buf);
            cui_text(ui, mem_buf, .tabular = true, .size = 12,
                     .color = CUI_COLOR_FOREGROUND, .nowrap = true);

            /* Col 4: Signature */
            cui_data_grid_cell(ui);
            draw_sig_badge_cell(ui, p->sig_status, p->sig_signer);

            /* Col 5: Threads */
            cui_data_grid_cell(ui);
            cui_spacer(ui);
            char th_buf[24];
            snprintf(th_buf, sizeof th_buf, "%u", p->thread_count);
            cui_text(ui, th_buf, .tabular = true, .size = 12,
                     .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);

            /* Col 6: CPU Time */
            cui_data_grid_cell(ui);
            cui_spacer(ui);
            char cpu_buf[32];
            startup_format_cpu_time(p->cpu_time_ms, cpu_buf, sizeof cpu_buf);
            cui_text(ui, cpu_buf, .tabular = true, .size = 12,
                     .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);

            /* Col 7: Actions */
            cui_data_grid_cell(ui);
            cui_push_id_int(ui, (int)p->pid);
            cui_spacer(ui);
            if (p->image_path[0]) {
                if (cui_icon_button(ui, CUI_ICON_FOLDER_OPEN, .size = CUI_SIZE_SM,
                                    .tooltip = "Open file location")) {
                    row_action = true;
                    startup_service_reveal_in_explorer(p->image_path);
                }
            }
            if (cui_icon_button(ui, CUI_ICON_INFO, .size = CUI_SIZE_SM,
                                .tooltip = "Inspect process")) {
                row_action = true;
                open_inspect_process(page, p);
            }
            bool cant_kill = p->is_system_critical || p->is_self;
            if (cui_icon_button(ui, CUI_ICON_X, .size = CUI_SIZE_SM,
                                .color = CUI_COLOR_DANGER,
                                .disabled = cant_kill,
                                .tooltip = p->is_self ? "Cannot end WinKit itself"
                                         : p->is_system_critical ? "Protected system process"
                                         : "End process")) {
                row_action = true;
                cui_popover_open(ui, "kill-proc");
            }
            if (cui_confirm_popover(ui, "kill-proc",
                                    .title = "End this process?",
                                    .description = "Unsaved work in this application will be lost immediately.",
                                    .confirm_label = "End Process",
                                    .danger = true)) {
                row_action = true;
                startup_service_terminate_process(page->service, p->pid, p->name);
            }
            if (cui_icon_button(ui, CUI_ICON_GIT_BRANCH, .size = CUI_SIZE_SM,
                                .color = CUI_COLOR_DANGER,
                                .disabled = cant_kill,
                                .tooltip = p->is_self ? "Cannot end WinKit itself"
                                         : p->is_system_critical ? "Protected system process"
                                         : "Kill process tree (process + child processes)")) {
                row_action = true;
                cui_popover_open(ui, "kill-proc-tree");
            }
            if (cui_confirm_popover(ui, "kill-proc-tree",
                                    .title = "Kill entire process tree?",
                                    .description = "Terminates this process and all child processes spawned by it immediately.",
                                    .confirm_label = "Kill Process Tree",
                                    .danger = true)) {
                row_action = true;
                startup_service_kill_process_tree(page->service, p->pid, p->name);
            }
            cui_pop_id(ui);

            if (clicked_row && !row_action) {
                open_inspect_process(page, p);
            }
        }
        cui_data_grid_end(ui);
    }
}

/* ---------------- Slide-over Detail Inspector Sheet ---------------- */

static void draw_inspector_sheet(startup_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    if (!page->inspector_open) return;

    const char *sheet_title = "Inspector";
    if (page->inspect_kind == STARTUP_INSPECT_STARTUP) sheet_title = "Startup Entry";
    else if (page->inspect_kind == STARTUP_INSPECT_TASK) sheet_title = "Scheduled Task";
    else if (page->inspect_kind == STARTUP_INSPECT_SERVICE) sheet_title = "Windows Service";
    else if (page->inspect_kind == STARTUP_INSPECT_PROCESS) sheet_title = "Running Process";

    cui_sheet(ui, sheet_title, &page->inspector_open,
              .side = CUI_SIDE_RIGHT, .size = narrow ? 340.0f : 440.0f) {
        cui_scroll(ui, .id = "startup-inspector-scroll", .width = CUI_FILL, .height = CUI_FILL, .gap = 12) {
            if (page->inspect_kind == STARTUP_INSPECT_STARTUP) {
                const startup_item *it = find_startup_by_id(page, page->inspect_key);
                if (!it) {
                    cui_muted(ui, "This startup entry is no longer present.");
                } else {
                    cui_column(ui, .width = CUI_FILL, .gap = 10) {
                        cui_heading(ui, it->name, 4);
                        cui_row(ui, .gap = 6, .wrap = true, .align = CUI_ALIGN_CENTER) {
                            cui_badge(ui, it->enabled ? "Enabled" : "Disabled",
                                      .tone = it->enabled ? CUI_TONE_SUCCESS : CUI_TONE_NEUTRAL,
                                      .dot = true, .size = CUI_SIZE_SM);
                            cui_badge(ui, startup_source_short_label(it->source),
                                      .tone = it->source == STARTUP_SRC_IFEO ? CUI_TONE_WARNING
                                            : it->source == STARTUP_SRC_WINLOGON ? CUI_TONE_TEAL
                                            : it->needs_admin ? CUI_TONE_INFO : CUI_TONE_NEUTRAL,
                                      .size = CUI_SIZE_SM);
                            draw_sig_badge_header(ui, it->sig_status, it->sig_signer);
                            if (it->is_nonstandard) {
                                cui_badge(ui, "Non-Standard", .tone = CUI_TONE_DANGER,
                                          .icon = CUI_ICON_TRIANGLE_ALERT, .size = CUI_SIZE_SM);
                            }
                            if (it->target_missing) {
                                cui_badge(ui, "Missing Target", .tone = CUI_TONE_WARNING,
                                          .icon = CUI_ICON_TRIANGLE_ALERT, .size = CUI_SIZE_SM);
                            }
                        }

                        if (it->is_nonstandard) {
                            cui_alert(ui, "Non-standard Winlogon value detected",
                                      .description = "Standard Windows defaults are userinit.exe, and explorer.exe. Unexpected values or extra comma-separated programs can indicate persistence or hijacking.",
                                      .tone = CUI_TONE_DANGER);
                        } else if (it->source == STARTUP_SRC_WINLOGON) {
                            cui_alert(ui, "Protected Windows logon entry",
                                      .description = "Winlogon Shell and Userinit values are inspect-only here to protect Windows sign-in.",
                                      .tone = CUI_TONE_INFO);
                        } else if (it->source == STARTUP_SRC_IFEO) {
                            cui_alert(ui, "IFEO Debugger redirect",
                                      .description = "Windows launches the configured debugger whenever this executable starts. Remove this value if unexpected (requires Administrator).",
                                      .tone = CUI_TONE_WARNING);
                        }

                        if (it->sig_status == WINKIT_SIG_INVALID) {
                            cui_alert(ui, "Invalid digital signature",
                                      .description = "The Authenticode signature on this binary failed verification or is untrusted.",
                                      .tone = CUI_TONE_DANGER);
                        }

                        if (it->target_missing) {
                            cui_alert(ui, "Target executable not found on disk",
                                      .description = "This startup entry points to a file that no longer exists. You can safely remove it.",
                                      .tone = CUI_TONE_WARNING);
                        }

                        cui_card(ui, .pad = 12, .gap = 6) {
                            cui_label(ui, "Details");
                            draw_kv_row(ui, "Publisher", it->publisher, false);
                            draw_kv_row(ui, "Signature", winkit_sig_status_label(it->sig_status), false);
                            if (it->sig_signer[0]) {
                                draw_kv_row(ui, "Verified Signer", it->sig_signer, false);
                            }
                            draw_kv_row(ui, "Description", it->description, false);
                            draw_kv_row(ui, "Source", startup_source_label(it->source), false);
                            draw_kv_row(ui, "Value / File", it->value_name, true);
                            draw_kv_row(ui, "Location", it->location, true);
                        }

                        cui_card(ui, .pad = 12, .gap = 6) {
                            cui_row(ui, .width = CUI_FILL, .align = CUI_ALIGN_CENTER) {
                                cui_label(ui, "Command Line");
                                cui_spacer(ui);
                                if (it->command[0]) cui_copy_button(ui, "copy-startup-cmd", it->command);
                            }
                            cui_text(ui, it->command[0] ? it->command : "—",
                                     .font = CUI_FONT_MONO, .size = 11,
                                     .color = CUI_COLOR_TEXT_SECONDARY, .selectable = true);
                            if (it->target_path[0]) {
                                cui_separator(ui);
                                draw_kv_row(ui, "Resolved Path", it->target_path, true);
                            }
                        }

                        bool blocked_admin = it->needs_admin && !page->status.is_admin;
                        cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true) {
                            if (it->can_toggle) {
                                if (cui_button(ui, it->enabled ? "Disable" : "Enable",
                                               .icon = it->enabled ? CUI_ICON_PAUSE : CUI_ICON_CHECK,
                                               .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM,
                                               .disabled = blocked_admin)) {
                                    startup_service_set_startup_enabled(page->service, it, !it->enabled);
                                }
                            }
                            if (it->target_path[0] && !it->target_missing) {
                                if (cui_button(ui, "Open Location", .icon = CUI_ICON_FOLDER_OPEN,
                                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                                    startup_service_reveal_in_explorer(it->target_path);
                                }
                            }
                            if (it->can_delete) {
                                if (cui_button(ui, "Remove", .icon = CUI_ICON_TRASH_2,
                                               .variant = CUI_BUTTON_DANGER, .size = CUI_SIZE_SM,
                                               .disabled = blocked_admin)) {
                                    cui_popover_open(ui, "insp-del-startup");
                                }
                                if (cui_confirm_popover(ui, "insp-del-startup",
                                                        .title = "Remove startup entry?",
                                                        .description = startup_delete_confirm_desc(it->source),
                                                        .confirm_label = "Remove",
                                                        .danger = true)) {
                                    startup_service_delete_startup_entry(page->service, it);
                                    page->inspector_open = false;
                                }
                            }
                        }
                    }
                }
            } else if (page->inspect_kind == STARTUP_INSPECT_TASK) {
                const sched_task_item *t = find_task_by_path(page, page->inspect_key);
                if (!t) {
                    cui_muted(ui, "This scheduled task is no longer present.");
                } else {
                    cui_column(ui, .width = CUI_FILL, .gap = 10) {
                        cui_heading(ui, t->name, 4);
                        cui_row(ui, .gap = 6, .wrap = true, .align = CUI_ALIGN_CENTER) {
                            cui_badge(ui, sched_state_label(t->state),
                                      .tone = sched_state_tone(t->state),
                                      .dot = (t->state == SCHED_STATE_RUNNING), .size = CUI_SIZE_SM);
                            if (t->highest_privileges) {
                                cui_badge(ui, "Highest Privileges", .icon = CUI_ICON_SHIELD,
                                          .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
                            }
                            if (t->hidden) {
                                cui_badge(ui, "Hidden", .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                            }
                            cui_badge(ui, t->is_microsoft ? "Microsoft" : "Third-Party",
                                      .tone = t->is_microsoft ? CUI_TONE_NEUTRAL : CUI_TONE_VIOLET,
                                      .size = CUI_SIZE_SM);
                            draw_sig_badge_header(ui, t->sig_status, t->sig_signer);
                        }

                        if (t->sig_status == WINKIT_SIG_INVALID) {
                            cui_alert(ui, "Invalid digital signature",
                                      .description = "The target executable's Authenticode signature failed verification.",
                                      .tone = CUI_TONE_DANGER);
                        }

                        if (t->description[0]) {
                            cui_text(ui, t->description, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
                        }

                        cui_card(ui, .pad = 12, .gap = 6) {
                            cui_label(ui, "Schedule & Status");
                            draw_kv_row(ui, "Task Path", t->full_path, true);
                            draw_kv_row(ui, "Triggers", t->triggers, false);
                            draw_kv_row(ui, "Next Run", t->next_run, true);
                            draw_kv_row(ui, "Last Run", t->last_run, true);
                            char res_buf[64];
                            startup_format_task_result(t->last_result, res_buf, sizeof res_buf);
                            draw_kv_row(ui, "Last Result", res_buf, true);
                            draw_kv_row(ui, "Author", t->author, false);
                            draw_kv_row(ui, "Run As", t->run_as, true);
                        }

                        cui_card(ui, .pad = 12, .gap = 6) {
                            cui_row(ui, .width = CUI_FILL, .align = CUI_ALIGN_CENTER) {
                                cui_label(ui, "Action");
                                cui_spacer(ui);
                                if (t->command[0]) cui_copy_button(ui, "copy-task-cmd", t->command);
                            }
                            draw_kv_row(ui, "Program", t->command, true);
                            if (t->arguments[0]) draw_kv_row(ui, "Arguments", t->arguments, true);
                            if (t->target_path[0]) draw_kv_row(ui, "Resolved", t->target_path, true);
                            draw_kv_row(ui, "Signature", winkit_sig_status_label(t->sig_status), false);
                            if (t->sig_signer[0]) {
                                draw_kv_row(ui, "Verified Signer", t->sig_signer, false);
                            }
                        }

                        cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true) {
                            if (cui_button(ui, t->enabled ? "Disable" : "Enable",
                                           .icon = t->enabled ? CUI_ICON_PAUSE : CUI_ICON_CHECK,
                                           .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM)) {
                                startup_service_set_task_enabled(page->service, t->full_path,
                                                                 t->name, !t->enabled);
                            }
                            if (t->state == SCHED_STATE_RUNNING) {
                                if (cui_button(ui, "Stop", .icon = CUI_ICON_SQUARE,
                                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                                    startup_service_stop_task(page->service, t->full_path, t->name);
                                }
                            } else {
                                if (cui_button(ui, "Run Now", .icon = CUI_ICON_PLAY,
                                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                                               .disabled = !t->enabled)) {
                                    startup_service_run_task(page->service, t->full_path, t->name);
                                }
                            }
                            if (t->target_path[0]) {
                                if (cui_button(ui, "Open Location", .icon = CUI_ICON_FOLDER_OPEN,
                                               .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM)) {
                                    startup_service_reveal_in_explorer(t->target_path);
                                }
                            }
                            if (cui_button(ui, "Delete", .icon = CUI_ICON_TRASH_2,
                                           .variant = CUI_BUTTON_DANGER, .size = CUI_SIZE_SM)) {
                                cui_popover_open(ui, "insp-del-task");
                            }
                            if (cui_confirm_popover(ui, "insp-del-task",
                                                    .title = "Delete scheduled task?",
                                                    .description = "Permanently deletes this task from Windows Task Scheduler. Consider disabling it instead.",
                                                    .confirm_label = "Delete Task",
                                                    .danger = true)) {
                                startup_service_delete_task(page->service, t->folder_path,
                                                            t->name, t->full_path);
                                page->inspector_open = false;
                            }
                        }
                    }
                }
            } else if (page->inspect_kind == STARTUP_INSPECT_SERVICE) {
                const win_service_item *s = find_service_by_name(page, page->inspect_key);
                if (!s) {
                    cui_muted(ui, "This service is no longer present.");
                } else {
                    if (!winkit_str_eq_ci(page->inspect_svc_start_for, s->name)) {
                        page->inspect_svc_start_idx = start_type_to_select_idx(s->start_type);
                        snprintf(page->inspect_svc_start_for, sizeof page->inspect_svc_start_for,
                                 "%s", s->name);
                    }
                    bool no_admin = !page->status.is_admin;
                    cui_column(ui, .width = CUI_FILL, .gap = 10) {
                        cui_heading(ui, s->display_name, 4);
                        cui_row(ui, .gap = 6, .wrap = true, .align = CUI_ALIGN_CENTER) {
                            cui_badge(ui, win_service_state_label(s->state),
                                      .tone = svc_state_tone(s->state),
                                      .dot = (s->state == SVC_STATE_RUNNING), .size = CUI_SIZE_SM);
                            cui_badge(ui, win_service_start_label(s->start_type),
                                      .tone = svc_start_tone(s->start_type), .size = CUI_SIZE_SM);
                            if (s->is_protected) {
                                cui_badge(ui, "Protected Core", .icon = CUI_ICON_SHIELD,
                                          .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
                            }
                            draw_sig_badge_header(ui, s->sig_status, s->sig_signer);
                        }

                        if (s->sig_status == WINKIT_SIG_INVALID) {
                            cui_alert(ui, "Invalid digital signature",
                                      .description = "This service binary's Authenticode signature failed verification.",
                                      .tone = CUI_TONE_DANGER);
                        }

                        if (s->is_protected) {
                            cui_alert(ui, "Essential Windows service",
                                      .description = "Stopping or disabling core Windows services can break networking, updates, login, or system stability.",
                                      .tone = CUI_TONE_WARNING);
                        }

                        if (s->description[0]) {
                            cui_text(ui, s->description, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
                        }

                        /* Service Control Actions */
                        cui_card(ui, .pad = 12, .gap = 8) {
                            cui_label(ui, "Service Controls");
                            cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true) {
                                if (cui_button(ui, "Start", .icon = CUI_ICON_PLAY,
                                               .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM,
                                               .disabled = no_admin || s->state == SVC_STATE_RUNNING ||
                                                           s->start_type == SVC_START_DISABLED)) {
                                    startup_service_start_win_service(page->service, s->name, s->display_name);
                                }
                                if (cui_button(ui, "Stop", .icon = CUI_ICON_SQUARE,
                                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                                               .disabled = no_admin || s->state != SVC_STATE_RUNNING ||
                                                           !s->can_stop)) {
                                    if (s->is_protected) cui_popover_open(ui, "insp-stop-core-svc");
                                    else startup_service_stop_win_service(page->service, s->name, s->display_name);
                                }
                                if (cui_confirm_popover(ui, "insp-stop-core-svc",
                                                        .title = "Stop protected Windows service?",
                                                        .description = "Stopping this core service may destabilize Windows.",
                                                        .confirm_label = "Stop Anyway",
                                                        .danger = true)) {
                                    startup_service_stop_win_service(page->service, s->name, s->display_name);
                                }
                                if (cui_button(ui, "Restart", .icon = CUI_ICON_REFRESH_CW,
                                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                                               .disabled = no_admin || s->state != SVC_STATE_RUNNING ||
                                                           !s->can_stop)) {
                                    startup_service_restart_win_service(page->service, s->name, s->display_name);
                                }
                            }

                            cui_separator(ui);
                            cui_text(ui, "Startup Type", .font = CUI_FONT_MEDIUM, .size = 12);
                            cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                                static const char *const start_opts[] = {
                                    "Automatic", "Automatic (Delayed)", "Manual", "Disabled"
                                };
                                cui_select(ui, "insp-svc-start-type", start_opts, 4,
                                           &page->inspect_svc_start_idx,
                                           .disabled = no_admin, .width = CUI_FILL);
                                win_service_start_type chosen = select_idx_to_start_type(page->inspect_svc_start_idx);
                                bool changed = (chosen != s->start_type);
                                if (cui_button(ui, "Apply", .variant = CUI_BUTTON_PRIMARY,
                                               .size = CUI_SIZE_SM,
                                               .disabled = no_admin || !changed)) {
                                    if (s->is_protected && chosen == SVC_START_DISABLED) {
                                        cui_popover_open(ui, "insp-disable-core-svc");
                                    } else {
                                        startup_service_set_win_service_start_type(
                                            page->service, s->name, s->display_name, chosen);
                                    }
                                }
                                if (cui_confirm_popover(ui, "insp-disable-core-svc",
                                                        .title = "Disable core Windows service?",
                                                        .description = "Disabling a protected Windows service can prevent Windows features from booting or running.",
                                                        .confirm_label = "Disable Anyway",
                                                        .danger = true)) {
                                    startup_service_set_win_service_start_type(
                                        page->service, s->name, s->display_name, SVC_START_DISABLED);
                                }
                            }
                            if (no_admin) {
                                if (cui_button(ui, "Restart as Administrator", .icon = CUI_ICON_SHIELD,
                                               .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM)) {
                                    trigger_relaunch_admin(page, ui, chrome);
                                }
                            }
                        }

                        cui_card(ui, .pad = 12, .gap = 6) {
                            cui_row(ui, .width = CUI_FILL, .align = CUI_ALIGN_CENTER) {
                                cui_label(ui, "Service Details");
                                cui_spacer(ui);
                                cui_copy_button(ui, "copy-svc-name", s->name);
                            }
                            draw_kv_row(ui, "Service Name", s->name, true);
                            char pid_buf[24] = "";
                            if (s->pid > 0) snprintf(pid_buf, sizeof pid_buf, "%u", s->pid);
                            draw_kv_row(ui, "Process ID", pid_buf, true);
                            draw_kv_row(ui, "Log On As", s->account, true);
                            draw_kv_row(ui, "Publisher", s->publisher, false);
                            draw_kv_row(ui, "Signature", winkit_sig_status_label(s->sig_status), false);
                            if (s->sig_signer[0]) {
                                draw_kv_row(ui, "Verified Signer", s->sig_signer, false);
                            }
                            draw_kv_row(ui, "Dependencies", s->dependencies, true);
                        }

                        cui_card(ui, .pad = 12, .gap = 6) {
                            cui_row(ui, .width = CUI_FILL, .align = CUI_ALIGN_CENTER) {
                                cui_label(ui, "Binary Path");
                                cui_spacer(ui);
                                if (s->binary_path[0]) cui_copy_button(ui, "copy-svc-bin", s->binary_path);
                            }
                            cui_text(ui, s->binary_path[0] ? s->binary_path : "—",
                                     .font = CUI_FONT_MONO, .size = 11,
                                     .color = CUI_COLOR_TEXT_SECONDARY, .selectable = true);
                            if (s->target_path[0]) {
                                if (cui_button(ui, "Open File Location", .icon = CUI_ICON_FOLDER_OPEN,
                                               .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM)) {
                                    startup_service_reveal_in_explorer(s->target_path);
                                }
                            }
                        }
                    }
                }
            } else if (page->inspect_kind == STARTUP_INSPECT_PROCESS) {
                const win_process_item *p = find_process_by_pid(page, page->inspect_pid);
                if (!p) {
                    cui_muted(ui, "This process has exited or is no longer in the snapshot.");
                } else {
                    uint64_t sys_mask = p->system_affinity_mask ? p->system_affinity_mask
                                                                : page->status.system_affinity_mask;
                    if (page->inspect_proc_ctrl_pid != p->pid) {
                        page->inspect_proc_ctrl_pid = p->pid;
                        page->inspect_proc_prio_idx = startup_priority_class_to_index(p->priority_class);
                        page->inspect_proc_affinity = p->affinity_mask ? p->affinity_mask : sys_mask;
                        page->inspect_proc_synced_prio = p->priority_class;
                        page->inspect_proc_synced_affinity = p->affinity_mask;
                    } else {
                        if (p->priority_class != page->inspect_proc_synced_prio) {
                            page->inspect_proc_synced_prio = p->priority_class;
                            page->inspect_proc_prio_idx = startup_priority_class_to_index(p->priority_class);
                        }
                        if (p->affinity_mask != page->inspect_proc_synced_affinity) {
                            page->inspect_proc_synced_affinity = p->affinity_mask;
                            page->inspect_proc_affinity = p->affinity_mask ? p->affinity_mask : sys_mask;
                        }
                    }

                    cui_column(ui, .width = CUI_FILL, .gap = 10) {
                        cui_heading(ui, p->name, 4);
                        cui_row(ui, .gap = 6, .wrap = true, .align = CUI_ALIGN_CENTER) {
                            char pid_badge[32];
                            snprintf(pid_badge, sizeof pid_badge, "PID %u", p->pid);
                            cui_badge(ui, pid_badge, .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
                            if (p->priority_class != 0) {
                                cui_badge(ui, startup_priority_class_label(p->priority_class),
                                          .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                            }
                            draw_sig_badge_header(ui, p->sig_status, p->sig_signer);
                            if (p->is_self) {
                                cui_badge(ui, "Current App", .tone = CUI_TONE_ACCENT, .size = CUI_SIZE_SM);
                            }
                            if (p->is_system_critical) {
                                cui_badge(ui, "Protected System", .icon = CUI_ICON_SHIELD,
                                          .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
                            }
                        }

                        if (p->sig_status == WINKIT_SIG_INVALID) {
                            cui_alert(ui, "Invalid digital signature",
                                      .description = "This running binary's Authenticode signature failed verification.",
                                      .tone = CUI_TONE_DANGER);
                        }

                        cui_card(ui, .pad = 12, .gap = 6) {
                            cui_label(ui, "Process Metrics");
                            char b0[24], b1[32], b2[32], b3[32], b4[32], b5[32], b6[48];
                            startup_format_cpu_percent(p->cpu_percent, p->has_cpu_percent, b0, sizeof b0);
                            snprintf(b1, sizeof b1, "%u", p->parent_pid);
                            snprintf(b2, sizeof b2, "%u", p->thread_count);
                            winkit_format_bytes(p->working_set_bytes, WINKIT_BYTES_DASH_ZERO, b3, sizeof b3);
                            winkit_format_bytes(p->private_bytes, WINKIT_BYTES_DASH_ZERO, b4, sizeof b4);
                            startup_format_cpu_time(p->cpu_time_ms, b5, sizeof b5);
                            startup_format_affinity_mask(p->affinity_mask, sys_mask, b6, sizeof b6);
                            draw_kv_row(ui, "CPU Usage", b0, true);
                            draw_kv_row(ui, "CPU Time", b5, true);
                            draw_kv_row(ui, "Working Set", b3, true);
                            draw_kv_row(ui, "Private Memory", b4, true);
                            draw_kv_row(ui, "Parent PID", b1, true);
                            draw_kv_row(ui, "Threads", b2, true);
                            draw_kv_row(ui, "Priority",
                                        p->priority_class ? startup_priority_class_label(p->priority_class) : "",
                                        false);
                            draw_kv_row(ui, "CPU Affinity", b6, true);
                            draw_kv_row(ui, "Signature", winkit_sig_status_label(p->sig_status), false);
                            if (p->sig_signer[0]) {
                                draw_kv_row(ui, "Verified Signer", p->sig_signer, false);
                            }
                            draw_kv_row(ui, "Publisher", p->publisher, false);
                            draw_kv_row(ui, "Description", p->description, false);
                        }

                        /* Priority & CPU Affinity Controls */
                        {
                            bool ctrl_disabled = p->is_system_critical || p->pid <= 4;
                            cui_card(ui, .pad = 12, .gap = 8) {
                                cui_label(ui, "Priority & CPU Affinity");

                                cui_text(ui, "Scheduling Priority", .font = CUI_FONT_MEDIUM, .size = 12);
                                cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                                    static const char *const prio_opts[] = {
                                        "Idle", "Below Normal", "Normal", "Above Normal", "High"
                                    };
                                    cui_select(ui, "insp-proc-priority", prio_opts, 5,
                                               &page->inspect_proc_prio_idx,
                                               .disabled = ctrl_disabled, .width = CUI_FILL);
                                    uint32_t chosen_prio =
                                        startup_index_to_priority_class(page->inspect_proc_prio_idx);
                                    bool prio_changed = (chosen_prio != p->priority_class);
                                    if (cui_button(ui, "Apply##prio", .variant = CUI_BUTTON_PRIMARY,
                                                   .size = CUI_SIZE_SM,
                                                   .disabled = ctrl_disabled || !prio_changed)) {
                                        startup_service_set_process_priority(
                                            page->service, p->pid, p->name, chosen_prio);
                                    }
                                }

                                cui_separator(ui);

                                cui_row(ui, .width = CUI_FILL, .align = CUI_ALIGN_CENTER) {
                                    cui_text(ui, "CPU Affinity", .font = CUI_FONT_MEDIUM, .size = 12);
                                    cui_spacer(ui);
                                    if (cui_button(ui, "All Cores", .icon = CUI_ICON_CPU,
                                                   .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                                                   .disabled = ctrl_disabled || sys_mask == 0 ||
                                                               page->inspect_proc_affinity == sys_mask)) {
                                        page->inspect_proc_affinity = sys_mask;
                                    }
                                }

                                if (sys_mask == 0) {
                                    cui_muted(ui, "CPU affinity mask is unavailable for this process.");
                                } else {
                                    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true) {
                                        for (uint32_t core = 0; core < 64u; ++core) {
                                            uint64_t bit = 1ULL << core;
                                            if ((sys_mask & bit) == 0) continue;
                                            bool checked = (page->inspect_proc_affinity & bit) != 0;
                                            char clbl[20];
                                            snprintf(clbl, sizeof clbl, "CPU %u##aff", core);
                                            if (cui_checkbox(ui, clbl, &checked, .disabled = ctrl_disabled)) {
                                                if (checked) page->inspect_proc_affinity |= bit;
                                                else page->inspect_proc_affinity &= ~bit;
                                            }
                                        }
                                    }

                                    uint32_t sel_cnt = startup_affinity_mask_count_cores(page->inspect_proc_affinity);
                                    uint32_t tot_cnt = startup_affinity_mask_count_cores(sys_mask);
                                    bool aff_valid = startup_affinity_mask_is_valid(page->inspect_proc_affinity, sys_mask);
                                    bool aff_changed = (page->inspect_proc_affinity != p->affinity_mask);

                                    cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                                        if (!aff_valid) {
                                            cui_text(ui, "Select at least 1 CPU core", .size = 11,
                                                     .color = CUI_COLOR_WARNING);
                                        } else {
                                            char csum[48];
                                            snprintf(csum, sizeof csum, "%u / %u logical cores selected",
                                                     sel_cnt, tot_cnt);
                                            cui_muted(ui, csum);
                                        }
                                        cui_spacer(ui);
                                        if (cui_button(ui, "Apply##affinity", .variant = CUI_BUTTON_PRIMARY,
                                                       .size = CUI_SIZE_SM,
                                                       .disabled = ctrl_disabled || !aff_valid || !aff_changed)) {
                                            startup_service_set_process_affinity(
                                                page->service, p->pid, p->name, page->inspect_proc_affinity);
                                        }
                                    }
                                }

                                if (ctrl_disabled) {
                                    cui_muted(ui, "Priority and affinity controls are disabled for protected system processes.");
                                } else if (!page->status.is_admin && p->affinity_mask == 0) {
                                    cui_muted(ui, "Elevated processes may require Administrator privileges to modify.");
                                }
                            }
                        }

                        if (p->hosted_service_count > 0) {
                            cui_card(ui, .pad = 12, .gap = 6) {
                                cui_label(ui, "Hosted Windows Services");
                                cui_text(ui, p->hosted_services, .font = CUI_FONT_MONO, .size = 11,
                                         .color = CUI_COLOR_TEXT_SECONDARY, .selectable = true);
                            }
                        }

                        cui_card(ui, .pad = 12, .gap = 6) {
                            cui_row(ui, .width = CUI_FILL, .align = CUI_ALIGN_CENTER) {
                                cui_label(ui, "Executable Path");
                                cui_spacer(ui);
                                if (p->image_path[0]) cui_copy_button(ui, "copy-proc-path", p->image_path);
                            }
                            cui_text(ui, p->image_path[0] ? p->image_path : "Access denied or system kernel process.",
                                     .font = CUI_FONT_MONO, .size = 11,
                                     .color = CUI_COLOR_TEXT_SECONDARY, .selectable = true);
                        }

                        cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true) {
                            if (p->image_path[0]) {
                                if (cui_button(ui, "Open Location", .icon = CUI_ICON_FOLDER_OPEN,
                                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                                    startup_service_reveal_in_explorer(p->image_path);
                                }
                            }
                            bool cant_kill = p->is_system_critical || p->is_self;
                            if (cui_button(ui, "End Process", .icon = CUI_ICON_X,
                                           .variant = CUI_BUTTON_DANGER, .size = CUI_SIZE_SM,
                                           .disabled = cant_kill)) {
                                cui_popover_open(ui, "insp-kill-proc");
                            }
                            if (cui_confirm_popover(ui, "insp-kill-proc",
                                                    .title = "End this process?",
                                                    .description = "Terminates the process immediately without saving open files.",
                                                    .confirm_label = "End Process",
                                                    .danger = true)) {
                                startup_service_terminate_process(page->service, p->pid, p->name);
                                page->inspector_open = false;
                            }
                            if (cui_button(ui, "Kill Process Tree", .icon = CUI_ICON_GIT_BRANCH,
                                           .variant = CUI_BUTTON_DANGER, .size = CUI_SIZE_SM,
                                           .disabled = cant_kill)) {
                                cui_popover_open(ui, "insp-kill-proc-tree");
                            }
                            if (cui_confirm_popover(ui, "insp-kill-proc-tree",
                                                    .title = "Kill entire process tree?",
                                                    .description = "Terminates this process and all descendant child processes immediately.",
                                                    .confirm_label = "Kill Process Tree",
                                                    .danger = true)) {
                                startup_service_kill_process_tree(page->service, p->pid, p->name);
                                page->inspector_open = false;
                            }
                        }
                    }
                }
            }
        }
    }
}

/* ---------------- Add Startup Entry Modal Dialog ---------------- */

static void draw_add_startup_dialog(startup_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    if (!page->add_dialog_open) return;

    cui_dialog(ui, "Add Startup Entry", &page->add_dialog_open,
               .description = "Register a program or script to launch automatically at Windows sign-in.",
               .width = 480) {
        cui_column(ui, .width = CUI_FILL, .gap = 12) {
            cui_input(ui, "add-startup-name", page->add_name, sizeof page->add_name,
                      .label = "Entry Name",
                      .placeholder = "e.g. My Utility",
                      .width = CUI_FILL);

            cui_column(ui, .width = CUI_FILL, .gap = 4) {
                cui_text(ui, "Executable or Script", .font = CUI_FONT_MEDIUM, .size = 12);
                cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                    cui_input(ui, "add-startup-exe", page->add_exe, sizeof page->add_exe,
                              .placeholder = "C:\\Path\\To\\App.exe",
                              .width = CUI_FILL);
                    if (cui_button(ui, "Browse…", .icon = CUI_ICON_FOLDER_OPEN,
                                   .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_MD)) {
                        char chosen[512] = { 0 };
                        if (cui_app_file_dialog(NULL, &(cui_file_dialog_opts){
                                .kind = CUI_FILE_OPEN,
                                .title = "Choose Startup Program or Script",
                                .filter_name = "Programs & Scripts",
                                .filter = "exe;bat;cmd;vbs;ps1;lnk",
                            }, chosen, sizeof chosen)) {
                            snprintf(page->add_exe, sizeof page->add_exe, "%s", chosen);
                            if (!page->add_name[0]) {
                                const char *slash = strrchr(chosen, '\\');
                                const char *stem = slash ? slash + 1 : chosen;
                                snprintf(page->add_name, sizeof page->add_name, "%s", stem);
                                char *dot = strrchr(page->add_name, '.');
                                if (dot) *dot = '\0';
                            }
                        }
                    }
                }
            }

            cui_input(ui, "add-startup-args", page->add_args, sizeof page->add_args,
                      .label = "Arguments (optional)",
                      .placeholder = "e.g. --minimized --tray",
                      .width = CUI_FILL);

            cui_column(ui, .width = CUI_FILL, .gap = 6) {
                cui_text(ui, "Scope", .font = CUI_FONT_MEDIUM, .size = 12);
                static const char *const scopes[] = { "Current User (HKCU)", "All Users (HKLM)" };
                cui_segmented(ui, "add-startup-scope", scopes, 2, &page->add_scope, .full_width = true);
                if (page->add_scope == 1 && !page->status.is_admin) {
                    cui_alert(ui, "Administrator privileges required for All Users",
                              .description = "Switch to Current User, or restart WinKit as Administrator.",
                              .tone = CUI_TONE_WARNING);
                }
            }

            char preview[1024] = { 0 };
            if (startup_build_command_line(page->add_exe, page->add_args, preview, sizeof preview)) {
                cui_column(ui, .width = CUI_FILL, .bg = CUI_COLOR_SURFACE_MUTED,
                           .radius = 8, .pad_x = 10, .pad_y = 8, .gap = 2) {
                    cui_text(ui, "Command preview", .size = 11, .color = CUI_COLOR_TEXT_MUTED);
                    cui_text(ui, preview, .font = CUI_FONT_MONO, .size = 11,
                             .color = CUI_COLOR_TEXT_SECONDARY);
                }
            }

            if (page->add_error[0]) {
                cui_alert(ui, page->add_error, .tone = CUI_TONE_DANGER);
            }

            cui_dialog_footer(ui) {
                if (cui_button(ui, "Cancel", .variant = CUI_BUTTON_SECONDARY)) {
                    page->add_dialog_open = false;
                }
                bool admin_blocked = (page->add_scope == 1 && !page->status.is_admin);
                if (cui_button(ui, "Add Entry", .icon = CUI_ICON_PLUS,
                               .variant = CUI_BUTTON_PRIMARY,
                               .disabled = admin_blocked)) {
                    char cmd[1024] = { 0 };
                    if (!page->add_name[0]) {
                        snprintf(page->add_error, sizeof page->add_error, "Please enter an entry name.");
                    } else if (!startup_build_command_line(page->add_exe, page->add_args, cmd, sizeof cmd)) {
                        snprintf(page->add_error, sizeof page->add_error, "Please specify an executable or script path.");
                    } else {
                        page->add_error[0] = '\0';
                        if (startup_service_add_startup_entry(page->service, page->add_name,
                                                              cmd, page->add_scope == 1)) {
                            page->add_dialog_open = false;
                        } else if (chrome) {
                            app_chrome_notify(chrome, ui, "Could not queue startup entry.", CUI_TONE_DANGER);
                        }
                    }
                }
            }
        }
    }
}

/* ---------------- Bottom Activity Bar ---------------- */

static void draw_activity_bar(startup_page_state *page, cui_ctx *ui, float pad_x) {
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
            snprintf(msg, sizeof msg, "Applying system change…");
        }
        cui_text(ui, msg, .font = CUI_FONT_MEDIUM, .size = 12, .nowrap = true);
        cui_spacer(ui);
        cui_progress(ui, 0.0f, .indeterminate = true, .width = CUI_PX(88), .height = 5);
    }
}

/* ---------------- Main Page Entry Point ---------------- */

void startup_page_draw(startup_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    if (!page || !ui) return;
    sync_service_state(page, ui, chrome, true);

    float pad_x = narrow ? 14.0f : 22.0f;
    float vp_w = cui_viewport_size(ui).x;
    bool compact_bar = narrow || vp_w < 1080.0f;

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL) {
        /* Top tab bar + contextual actions */
        cui_row(ui, .width = CUI_FILL, .pad_x = pad_x, .pad_y = 8,
                .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
            char t_start[32], t_tasks[32], t_svcs[32], t_procs[32];

            if (page->status.startup_loaded)
                snprintf(t_start, sizeof t_start, "Startup (%zu)", page->startups.count);
            else
                snprintf(t_start, sizeof t_start, "Startup");

            if (page->status.tasks_loaded)
                snprintf(t_tasks, sizeof t_tasks, "Tasks (%zu)", page->tasks.count);
            else
                snprintf(t_tasks, sizeof t_tasks, "Tasks");

            if (page->status.services_loaded)
                snprintf(t_svcs, sizeof t_svcs, "Services (%zu)", page->services.count);
            else
                snprintf(t_svcs, sizeof t_svcs, "Services");

            if (page->status.processes_loaded)
                snprintf(t_procs, sizeof t_procs, "Processes (%zu)", page->processes.count);
            else
                snprintf(t_procs, sizeof t_procs, "Processes");

            const char *tab_labels[STARTUP_TAB_COUNT] = { t_start, t_tasks, t_svcs, t_procs };
            static const char *const tab_icons[STARTUP_TAB_COUNT] = {
                CUI_ICON_ZAP, CUI_ICON_CLOCK, CUI_ICON_SERVER, CUI_ICON_ACTIVITY
            };

            int prev_tab = page->active_tab;
            cui_tabs(ui, "startup-tabs", tab_labels, STARTUP_TAB_COUNT, &page->active_tab,
                     .variant = CUI_TABS_PILL, .icons = tab_icons);
            if (page->active_tab != prev_tab && !page->screenshot_mode && page->service) {
                if (page->active_tab == STARTUP_TAB_PROCESSES) {
                    page->procs_live_monitoring = true;
                    if (!page->status.processes_busy) {
                        startup_service_request_scan_processes(page->service);
                        page->procs_last_poll_time = cui_time(ui);
                    }
                    cui_request_wakeup(ui, 0.08f);
                }
            }

            cui_spacer(ui);

            cui_row(ui, .gap = 6, .align = CUI_ALIGN_CENTER) {
                bool active_busy =
                    (page->active_tab == STARTUP_TAB_STARTUP && page->status.startup_busy) ||
                    (page->active_tab == STARTUP_TAB_TASKS && page->status.tasks_busy) ||
                    (page->active_tab == STARTUP_TAB_SERVICES && page->status.services_busy) ||
                    (page->active_tab == STARTUP_TAB_PROCESSES && page->status.processes_busy &&
                     (!page->procs_live_monitoring || !page->status.processes_loaded));

                if (page->active_tab == STARTUP_TAB_STARTUP) {
                    if (cui_button(ui, compact_bar ? "Add" : "Add Entry", .icon = CUI_ICON_PLUS,
                                   .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM,
                                   .tooltip = "Add a new Windows startup entry")) {
                        open_add_startup_dialog(page);
                    }
                } else if (page->active_tab == STARTUP_TAB_TASKS) {
                    if (compact_bar) {
                        if (cui_icon_button(ui, CUI_ICON_EXTERNAL_LINK, .size = CUI_SIZE_SM,
                                            .tooltip = "Open Windows Task Scheduler (taskschd.msc)")) {
                            startup_service_launch_mmc("taskschd.msc");
                        }
                    } else if (cui_button(ui, "Task Scheduler", .icon = CUI_ICON_EXTERNAL_LINK,
                                          .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                                          .tooltip = "Open Windows Task Scheduler (taskschd.msc)")) {
                        startup_service_launch_mmc("taskschd.msc");
                    }
                } else if (page->active_tab == STARTUP_TAB_SERVICES) {
                    if (compact_bar) {
                        if (cui_icon_button(ui, CUI_ICON_EXTERNAL_LINK, .size = CUI_SIZE_SM,
                                            .tooltip = "Open Windows Services console (services.msc)")) {
                            startup_service_launch_mmc("services.msc");
                        }
                    } else if (cui_button(ui, "Services.msc", .icon = CUI_ICON_EXTERNAL_LINK,
                                          .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                                          .tooltip = "Open Windows Services console (services.msc)")) {
                        startup_service_launch_mmc("services.msc");
                    }
                } else if (page->active_tab == STARTUP_TAB_PROCESSES) {
                    if (compact_bar) {
                        if (cui_icon_button(ui, CUI_ICON_EXTERNAL_LINK, .size = CUI_SIZE_SM,
                                            .tooltip = "Open Windows Task Manager (taskmgr.exe)")) {
                            startup_service_launch_mmc("taskmgr.exe");
                        }
                    } else if (cui_button(ui, "Task Manager", .icon = CUI_ICON_EXTERNAL_LINK,
                                          .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                                          .tooltip = "Open Windows Task Manager (taskmgr.exe)")) {
                        startup_service_launch_mmc("taskmgr.exe");
                    }
                }

                if (compact_bar) {
                    if (cui_icon_button(ui, CUI_ICON_REFRESH_CW, .size = CUI_SIZE_SM,
                                        .loading = active_busy,
                                        .tooltip = "Refresh current tab")) {
                        if (page->active_tab == STARTUP_TAB_STARTUP)
                            startup_service_request_scan_startup(page->service);
                        else if (page->active_tab == STARTUP_TAB_TASKS)
                            startup_service_request_scan_tasks(page->service);
                        else if (page->active_tab == STARTUP_TAB_SERVICES)
                            startup_service_request_scan_services(page->service);
                        else
                            startup_service_request_scan_processes(page->service);
                    }
                } else {
                    if (cui_button(ui, "Refresh", .icon = CUI_ICON_REFRESH_CW,
                                   .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                                   .loading = active_busy,
                                   .tooltip = "Refresh current tab")) {
                        if (page->active_tab == STARTUP_TAB_STARTUP)
                            startup_service_request_scan_startup(page->service);
                        else if (page->active_tab == STARTUP_TAB_TASKS)
                            startup_service_request_scan_tasks(page->service);
                        else if (page->active_tab == STARTUP_TAB_SERVICES)
                            startup_service_request_scan_services(page->service);
                        else
                            startup_service_request_scan_processes(page->service);
                    }
                }

                if (cui_icon_button(ui, CUI_ICON_DOWNLOAD, .size = CUI_SIZE_SM,
                                    .tooltip = "Export JSON snapshot (Ctrl+S)")) {
                    startup_page_trigger_export(page, ui, chrome);
                }
            }
        }
        cui_separator(ui);

        /* Active tab body */
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .pad_x = pad_x, .pad_top = 12, .pad_bottom = 12, .gap = 10) {
            switch (page->active_tab) {
            case STARTUP_TAB_STARTUP:
                draw_startup_tab(page, ui, chrome, narrow);
                break;
            case STARTUP_TAB_TASKS:
                draw_tasks_tab(page, ui, chrome, narrow);
                break;
            case STARTUP_TAB_SERVICES:
                draw_services_tab(page, ui, chrome, narrow);
                break;
            case STARTUP_TAB_PROCESSES:
                draw_processes_tab(page, ui, chrome, narrow);
                break;
            default:
                page->active_tab = STARTUP_TAB_STARTUP;
                draw_startup_tab(page, ui, chrome, narrow);
                break;
            }
        }

        draw_activity_bar(page, ui, pad_x);
    }

    draw_inspector_sheet(page, ui, chrome, narrow);
    draw_add_startup_dialog(page, ui, chrome);
    schedule_processes_live_poll(page, ui);
}

/* ---------------- Command Palette Integration ---------------- */

static void cmd_refresh_all(cui_ctx *ui, void *user) {
    (void)ui;
    startup_page_state *page = user;
    if (page && page->service) startup_service_request_scan_all(page->service);
}

static void cmd_add_startup(cui_ctx *ui, void *user) {
    (void)ui;
    startup_page_state *page = user;
    if (page) {
        page->active_tab = STARTUP_TAB_STARTUP;
        open_add_startup_dialog(page);
    }
}

static void cmd_open_taskschd(cui_ctx *ui, void *user) {
    (void)ui; (void)user;
    startup_service_launch_mmc("taskschd.msc");
}

static void cmd_open_services_msc(cui_ctx *ui, void *user) {
    (void)ui; (void)user;
    startup_service_launch_mmc("services.msc");
}

static void cmd_open_taskmgr(cui_ctx *ui, void *user) {
    (void)ui; (void)user;
    startup_service_launch_mmc("taskmgr.exe");
}

static void cmd_export_snapshot(cui_ctx *ui, void *user) {
    startup_page_state *page = user;
    if (page && ui) startup_page_trigger_export(page, ui, NULL);
}

void startup_page_provide_palette_commands(startup_page_state *page, app_palette_builder *builder) {
    if (!page || !builder) return;
    app_palette_add(builder, &(app_palette_command){
        .title = "Startup & Services: Refresh All",
        .icon = CUI_ICON_REFRESH_CW,
        .group = "Startup & Services",
        .on_trigger = cmd_refresh_all,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Startup & Services: Add Startup Entry…",
        .icon = CUI_ICON_PLUS,
        .group = "Startup & Services",
        .on_trigger = cmd_add_startup,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Startup & Services: Export JSON Snapshot…",
        .icon = CUI_ICON_DOWNLOAD,
        .group = "Startup & Services",
        .on_trigger = cmd_export_snapshot,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Open Windows Task Scheduler (taskschd.msc)",
        .icon = CUI_ICON_CLOCK,
        .group = "Startup & Services",
        .on_trigger = cmd_open_taskschd,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Open Windows Services Console (services.msc)",
        .icon = CUI_ICON_SERVER,
        .group = "Startup & Services",
        .on_trigger = cmd_open_services_msc,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Open Windows Task Manager (taskmgr.exe)",
        .icon = CUI_ICON_ACTIVITY,
        .group = "Startup & Services",
        .on_trigger = cmd_open_taskmgr,
        .user = page,
    });
}
