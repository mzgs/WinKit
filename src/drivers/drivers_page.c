#include "drivers_page.h"
#include <cui/cui_app.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DRIVERS_TERM_TEXT_CAP  (256 * 1024)
#define DRIVERS_TERM_LINE_CAP  4096

/* ---------------- Memory & lookup helpers ---------------- */

static bool ensure_bool_array(bool **arr, size_t *cap, size_t needed) {
    if (needed <= *cap) return true;
    size_t next = *cap ? *cap * 2 : 32;
    while (next < needed) next *= 2;
    bool *grown = realloc(*arr, next * sizeof(bool));
    if (!grown) return false;
    memset(grown + *cap, 0, (next - *cap) * sizeof(bool));
    *arr = grown;
    *cap = next;
    return true;
}

static bool ensure_view_scratch(drivers_page_state *page, size_t needed) {
    if (needed <= page->view_cap) return true;
    size_t next = page->view_cap ? page->view_cap * 2 : 64;
    while (next < needed) next *= 2;
    int *idx = realloc(page->view_indices, next * sizeof(int));
    if (!idx) return false;
    page->view_indices = idx;
    bool *sel = realloc(page->view_sel, next * sizeof(bool));
    if (!sel) return false;
    page->view_sel = sel;
    page->view_cap = next;
    return true;
}

static void sync_update_selection(const driver_update_list *old_list, const bool *old_sel,
                                  const driver_update_list *new_list,
                                  bool **sel_ptr, size_t *sel_cap) {
    if (!ensure_bool_array(sel_ptr, sel_cap, new_list->count)) return;
    bool *next_sel = NULL;
    if (new_list->count > 0) {
        next_sel = calloc(new_list->count, sizeof(bool));
    }
    if (next_sel && old_list && old_sel) {
        for (size_t i = 0; i < new_list->count; ++i) {
            for (size_t j = 0; j < old_list->count; ++j) {
                if (old_sel[j] && drivers_str_eq_ci(new_list->items[i].update_id, old_list->items[j].update_id)) {
                    next_sel[i] = true;
                    break;
                }
            }
        }
    }
    if (new_list->count > 0) {
        if (next_sel) {
            memcpy(*sel_ptr, next_sel, new_list->count * sizeof(bool));
            free(next_sel);
        } else {
            memset(*sel_ptr, 0, new_list->count * sizeof(bool));
        }
    }
}

static const driver_job *find_active_job(const drivers_page_state *page,
                                         driver_job_kind kind, const char *target_id) {
    if (!page || !target_id || !target_id[0]) return NULL;
    for (size_t i = 0; i < page->job_count; ++i) {
        const driver_job *j = &page->jobs[i];
        if ((j->status == DRIVER_JOB_QUEUED || j->status == DRIVER_JOB_RUNNING) &&
            j->kind == kind && drivers_str_eq_ci(j->target_id, target_id)) {
            return j;
        }
    }
    return NULL;
}

static const driver_job *find_running_job(const drivers_page_state *page) {
    for (size_t i = 0; i < page->job_count; ++i) {
        if (page->jobs[i].status == DRIVER_JOB_RUNNING) return &page->jobs[i];
    }
    return NULL;
}

static const driver_device *find_device_by_instance(const drivers_page_state *page, const char *inst_id) {
    if (!page || !inst_id || !inst_id[0]) return NULL;
    for (size_t i = 0; i < page->devices.count; ++i) {
        if (drivers_str_eq_ci(page->devices.items[i].instance_id, inst_id)) {
            return &page->devices.items[i];
        }
    }
    return NULL;
}

static const char *job_kind_verb(driver_job_kind kind) {
    switch (kind) {
    case DRIVER_JOB_INSTALL_UPDATE:       return "Update";
    case DRIVER_JOB_BACKUP_ALL:           return "Backup";
    case DRIVER_JOB_BACKUP_ONE:           return "Backup";
    case DRIVER_JOB_RESTORE_FOLDER:       return "Restore";
    case DRIVER_JOB_DELETE_STORE_PKG:     return "Remove";
    case DRIVER_JOB_CREATE_RESTORE_POINT: return "Restore Point";
    default:                              return "Task";
    }
}

static const char *status_badge_label(driver_device_status st) {
    switch (st) {
    case DRIVER_STATUS_UPDATE_AVAILABLE: return "Update";
    case DRIVER_STATUS_MISSING:          return "Missing";
    case DRIVER_STATUS_ERROR:            return "Error";
    case DRIVER_STATUS_DISABLED:         return "Disabled";
    default:                             return "Installed";
    }
}

static cui_tone status_badge_tone(driver_device_status st) {
    switch (st) {
    case DRIVER_STATUS_UPDATE_AVAILABLE: return CUI_TONE_WARNING;
    case DRIVER_STATUS_MISSING:          return CUI_TONE_DANGER;
    case DRIVER_STATUS_ERROR:            return CUI_TONE_DANGER;
    case DRIVER_STATUS_DISABLED:         return CUI_TONE_NEUTRAL;
    default:                             return CUI_TONE_SUCCESS;
    }
}

static int status_sort_rank(driver_device_status st) {
    switch (st) {
    case DRIVER_STATUS_MISSING:          return 0;
    case DRIVER_STATUS_ERROR:            return 1;
    case DRIVER_STATUS_UPDATE_AVAILABLE: return 2;
    case DRIVER_STATUS_DISABLED:         return 3;
    default:                             return 4;
    }
}

static void open_device_inspector(drivers_page_state *page, const driver_device *dev) {
    if (!page || !dev) return;
    snprintf(page->inspector_instance_id, sizeof page->inspector_instance_id, "%s", dev->instance_id);
    page->inspector_open = true;
}

static void open_ms_catalog_for_hwid(const char *hwid, cui_ctx *ui, app_chrome *chrome) {
    char url[DRIVER_URL_MAX];
    if (drivers_catalog_search_url(hwid, url, sizeof url)) {
        cui_app_open_url(url);
    } else if (chrome && ui) {
        app_chrome_notify(chrome, ui, "No Hardware ID available for catalog lookup.", CUI_TONE_WARNING);
    }
}

static void trigger_relaunch_admin(cui_ctx *ui, app_chrome *chrome) {
    bool cancelled = false;
    const char *settings_path = chrome ? chrome->cli.settings_path : NULL;
    bool sw = chrome ? chrome->cli.software_renderer : false;
    if (drivers_relaunch_as_admin(settings_path, sw, &cancelled)) {
        cui_app_quit(NULL);
    } else if (chrome && ui) {
        app_chrome_notify(chrome, ui,
                          cancelled ? "Administrator elevation cancelled."
                                    : "Could not restart WinKit as Administrator.",
                          cancelled ? CUI_TONE_INFO : CUI_TONE_DANGER);
    }
}

static bool enqueue_driver_update(drivers_page_state *page, cui_ctx *ui, app_chrome *chrome,
                                  const driver_update *upd) {
    if (!page || !page->service || !upd) return false;
    if (!page->status.is_admin) {
        if (chrome && ui) {
            app_chrome_notify(chrome, ui,
                              "Administrator privileges required. Click \"Restart as Administrator\" to install driver updates.",
                              CUI_TONE_WARNING);
        }
        return false;
    }
    if (page->create_restore_point && !page->restore_point_created_session) {
        if (drivers_service_enqueue_restore_point(page->service, NULL)) {
            page->restore_point_created_session = true;
        }
    }
    const char *label = upd->matched_device_name[0] ? upd->matched_device_name
                      : (upd->driver_model[0] ? upd->driver_model : upd->title);
    bool ok = drivers_service_enqueue_update(page->service, upd->update_id, label, NULL);
    if (ok && page->auto_open_log) page->drawer_open = true;
    return ok;
}

static void trigger_backup_all_dialog(drivers_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    char folder[DRIVER_PATH_MAX] = { 0 };
    if (cui_app_file_dialog(NULL, &(cui_file_dialog_opts){
            .kind = CUI_FILE_FOLDER,
            .title = "Choose folder to export all third-party drivers",
        }, folder, sizeof folder)) {
        if (drivers_service_enqueue_backup_all(page->service, folder, NULL)) {
            if (page->auto_open_log) page->drawer_open = true;
            if (chrome && ui) {
                app_chrome_notify(chrome, ui, "Queued full third-party driver backup.", CUI_TONE_INFO);
            }
        }
    }
}

static void trigger_backup_one_dialog(drivers_page_state *page, cui_ctx *ui, app_chrome *chrome,
                                      const char *oem_inf, const char *display_name) {
    char folder[DRIVER_PATH_MAX] = { 0 };
    if (cui_app_file_dialog(NULL, &(cui_file_dialog_opts){
            .kind = CUI_FILE_FOLDER,
            .title = "Choose folder to export driver package",
        }, folder, sizeof folder)) {
        if (drivers_service_enqueue_backup_one(page->service, oem_inf, display_name, folder, NULL)) {
            if (page->auto_open_log) page->drawer_open = true;
            if (chrome && ui) {
                char msg[192];
                snprintf(msg, sizeof msg, "Queued backup for %s.", oem_inf);
                app_chrome_notify(chrome, ui, msg, CUI_TONE_INFO);
            }
        }
    }
}

static void trigger_restore_folder_dialog(drivers_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    if (!page->status.is_admin) {
        if (chrome && ui) {
            app_chrome_notify(chrome, ui,
                              "Administrator privileges required to install local drivers.",
                              CUI_TONE_WARNING);
        }
        return;
    }
    char folder[DRIVER_PATH_MAX] = { 0 };
    if (cui_app_file_dialog(NULL, &(cui_file_dialog_opts){
            .kind = CUI_FILE_FOLDER,
            .title = "Choose driver backup or .INF folder to install",
        }, folder, sizeof folder)) {
        if (drivers_service_enqueue_restore_folder(page->service, folder, NULL)) {
            if (page->auto_open_log) page->drawer_open = true;
            if (chrome && ui) {
                app_chrome_notify(chrome, ui, "Queued driver installation from local folder.", CUI_TONE_INFO);
            }
        }
    }
}

/* ---------------- Service synchronization ---------------- */

static void sync_service_state(drivers_page_state *page, cui_ctx *ui, app_chrome *chrome,
                               bool start_if_needed) {
    if (!page || !page->service) return;

    if (start_if_needed && !page->initial_scan_started && !page->screenshot_mode) {
        page->initial_scan_started = true;
        drivers_service_request_local_scan(page->service);
        drivers_service_request_wua_scan(page->service);
    }

    drivers_service_get_status(page->service, &page->status);

    if (page->status.local_generation != page->synced_local_gen) {
        page->synced_local_gen = page->status.local_generation;
        drivers_service_copy_devices(page->service, &page->devices);
        drivers_service_copy_store(page->service, &page->store);
        drivers_service_copy_system_info(page->service, &page->sys_info);
    }

    if (page->status.wua_generation != page->synced_wua_gen) {
        page->synced_wua_gen = page->status.wua_generation;
        driver_update_list next_updates;
        driver_update_list_init(&next_updates);
        if (drivers_service_copy_updates(page->service, &next_updates)) {
            sync_update_selection(&page->updates, page->updates_sel,
                                  &next_updates, &page->updates_sel, &page->updates_sel_cap);
            driver_update_list_free(&page->updates);
            page->updates = next_updates;
        } else {
            driver_update_list_free(&next_updates);
        }
    }

    if (page->status.queue_generation != page->synced_queue_gen) {
        page->synced_queue_gen = page->status.queue_generation;
        page->job_count = drivers_service_copy_jobs(page->service, page->jobs, DRIVER_MAX_JOBS);
    }

    char chunk[4096];
    for (int iter = 0; iter < 16; ++iter) {
        size_t got = drivers_service_drain_output(page->service, chunk, sizeof chunk);
        if (got == 0) break;
        if (page->term_text && page->term_lines) {
            cui_terminal_write(&page->term, chunk, (int)got);
            page->has_term_output = true;
        }
    }

    driver_job ev;
    while (drivers_service_pop_event(page->service, &ev)) {
        if (!chrome || !ui) continue;
        char msg[256];
        if (ev.status == DRIVER_JOB_SUCCEEDED) {
            if (ev.reboot_required) {
                snprintf(msg, sizeof msg, "Completed: %s (restart recommended).", ev.name);
                page->reboot_banner_dismissed = false;
            } else {
                snprintf(msg, sizeof msg, "Completed: %s.", ev.name);
            }
            app_chrome_notify(chrome, ui, msg, CUI_TONE_SUCCESS);
        } else if (ev.status == DRIVER_JOB_CANCELLED) {
            snprintf(msg, sizeof msg, "Cancelled: %s.", ev.name);
            app_chrome_notify(chrome, ui, msg, CUI_TONE_WARNING);
        } else if (ev.status == DRIVER_JOB_FAILED) {
            snprintf(msg, sizeof msg, "Failed: %s — %s",
                     ev.name, ev.error[0] ? ev.error : "See output log.");
            app_chrome_notify(chrome, ui, msg, CUI_TONE_DANGER);
        }
    }

    if (ui && drivers_service_is_busy(page->service)) {
        cui_request_wakeup(ui, 0.08f);
    }
}

void drivers_page_init(drivers_page_state *page, bool screenshot_mode) {
    if (!page) return;
    memset(page, 0, sizeof *page);
    page->screenshot_mode = screenshot_mode;
    page->active_tab = DRIVERS_TAB_UPDATES;
    page->auto_open_log = true;
    page->create_restore_point = false;
    page->installed_sort.column = 5; /* Sort by Status first so updates/issues rise to the top */
    page->installed_sort.descending = false;
    page->store_sort.column = 5;     /* Sort by Status/In-Use or Published Name */

    driver_device_list_init(&page->devices);
    driver_update_list_init(&page->updates);
    driver_store_list_init(&page->store);

    page->term_text = malloc(DRIVERS_TERM_TEXT_CAP);
    page->term_lines = malloc(DRIVERS_TERM_LINE_CAP * sizeof *page->term_lines);
    if (page->term_text && page->term_lines) {
        cui_terminal_init(&page->term, page->term_text, DRIVERS_TERM_TEXT_CAP,
                          page->term_lines, DRIVERS_TERM_LINE_CAP);
        cui_terminal_printf(&page->term,
                            "\x1b[2mReady. Driver update, backup, restore, and cleanup logs stream here.\x1b[0m\n");
    }

    page->service = drivers_service_create();
    if (page->service) {
        drivers_service_get_status(page->service, &page->status);
    }
}

void drivers_page_shutdown(drivers_page_state *page) {
    if (!page) return;
    if (page->service) {
        drivers_service_destroy(page->service);
        page->service = NULL;
    }
    driver_device_list_free(&page->devices);
    driver_update_list_free(&page->updates);
    driver_store_list_free(&page->store);
    free(page->updates_sel);
    free(page->view_indices);
    free(page->view_sel);
    free(page->term_text);
    free(page->term_lines);
    memset(page, 0, sizeof *page);
}

void drivers_page_tick_background(drivers_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    sync_service_state(page, ui, chrome, false);
}

void drivers_page_focus_search(drivers_page_state *page) {
    if (page) page->focus_search_pending = true;
}

const char *drivers_page_sidebar_badge(drivers_page_state *page) {
    if (!page) return NULL;
    size_t actionable = page->updates.count + page->status.missing_count + page->status.error_count;
    if (actionable == 0) return NULL;
    if (actionable > 99) {
        snprintf(page->badge_buf, sizeof page->badge_buf, "99+");
    } else {
        snprintf(page->badge_buf, sizeof page->badge_buf, "%zu", actionable);
    }
    return page->badge_buf;
}

/* ---------------- Sorting helpers ---------------- */

typedef struct {
    const driver_device_list *devices;
    const driver_update_list *updates;
    const driver_store_list *store;
    int col;
    bool desc;
} drv_sort_ctx;

static drv_sort_ctx g_drv_sort;

static int cmp_device_indices(const void *pa, const void *pb) {
    int ia = *(const int *)pa;
    int ib = *(const int *)pb;
    const driver_device *a = &g_drv_sort.devices->items[ia];
    const driver_device *b = &g_drv_sort.devices->items[ib];
    int cmp = 0;
    switch (g_drv_sort.col) {
    case 0: cmp = drivers_str_cmp_ci(a->name, b->name); break;
    case 1: cmp = drivers_str_cmp_ci(drivers_category_label(a->category),
                                     drivers_category_label(b->category)); break;
    case 2: cmp = drivers_str_cmp_ci(a->provider[0] ? a->provider : a->manufacturer,
                                     b->provider[0] ? b->provider : b->manufacturer); break;
    case 3: cmp = drivers_str_cmp_ci(a->version, b->version); break;
    case 4: cmp = (a->date_ymd < b->date_ymd) ? -1 : (a->date_ymd > b->date_ymd ? 1 : 0); break;
    case 5: cmp = status_sort_rank(a->status) - status_sort_rank(b->status); break;
    default: cmp = drivers_str_cmp_ci(a->name, b->name); break;
    }
    if (cmp == 0) cmp = drivers_str_cmp_ci(a->name, b->name);
    if (cmp == 0) cmp = ia - ib;
    return g_drv_sort.desc ? -cmp : cmp;
}

static int cmp_update_indices(const void *pa, const void *pb) {
    int ia = *(const int *)pa;
    int ib = *(const int *)pb;
    const driver_update *a = &g_drv_sort.updates->items[ia];
    const driver_update *b = &g_drv_sort.updates->items[ib];
    const char *na = a->matched_device_name[0] ? a->matched_device_name : a->title;
    const char *nb = b->matched_device_name[0] ? b->matched_device_name : b->title;
    int cmp = 0;
    switch (g_drv_sort.col) {
    case 0: cmp = drivers_str_cmp_ci(na, nb); break;
    case 1: cmp = drivers_str_cmp_ci(drivers_category_label(a->category),
                                     drivers_category_label(b->category)); break;
    case 2: cmp = drivers_str_cmp_ci(a->installed_version, b->installed_version); break;
    case 3: cmp = (a->driver_date_ymd < b->driver_date_ymd) ? -1
                : (a->driver_date_ymd > b->driver_date_ymd ? 1 : 0); break;
    case 4: cmp = (a->download_bytes < b->download_bytes) ? -1
                : (a->download_bytes > b->download_bytes ? 1 : 0); break;
    default: cmp = drivers_str_cmp_ci(na, nb); break;
    }
    if (cmp == 0) cmp = drivers_str_cmp_ci(na, nb);
    if (cmp == 0) cmp = ia - ib;
    return g_drv_sort.desc ? -cmp : cmp;
}

static int cmp_store_indices(const void *pa, const void *pb) {
    int ia = *(const int *)pa;
    int ib = *(const int *)pb;
    const driver_store_entry *a = &g_drv_sort.store->items[ia];
    const driver_store_entry *b = &g_drv_sort.store->items[ib];
    int cmp = 0;
    switch (g_drv_sort.col) {
    case 0: cmp = drivers_str_cmp_ci(a->published_name, b->published_name); break;
    case 1: cmp = drivers_str_cmp_ci(a->original_name, b->original_name); break;
    case 2: cmp = drivers_str_cmp_ci(a->provider, b->provider); break;
    case 3: cmp = drivers_str_cmp_ci(a->class_name, b->class_name); break;
    case 4: cmp = (a->date_ymd < b->date_ymd) ? -1 : (a->date_ymd > b->date_ymd ? 1 : 0); break;
    case 5: cmp = (int)a->in_use - (int)b->in_use; break;
    default: cmp = drivers_str_cmp_ci(a->published_name, b->published_name); break;
    }
    if (cmp == 0) cmp = drivers_str_cmp_ci(a->published_name, b->published_name);
    if (cmp == 0) cmp = ia - ib;
    return g_drv_sort.desc ? -cmp : cmp;
}

static void draw_search_input(drivers_page_state *page, cui_ctx *ui, const char *id,
                              char *buf, size_t cap, const char *placeholder) {
    cui_search(ui, id, buf, cap, .placeholder = placeholder,
               .size = CUI_SIZE_SM, .width = CUI_FILL);
    if (page->focus_search_pending) {
        page->focus_search_pending = false;
        cui_set_focus(ui, cui_make_id(ui, id));
    }
}

/* ---------------- Tab 1: Updates & Hardware Summary ---------------- */

static void draw_vendor_summary_strip(drivers_page_state *page, cui_ctx *ui, bool narrow) {
    bool has_gpu = page->sys_info.gpu_name[0] != '\0';
    bool has_oem = page->sys_info.manufacturer[0] != '\0' || page->sys_info.baseboard_manufacturer[0] != '\0';

    if (narrow) {
        cui_card(ui, .pad = 10, .gap = 6) {
            cui_row(ui, .width = CUI_FILL, .gap = 6, .wrap = true, .align = CUI_ALIGN_CENTER) {
                char buf[48];
                if (page->status.wua_loaded) {
                    snprintf(buf, sizeof buf, "%zu Update%s",
                             page->updates.count, page->updates.count == 1 ? "" : "s");
                    cui_badge(ui, buf,
                              .tone = page->updates.count > 0 ? CUI_TONE_WARNING : CUI_TONE_SUCCESS,
                              .dot = true, .size = CUI_SIZE_SM);
                } else if (page->status.wua_busy) {
                    cui_badge(ui, "Scanning…", .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
                } else {
                    cui_badge(ui, "Not scanned", .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                }
                size_t issues = page->status.missing_count + page->status.error_count;
                if (issues > 0) {
                    snprintf(buf, sizeof buf, "%zu Issue%s", issues, issues == 1 ? "" : "s");
                    cui_badge(ui, buf, .tone = CUI_TONE_DANGER, .dot = true, .size = CUI_SIZE_SM);
                }
                if (page->status.local_loaded) {
                    snprintf(buf, sizeof buf, "%zu Devices", page->status.key_device_count);
                    cui_badge(ui, buf, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                }
                cui_spacer(ui);
                cui_badge(ui, page->status.is_admin ? "Admin" : "Standard",
                          .tone = page->status.is_admin ? CUI_TONE_SUCCESS : CUI_TONE_NEUTRAL,
                          .dot = page->status.is_admin, .size = CUI_SIZE_SM);
            }
            cui_row(ui, .width = CUI_FILL, .gap = 6, .wrap = true, .align = CUI_ALIGN_CENTER) {
                if (page->sys_info.gpu_support_url[0]) {
                    char btn[64];
                    snprintf(btn, sizeof btn, "%s Drivers##narrow-gpu",
                             page->sys_info.gpu_vendor[0] ? page->sys_info.gpu_vendor : "GPU");
                    if (cui_button(ui, btn, .icon = CUI_ICON_EXTERNAL_LINK,
                                   .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                        cui_app_open_url(page->sys_info.gpu_support_url);
                    }
                }
                if (page->sys_info.oem_support_url[0]) {
                    if (cui_button(ui, "OEM Site##narrow-oem", .icon = CUI_ICON_EXTERNAL_LINK,
                                   .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                        cui_app_open_url(page->sys_info.oem_support_url);
                    }
                }
                if (cui_button(ui, "MS Catalog##narrow-mscat", .icon = CUI_ICON_GLOBE,
                               .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM)) {
                    cui_app_open_url("https://www.catalog.update.microsoft.com/");
                }
            }
        }
        return;
    }

    cui_box(ui, .dir = CUI_GRID, .columns = 3, .min_column_width = 185.0f, .gap = 10) {
        /* Card 1: Driver Health & Updates */
        cui_card(ui, .pad = 10, .gap = 5) {
            cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
                cui_icon(ui, CUI_ICON_CPU, 15, CUI_COLOR_TEXT_SECONDARY);
                cui_text(ui, "Driver Status", .font = CUI_FONT_MEDIUM, .size = 13, .nowrap = true);
                cui_spacer(ui);
                if (page->status.wua_busy || page->status.local_busy) {
                    cui_spinner(ui, 13);
                }
            }
            cui_row(ui, .width = CUI_FILL, .gap = 6, .wrap = true, .align = CUI_ALIGN_CENTER) {
                char buf[48];
                if (page->status.wua_loaded) {
                    snprintf(buf, sizeof buf, "%zu Update%s",
                             page->updates.count, page->updates.count == 1 ? "" : "s");
                    cui_badge(ui, buf,
                              .tone = page->updates.count > 0 ? CUI_TONE_WARNING : CUI_TONE_SUCCESS,
                              .dot = true, .size = CUI_SIZE_SM);
                } else if (page->status.wua_busy) {
                    cui_badge(ui, "Scanning…", .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
                } else {
                    cui_badge(ui, "Not scanned", .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                }

                size_t issues = page->status.missing_count + page->status.error_count;
                if (issues > 0) {
                    snprintf(buf, sizeof buf, "%zu Issue%s", issues, issues == 1 ? "" : "s");
                    cui_badge(ui, buf, .tone = CUI_TONE_DANGER, .dot = true, .size = CUI_SIZE_SM);
                }
                if (page->status.local_loaded) {
                    snprintf(buf, sizeof buf, "%zu Devices", page->status.key_device_count);
                    cui_badge(ui, buf, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                }
            }
            cui_text(ui, "Windows Update WHQL catalog.",
                     .size = 11, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true, .width = CUI_FILL);
        }

        /* Card 2: Graphics / GPU Direct Source */
        cui_card(ui, .pad = 10, .gap = 5) {
            cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
                cui_icon(ui, CUI_ICON_MONITOR, 15, CUI_COLOR_TEXT_SECONDARY);
                cui_text(ui, "Graphics", .font = CUI_FONT_MEDIUM, .size = 13, .nowrap = true);
                cui_spacer(ui);
                if (page->sys_info.gpu_vendor[0]) {
                    cui_badge(ui, page->sys_info.gpu_vendor, .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
                }
            }
            cui_text(ui, has_gpu ? page->sys_info.gpu_name : "Detecting display adapter…",
                     .size = 12, .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true, .width = CUI_FILL);
            cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
                if (page->sys_info.gpu_support_url[0]) {
                    char btn[64];
                    snprintf(btn, sizeof btn, "%s Drivers##gpu-url",
                             page->sys_info.gpu_vendor[0] ? page->sys_info.gpu_vendor : "GPU");
                    if (cui_button(ui, btn, .icon = CUI_ICON_EXTERNAL_LINK,
                                   .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                        cui_app_open_url(page->sys_info.gpu_support_url);
                    }
                } else {
                    cui_text(ui, "Direct GPU vendor downloads.",
                             .size = 11, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true, .width = CUI_FILL);
                }
            }
        }

        /* Card 3: PC / Motherboard OEM & Safety */
        cui_card(ui, .pad = 10, .gap = 5) {
            cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
                cui_icon(ui, CUI_ICON_SHIELD, 15, CUI_COLOR_TEXT_SECONDARY);
                cui_text(ui, "System", .font = CUI_FONT_MEDIUM, .size = 13, .nowrap = true);
                cui_spacer(ui);
                if (page->status.is_admin) {
                    cui_badge(ui, "Admin", .tone = CUI_TONE_SUCCESS, .dot = true, .size = CUI_SIZE_SM);
                } else {
                    cui_badge(ui, "Standard", .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                }
            }
            char sys_label[192];
            if (has_oem) {
                const char *mfr = page->sys_info.manufacturer[0] ? page->sys_info.manufacturer
                                : page->sys_info.baseboard_manufacturer;
                const char *prod = page->sys_info.product_name[0] ? page->sys_info.product_name
                                 : page->sys_info.baseboard_product;
                if (prod[0] && !drivers_str_contains_ci(prod, "To Be Filled") &&
                    !drivers_str_contains_ci(prod, "Default string")) {
                    snprintf(sys_label, sizeof sys_label, "%s · %s", mfr, prod);
                } else {
                    snprintf(sys_label, sizeof sys_label, "%s", mfr);
                }
            } else {
                snprintf(sys_label, sizeof sys_label, "Reading system board info…");
            }
            cui_text(ui, sys_label, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY,
                     .nowrap = true, .width = CUI_FILL);
            cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
                if (page->sys_info.oem_support_url[0]) {
                    if (cui_button(ui, "OEM Site##oem-url", .icon = CUI_ICON_EXTERNAL_LINK,
                                   .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                        cui_app_open_url(page->sys_info.oem_support_url);
                    }
                }
                if (cui_button(ui, "MS Catalog##mscat-home", .icon = CUI_ICON_GLOBE,
                               .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                               .tooltip = "Open Microsoft Update Catalog in browser")) {
                    cui_app_open_url("https://www.catalog.update.microsoft.com/");
                }
            }
        }
    }
}

static void draw_problem_devices_strip(drivers_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    size_t issue_count = page->status.missing_count + page->status.error_count;
    if (issue_count == 0) return;

    cui_card(ui, .pad = 12, .gap = 8, .border_color = CUI_COLOR_DANGER) {
        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
            cui_icon(ui, CUI_ICON_TRIANGLE_ALERT, 16, CUI_COLOR_DANGER);
            char heading[96];
            snprintf(heading, sizeof heading, "%zu Device%s Missing or Reporting Driver Errors",
                     issue_count, issue_count == 1 ? "" : "s");
            cui_text(ui, heading, .font = CUI_FONT_MEDIUM, .size = 13);
        }
        int shown = 0;
        for (size_t i = 0; i < page->devices.count && shown < 5; ++i) {
            const driver_device *d = &page->devices.items[i];
            if (d->status != DRIVER_STATUS_MISSING && d->status != DRIVER_STATUS_ERROR) continue;
            shown++;
            cui_push_id_int(ui, (int)i);
            cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
                cui_badge(ui, status_badge_label(d->status), .tone = CUI_TONE_DANGER, .size = CUI_SIZE_SM);
                cui_text(ui, d->name, .font = CUI_FONT_MEDIUM, .size = 12, .nowrap = true);
                cui_text(ui, d->problem_desc, .size = 11, .color = CUI_COLOR_TEXT_MUTED,
                         .nowrap = true, .width = CUI_FILL);
                if (d->matched_update_idx >= 0 && (size_t)d->matched_update_idx < page->updates.count) {
                    const driver_update *u = &page->updates.items[d->matched_update_idx];
                    if (cui_button(ui, "Install Update", .icon = CUI_ICON_DOWNLOAD,
                                   .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM)) {
                        enqueue_driver_update(page, ui, chrome, u);
                    }
                }
                if (d->hardware_id[0]) {
                    if (cui_button(ui, "MS Catalog", .icon = CUI_ICON_EXTERNAL_LINK,
                                   .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                        open_ms_catalog_for_hwid(d->hardware_id, ui, chrome);
                    }
                }
                if (cui_button(ui, "Inspect", .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM)) {
                    open_device_inspector(page, d);
                }
            }
            cui_pop_id(ui);
        }
        if (issue_count > 5) {
            if (cui_button(ui, "View all issues in Installed tab…",
                           .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM)) {
                page->installed_status_filter = 1;
                page->active_tab = DRIVERS_TAB_INSTALLED;
            }
        }
    }
}

static void draw_updates_tab(drivers_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    draw_vendor_summary_strip(page, ui, narrow);
    draw_problem_devices_strip(page, ui, chrome);

    if (page->status.wua_status == WUA_STATUS_SERVICE_DISABLED ||
        page->status.wua_status == WUA_STATUS_ERROR) {
        cui_column(ui, .width = CUI_FILL, .gap = 8) {
            cui_alert(ui,
                      page->status.wua_status == WUA_STATUS_SERVICE_DISABLED
                          ? "Windows Update service is disabled"
                          : "Windows Update driver scan failed",
                      .description = page->status.wua_error[0]
                          ? page->status.wua_error
                          : "Enable the Windows Update service or use Microsoft Update Catalog / Vendor links to install drivers manually.",
                      .tone = CUI_TONE_WARNING);
            cui_row(ui, .gap = 8, .wrap = true) {
                if (cui_button(ui, "Retry Scan", .icon = CUI_ICON_REFRESH_CW,
                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                               .loading = page->status.wua_busy)) {
                    drivers_service_request_wua_scan(page->service);
                }
                if (cui_button(ui, "Install Local Driver…", .icon = CUI_ICON_FOLDER_OPEN,
                               .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM)) {
                    page->active_tab = DRIVERS_TAB_BACKUP;
                }
            }
        }
    }

    if (!page->status.is_admin && page->updates.count > 0) {
        cui_row(ui, .width = CUI_FILL, .pad_x = 12, .pad_y = 8, .gap = 10, .radius = 8,
                .bg = CUI_COLOR_SURFACE_MUTED, .border = 1,
                .border_color = CUI_COLOR_BORDER_SUBTLE, .align = CUI_ALIGN_CENTER, .wrap = true) {
            cui_icon(ui, CUI_ICON_SHIELD, 15, CUI_COLOR_WARNING);
            cui_text(ui, "Administrator rights are required to download and install Windows Update drivers.",
                     .size = 12, .color = CUI_COLOR_TEXT_SECONDARY, .width = CUI_FILL);
            if (cui_button(ui, "Restart as Administrator", .icon = CUI_ICON_SHIELD,
                           .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM)) {
                trigger_relaunch_admin(ui, chrome);
            }
        }
    }

    if (!ensure_bool_array(&page->updates_sel, &page->updates_sel_cap, page->updates.count)) return;
    if (!ensure_view_scratch(page, page->updates.count)) return;

    size_t view_count = 0;
    size_t sel_count = 0;
    for (size_t i = 0; i < page->updates.count; ++i) {
        const driver_update *u = &page->updates.items[i];
        if (page->updates_sel[i]) sel_count++;
        if (!drivers_str_contains_ci(u->title, page->updates_filter) &&
            !drivers_str_contains_ci(u->matched_device_name, page->updates_filter) &&
            !drivers_str_contains_ci(u->driver_model, page->updates_filter) &&
            !drivers_str_contains_ci(u->driver_provider, page->updates_filter) &&
            !drivers_str_contains_ci(u->hardware_id, page->updates_filter) &&
            !drivers_str_contains_ci(drivers_category_label(u->category), page->updates_filter)) {
            continue;
        }
        page->view_indices[view_count++] = (int)i;
    }

    if (view_count > 1) {
        g_drv_sort.updates = &page->updates;
        g_drv_sort.col = page->updates_sort.column;
        g_drv_sort.desc = page->updates_sort.descending;
        qsort(page->view_indices, view_count, sizeof(int), cmp_update_indices);
    }
    for (size_t r = 0; r < view_count; ++r) {
        page->view_sel[r] = page->updates_sel[page->view_indices[r]];
    }

    /* Toolbar */
    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
        cui_box(ui, .width = CUI_FILL, .min_width = narrow ? 160.0f : 220.0f) {
            draw_search_input(page, ui, "drivers-updates-search",
                              page->updates_filter, sizeof page->updates_filter,
                              "Filter available driver updates by device, provider, or Hardware ID…");
        }

        if (sel_count > 0) {
            char label[64];
            snprintf(label, sizeof label, "Update Selected (%zu)###drv-upd-sel", sel_count);
            if (cui_button(ui, label, .icon = CUI_ICON_DOWNLOAD,
                           .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM)) {
                if (!page->status.is_admin) {
                    cui_popover_open(ui, "drv-elevate-sel");
                } else {
                    size_t queued = 0;
                    for (size_t i = 0; i < page->updates.count; ++i) {
                        if (page->updates_sel[i]) {
                            if (enqueue_driver_update(page, ui, chrome, &page->updates.items[i])) queued++;
                            page->updates_sel[i] = false;
                        }
                    }
                    if (queued > 0 && chrome) {
                        snprintf(label, sizeof label, "Queued %zu driver update%s.",
                                 queued, queued == 1 ? "" : "s");
                        app_chrome_notify(chrome, ui, label, CUI_TONE_INFO);
                    }
                }
            }
            if (cui_confirm_popover(ui, "drv-elevate-sel",
                                    .title = "Administrator privileges required",
                                    .description = "Restart WinKit as Administrator to download and install Windows Update drivers?",
                                    .confirm_label = "Restart as Admin")) {
                trigger_relaunch_admin(ui, chrome);
            }
        }

        if (page->updates.count > 0) {
            char label[64];
            snprintf(label, sizeof label, "Update All (%zu)###drv-upd-all", page->updates.count);
            if (cui_button(ui, label, .icon = CUI_ICON_ARROW_UP,
                           .variant = sel_count > 0 ? CUI_BUTTON_SECONDARY : CUI_BUTTON_PRIMARY,
                           .size = CUI_SIZE_SM)) {
                if (!page->status.is_admin) {
                    cui_popover_open(ui, "drv-elevate-all");
                } else {
                    size_t queued = 0;
                    for (size_t i = 0; i < page->updates.count; ++i) {
                        if (enqueue_driver_update(page, ui, chrome, &page->updates.items[i])) queued++;
                        page->updates_sel[i] = false;
                    }
                    if (queued > 0 && chrome) {
                        snprintf(label, sizeof label, "Queued %zu driver update%s.",
                                 queued, queued == 1 ? "" : "s");
                        app_chrome_notify(chrome, ui, label, CUI_TONE_INFO);
                    }
                }
            }
            if (cui_confirm_popover(ui, "drv-elevate-all",
                                    .title = "Administrator privileges required",
                                    .description = "Restart WinKit as Administrator to download and install Windows Update drivers?",
                                    .confirm_label = "Restart as Admin")) {
                trigger_relaunch_admin(ui, chrome);
            }
        }
    }

    if (page->status.wua_busy && !page->status.wua_loaded) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 10,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_spinner(ui, 24);
            cui_secondary(ui, "Checking Windows Update for hardware driver updates…");
            cui_muted(ui, "Matching PC Hardware IDs against Microsoft's signed WHQL driver catalog.");
        }
        return;
    }

    if (view_count == 0) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            if (page->updates.count == 0) {
                if (cui_empty_state(ui,
                                    page->status.wua_loaded
                                        ? "All Windows Update drivers are up to date"
                                        : "No driver updates checked yet",
                                    .icon = page->status.wua_loaded ? CUI_ICON_CIRCLE_CHECK : CUI_ICON_CPU,
                                    .description = page->status.wua_loaded
                                        ? "No pending or optional driver updates were found on Windows Update. Use the GPU or OEM buttons above for bleeding-edge vendor releases."
                                        : "Click Check Updates to query Windows Update for signed driver updates matching this PC.",
                                    .action = "Check for Updates")) {
                    drivers_service_request_wua_scan(page->service);
                }
            } else {
                cui_empty_state(ui, "No matching driver updates",
                                .icon = CUI_ICON_FILTER,
                                .description = "Clear the search box to see all available updates.");
            }
        }
        return;
    }

    static const cui_grid_column cols[] = {
        { "Driver / Device", 270, CUI_TEXT_LEFT, true,  false, 0 },
        { "Category",        115, CUI_TEXT_LEFT, true,  false, 2 },
        { "Installed",       110, CUI_TEXT_LEFT, true,  false, 1 },
        { "Available",       130, CUI_TEXT_LEFT, true,  false, 1 },
        { "Size",             80, CUI_TEXT_END,  true,  false, 3 },
        { "Actions",         160, CUI_TEXT_END,  false, true,  0 },
    };

    int first = 0, last = 0;
    if (cui_data_grid_begin(ui, "drivers-updates-grid", cols, 6, (int)view_count, &first, &last,
                            .height = CUI_FILL, .row_height = 46, .striped = true,
                            .selected = page->view_sel, .sort = &page->updates_sort)) {
        for (int r = first; r < last; ++r) {
            const driver_update *u = &page->updates.items[page->view_indices[r]];
            const driver_job *active_job = find_active_job(page, DRIVER_JOB_INSTALL_UPDATE, u->update_id);

            cui_data_grid_row(ui, r);

            /* Col 0: Driver / Device */
            cui_data_grid_cell(ui);
            cui_icon(ui, drivers_category_icon(u->category), 16, CUI_COLOR_TEXT_SECONDARY);
            cui_column(ui, .width = CUI_FILL, .gap = 1) {
                const char *primary = u->matched_device_name[0] ? u->matched_device_name
                                    : (u->driver_model[0] ? u->driver_model : u->title);
                cui_text(ui, primary, .font = CUI_FONT_MEDIUM, .size = 12, .nowrap = true, .width = CUI_FILL);
                if (u->title[0] && !drivers_str_eq_ci(primary, u->title)) {
                    cui_text(ui, u->title, .size = 11, .color = CUI_COLOR_TEXT_MUTED,
                             .nowrap = true, .width = CUI_FILL);
                }
            }

            /* Col 1: Category */
            cui_data_grid_cell(ui);
            cui_badge(ui, drivers_category_label(u->category), .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);

            /* Col 2: Installed */
            cui_data_grid_cell(ui);
            if (u->installed_version[0]) {
                cui_text(ui, u->installed_version, .tabular = true, .size = 12,
                         .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
            } else if (u->installed_date[0]) {
                cui_text(ui, u->installed_date, .tabular = true, .size = 12,
                         .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
            } else {
                cui_text(ui, "—", .size = 12, .color = CUI_COLOR_TEXT_MUTED);
            }

            /* Col 3: Available */
            cui_data_grid_cell(ui);
            char avail_buf[96];
            if (u->driver_version[0] && u->driver_date[0]) {
                snprintf(avail_buf, sizeof avail_buf, "%s (%s)", u->driver_version, u->driver_date);
            } else if (u->driver_version[0]) {
                snprintf(avail_buf, sizeof avail_buf, "%s", u->driver_version);
            } else if (u->driver_date[0]) {
                snprintf(avail_buf, sizeof avail_buf, "%s", u->driver_date);
            } else {
                snprintf(avail_buf, sizeof avail_buf, "WHQL Update");
            }
            cui_text(ui, avail_buf, .tabular = true, .size = 12,
                     .color = CUI_COLOR_ACCENT, .nowrap = true, .width = CUI_FILL);

            /* Col 4: Size */
            cui_data_grid_cell(ui);
            char sz[32];
            drivers_format_bytes(u->download_bytes, sz, sizeof sz);
            cui_spacer(ui);
            cui_text(ui, sz, .tabular = true, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);

            /* Col 5: Actions */
            cui_data_grid_cell(ui);
            cui_push_id(ui, u->update_id[0] ? u->update_id : u->title);
            cui_spacer(ui);
            if (active_job) {
                if (active_job->status == DRIVER_JOB_RUNNING) cui_spinner(ui, 13);
                cui_badge(ui, active_job->status == DRIVER_JOB_RUNNING ? "Updating…" : "Queued",
                          .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
            } else {
                if (cui_button(ui, "Update", .icon = CUI_ICON_DOWNLOAD,
                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                    if (!page->status.is_admin) {
                        cui_popover_open(ui, "row-elevate");
                    } else {
                        enqueue_driver_update(page, ui, chrome, u);
                    }
                }
                if (cui_confirm_popover(ui, "row-elevate",
                                        .title = "Administrator privileges required",
                                        .description = "Restart WinKit as Administrator to install this driver update?",
                                        .confirm_label = "Restart as Admin")) {
                    trigger_relaunch_admin(ui, chrome);
                }
                if (u->hardware_id[0]) {
                    if (cui_icon_button(ui, CUI_ICON_EXTERNAL_LINK, .size = CUI_SIZE_SM,
                                        .tooltip = "Search in Microsoft Update Catalog")) {
                        open_ms_catalog_for_hwid(u->hardware_id, ui, chrome);
                    }
                }
                if (u->matched_device_idx >= 0 && (size_t)u->matched_device_idx < page->devices.count) {
                    if (cui_icon_button(ui, CUI_ICON_INFO, .size = CUI_SIZE_SM,
                                        .tooltip = "Inspect matched hardware device")) {
                        open_device_inspector(page, &page->devices.items[u->matched_device_idx]);
                    }
                }
            }
            cui_pop_id(ui);
        }
        cui_data_grid_end(ui);
    }

    for (size_t r = 0; r < view_count; ++r) {
        page->updates_sel[page->view_indices[r]] = page->view_sel[r];
    }
}

/* ---------------- Tab 2: Installed Hardware Drivers ---------------- */

static void draw_installed_tab(drivers_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    if (!ensure_view_scratch(page, page->devices.count)) return;

    size_t view_count = 0;
    for (size_t i = 0; i < page->devices.count; ++i) {
        const driver_device *d = &page->devices.items[i];
        if (page->installed_scope == 0 && !d->is_key_hardware) continue;
        if (page->installed_status_filter == 1 && d->status == DRIVER_STATUS_OK) continue;
        if (page->installed_status_filter == 2 && !d->is_third_party) continue;
        if (page->installed_category > 0 && d->category != (driver_category)(page->installed_category - 1)) {
            continue;
        }
        if (!drivers_str_contains_ci(d->name, page->installed_filter) &&
            !drivers_str_contains_ci(d->provider, page->installed_filter) &&
            !drivers_str_contains_ci(d->manufacturer, page->installed_filter) &&
            !drivers_str_contains_ci(d->version, page->installed_filter) &&
            !drivers_str_contains_ci(d->inf_name, page->installed_filter) &&
            !drivers_str_contains_ci(d->hardware_id, page->installed_filter) &&
            !drivers_str_contains_ci(d->device_class, page->installed_filter) &&
            !drivers_str_contains_ci(drivers_category_label(d->category), page->installed_filter)) {
            continue;
        }
        page->view_indices[view_count++] = (int)i;
    }

    if (view_count > 1) {
        g_drv_sort.devices = &page->devices;
        g_drv_sort.col = page->installed_sort.column;
        g_drv_sort.desc = page->installed_sort.descending;
        qsort(page->view_indices, view_count, sizeof(int), cmp_device_indices);
    }

    /* Toolbar */
    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
        cui_box(ui, .width = CUI_FILL, .min_width = narrow ? 160.0f : 200.0f) {
            draw_search_input(page, ui, "drivers-installed-search",
                              page->installed_filter, sizeof page->installed_filter,
                              "Filter devices by name, provider, version, INF, or Hardware ID…");
        }

        static const char *const scope_items[] = { "Hardware", "All" };
        cui_segmented(ui, "drivers-scope", scope_items, 2, &page->installed_scope, .size = CUI_SIZE_SM);

        static const char *const status_items[] = { "All", "Updates / Issues", "Third-Party" };
        cui_segmented(ui, "drivers-status-filter", status_items, 3,
                      &page->installed_status_filter, .size = CUI_SIZE_SM);

        static const char *const cat_items[DRIVER_CAT_COUNT + 1] = {
            "All Categories", "Display", "Network", "Audio", "Bluetooth",
            "Storage", "System & Chipset", "USB & Input", "Printers & Cameras", "Other"
        };
        cui_select(ui, "drivers-cat-select", cat_items, DRIVER_CAT_COUNT + 1,
                   &page->installed_category, .width = CUI_PX(156));
    }

    if (page->status.local_busy && !page->status.local_loaded) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 10,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_spinner(ui, 24);
            cui_secondary(ui, "Detecting Windows PC hardware and installed drivers…");
        }
        return;
    }

    if (view_count == 0) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            if (page->devices.count == 0) {
                if (cui_empty_state(ui, "No hardware drivers scanned",
                                    .icon = CUI_ICON_CPU,
                                    .description = "Scan this PC to enumerate installed hardware devices, driver versions, and Hardware IDs.",
                                    .action = "Scan Hardware")) {
                    drivers_service_request_local_scan(page->service);
                }
            } else {
                cui_empty_state(ui, "No matching hardware drivers",
                                .icon = CUI_ICON_FILTER,
                                .description = "Adjust your search query, category, or Hardware / All filter.");
            }
        }
        return;
    }

    static const cui_grid_column cols[] = {
        { "Device",   250, CUI_TEXT_LEFT, true,  false, 0 },
        { "Category", 115, CUI_TEXT_LEFT, true,  false, 2 },
        { "Provider", 145, CUI_TEXT_LEFT, true,  false, 2 },
        { "Version",  112, CUI_TEXT_LEFT, true,  false, 1 },
        { "Date",      92, CUI_TEXT_LEFT, true,  false, 3 },
        { "Status",    92, CUI_TEXT_LEFT, true,  false, 1 },
        { "Actions",  145, CUI_TEXT_END,  false, true,  0 },
    };

    int first = 0, last = 0;
    if (cui_data_grid_begin(ui, "drivers-installed-grid", cols, 7, (int)view_count, &first, &last,
                            .height = CUI_FILL, .row_height = 42, .striped = true,
                            .sort = &page->installed_sort)) {
        for (int r = first; r < last; ++r) {
            const driver_device *d = &page->devices.items[page->view_indices[r]];
            const driver_update *matched = (d->matched_update_idx >= 0 &&
                                            (size_t)d->matched_update_idx < page->updates.count)
                ? &page->updates.items[d->matched_update_idx] : NULL;

            cui_data_grid_row(ui, r);

            /* Col 0: Device */
            cui_data_grid_cell(ui);
            cui_icon(ui, drivers_category_icon(d->category), 15, CUI_COLOR_TEXT_SECONDARY);
            cui_text(ui, d->name, .nowrap = true, .width = CUI_FILL);
            if (d->is_third_party) {
                cui_badge(ui, d->inf_name, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
            }

            /* Col 1: Category */
            cui_data_grid_cell(ui);
            cui_text(ui, drivers_category_label(d->category), .size = 12,
                     .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true, .width = CUI_FILL);

            /* Col 2: Provider */
            cui_data_grid_cell(ui);
            const char *prov = d->provider[0] ? d->provider
                             : (d->manufacturer[0] ? d->manufacturer : "—");
            cui_text(ui, prov, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY,
                     .nowrap = true, .width = CUI_FILL);

            /* Col 3: Version */
            cui_data_grid_cell(ui);
            cui_text(ui, d->version[0] ? d->version : "—", .font = CUI_FONT_MONO, .size = 11,
                     .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true, .width = CUI_FILL);

            /* Col 4: Date */
            cui_data_grid_cell(ui);
            cui_text(ui, d->date[0] ? d->date : "—", .tabular = true, .size = 12,
                     .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);

            /* Col 5: Status */
            cui_data_grid_cell(ui);
            cui_badge(ui, status_badge_label(d->status),
                      .tone = status_badge_tone(d->status),
                      .dot = (d->status == DRIVER_STATUS_OK),
                      .size = CUI_SIZE_SM);

            /* Col 6: Actions */
            cui_data_grid_cell(ui);
            cui_push_id(ui, d->instance_id[0] ? d->instance_id : d->name);
            cui_spacer(ui);
            if (matched) {
                const driver_job *aj = find_active_job(page, DRIVER_JOB_INSTALL_UPDATE, matched->update_id);
                if (aj) {
                    if (aj->status == DRIVER_JOB_RUNNING) cui_spinner(ui, 12);
                    cui_badge(ui, "Updating", .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
                } else if (cui_icon_button(ui, CUI_ICON_ARROW_UP, .size = CUI_SIZE_SM,
                                           .tooltip = "Install Windows Update driver")) {
                    if (!page->status.is_admin) {
                        cui_popover_open(ui, "inst-elevate");
                    } else {
                        enqueue_driver_update(page, ui, chrome, matched);
                    }
                }
                if (cui_confirm_popover(ui, "inst-elevate",
                                        .title = "Administrator privileges required",
                                        .description = "Restart WinKit as Administrator to install this driver update?",
                                        .confirm_label = "Restart as Admin")) {
                    trigger_relaunch_admin(ui, chrome);
                }
            }
            if (cui_icon_button(ui, CUI_ICON_INFO, .size = CUI_SIZE_SM,
                                .tooltip = "Inspect device & Hardware IDs")) {
                open_device_inspector(page, d);
            }
            if (d->is_third_party) {
                if (cui_icon_button(ui, CUI_ICON_ARCHIVE, .size = CUI_SIZE_SM,
                                    .tooltip = "Export / backup this driver package")) {
                    trigger_backup_one_dialog(page, ui, chrome, d->inf_name, d->name);
                }
            }
            if (d->hardware_id[0]) {
                if (cui_icon_button(ui, CUI_ICON_EXTERNAL_LINK, .size = CUI_SIZE_SM,
                                    .tooltip = "Search Hardware ID in Microsoft Update Catalog")) {
                    open_ms_catalog_for_hwid(d->hardware_id, ui, chrome);
                }
            }
            cui_pop_id(ui);
        }
        cui_data_grid_end(ui);
    }
}

/* ---------------- Tab 3: Backup, Restore & Driver Store ---------------- */

static void draw_backup_tab(drivers_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    /* Top 2 action cards */
    cui_box(ui, .dir = CUI_GRID, .columns = narrow ? 1 : 2,
            .min_column_width = narrow ? 200.0f : 280.0f, .gap = 10) {
        cui_card(ui, .pad = 14, .gap = 8) {
            cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                cui_icon(ui, CUI_ICON_ARCHIVE, 16, CUI_COLOR_ACCENT);
                cui_text(ui, "Backup Third-Party Drivers", .font = CUI_FONT_MEDIUM, .size = 14);
                cui_spacer(ui);
                char cnt[32];
                snprintf(cnt, sizeof cnt, "%zu packages", page->store.count);
                cui_badge(ui, cnt, .size = CUI_SIZE_SM);
            }
            cui_text(ui, "Export all installed third-party drivers (oem*.inf) from the Windows Driver Store to a folder before updating or reinstalling Windows.",
                     .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
            cui_row(ui, .gap = 8, .align = CUI_ALIGN_CENTER) {
                if (cui_button(ui, "Export All Drivers…", .icon = CUI_ICON_DOWNLOAD,
                               .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM)) {
                    trigger_backup_all_dialog(page, ui, chrome);
                }
            }
        }

        cui_card(ui, .pad = 14, .gap = 8) {
            cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                cui_icon(ui, CUI_ICON_FOLDER_OPEN, 16, CUI_COLOR_ACCENT);
                cui_text(ui, "Restore or Install Local Drivers", .font = CUI_FONT_MEDIUM, .size = 14);
                cui_spacer(ui);
                if (!page->status.is_admin) {
                    cui_badge(ui, "Admin required", .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
                }
            }
            cui_text(ui, "Install drivers from a backup folder or extracted .INF / Microsoft Update Catalog archive using pnputil.",
                     .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
            cui_row(ui, .gap = 8, .align = CUI_ALIGN_CENTER) {
                if (cui_button(ui, "Install from Folder…", .icon = CUI_ICON_UPLOAD,
                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                    if (!page->status.is_admin) {
                        cui_popover_open(ui, "restore-elevate");
                    } else {
                        trigger_restore_folder_dialog(page, ui, chrome);
                    }
                }
                if (cui_confirm_popover(ui, "restore-elevate",
                                        .title = "Administrator privileges required",
                                        .description = "Restart WinKit as Administrator to install drivers from a local folder?",
                                        .confirm_label = "Restart as Admin")) {
                    trigger_relaunch_admin(ui, chrome);
                }
            }
        }
    }

    if (!ensure_view_scratch(page, page->store.count)) return;

    size_t view_count = 0;
    for (size_t i = 0; i < page->store.count; ++i) {
        const driver_store_entry *e = &page->store.items[i];
        if (page->store_usage_filter == 1 && !e->in_use) continue;
        if (page->store_usage_filter == 2 && e->in_use) continue;
        if (!drivers_str_contains_ci(e->published_name, page->store_filter) &&
            !drivers_str_contains_ci(e->original_name, page->store_filter) &&
            !drivers_str_contains_ci(e->provider, page->store_filter) &&
            !drivers_str_contains_ci(e->class_name, page->store_filter) &&
            !drivers_str_contains_ci(e->version, page->store_filter)) {
            continue;
        }
        page->view_indices[view_count++] = (int)i;
    }

    if (view_count > 1) {
        g_drv_sort.store = &page->store;
        g_drv_sort.col = page->store_sort.column;
        g_drv_sort.desc = page->store_sort.descending;
        qsort(page->view_indices, view_count, sizeof(int), cmp_store_indices);
    }

    /* Driver Store Toolbar */
    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
        cui_box(ui, .width = CUI_FILL, .min_width = narrow ? 160.0f : 200.0f) {
            draw_search_input(page, ui, "drivers-store-search",
                              page->store_filter, sizeof page->store_filter,
                              "Filter Driver Store packages by oem*.inf, original INF, provider, or class…");
        }
        static const char *const usage_items[] = { "All", "In Use", "Unused" };
        cui_segmented(ui, "drivers-store-usage", usage_items, 3,
                      &page->store_usage_filter, .size = CUI_SIZE_SM);
    }

    if (view_count == 0) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_empty_state(ui,
                            page->store.count == 0 ? "No third-party Driver Store packages loaded"
                                                   : "No matching Driver Store packages",
                            .icon = CUI_ICON_ARCHIVE,
                            .description = page->store.count == 0
                                ? "Refresh to enumerate oem*.inf packages registered in the Windows Driver Store."
                                : "Adjust your filter or In Use / Unused selection.");
        }
        return;
    }

    static const cui_grid_column cols[] = {
        { "Published", 100, CUI_TEXT_LEFT, true,  false, 0 },
        { "Original",  180, CUI_TEXT_LEFT, true,  false, 1 },
        { "Provider",  155, CUI_TEXT_LEFT, true,  false, 2 },
        { "Class",     130, CUI_TEXT_LEFT, true,  false, 2 },
        { "Version",   145, CUI_TEXT_LEFT, true,  false, 1 },
        { "State",      88, CUI_TEXT_LEFT, true,  false, 1 },
        { "Actions",   104, CUI_TEXT_END,  false, true,  0 },
    };

    int first = 0, last = 0;
    if (cui_data_grid_begin(ui, "drivers-store-grid", cols, 7, (int)view_count, &first, &last,
                            .height = CUI_FILL, .row_height = 40, .striped = true,
                            .sort = &page->store_sort)) {
        for (int r = first; r < last; ++r) {
            const driver_store_entry *e = &page->store.items[page->view_indices[r]];
            const driver_job *del_job = find_active_job(page, DRIVER_JOB_DELETE_STORE_PKG, e->published_name);

            cui_data_grid_row(ui, r);

            /* Col 0: Published */
            cui_data_grid_cell(ui);
            cui_text(ui, e->published_name, .font = CUI_FONT_MONO, .size = 12, .nowrap = true);

            /* Col 1: Original */
            cui_data_grid_cell(ui);
            cui_text(ui, e->original_name[0] ? e->original_name : "—", .font = CUI_FONT_MONO, .size = 11,
                     .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true, .width = CUI_FILL);

            /* Col 2: Provider */
            cui_data_grid_cell(ui);
            cui_text(ui, e->provider[0] ? e->provider : "—", .size = 12,
                     .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true, .width = CUI_FILL);

            /* Col 3: Class */
            cui_data_grid_cell(ui);
            cui_text(ui, e->class_name[0] ? e->class_name : "—", .size = 12,
                     .color = CUI_COLOR_TEXT_MUTED, .nowrap = true, .width = CUI_FILL);

            /* Col 4: Version / Date */
            cui_data_grid_cell(ui);
            char vd[96];
            if (e->version[0] && e->date[0]) {
                snprintf(vd, sizeof vd, "%s · %s", e->version, e->date);
            } else if (e->version[0]) {
                snprintf(vd, sizeof vd, "%s", e->version);
            } else {
                snprintf(vd, sizeof vd, "%s", e->date[0] ? e->date : "—");
            }
            cui_text(ui, vd, .tabular = true, .size = 11,
                     .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true, .width = CUI_FILL);

            /* Col 5: State */
            cui_data_grid_cell(ui);
            cui_badge(ui, e->in_use ? "In Use" : "Unused",
                      .tone = e->in_use ? CUI_TONE_SUCCESS : CUI_TONE_NEUTRAL,
                      .dot = e->in_use, .size = CUI_SIZE_SM);

            /* Col 6: Actions */
            cui_data_grid_cell(ui);
            cui_push_id(ui, e->published_name);
            cui_spacer(ui);
            if (del_job) {
                if (del_job->status == DRIVER_JOB_RUNNING) cui_spinner(ui, 12);
                cui_badge(ui, "Removing", .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
            } else {
                if (cui_icon_button(ui, CUI_ICON_ARCHIVE, .size = CUI_SIZE_SM,
                                    .tooltip = "Export this package")) {
                    trigger_backup_one_dialog(page, ui, chrome, e->published_name,
                                              e->original_name[0] ? e->original_name : e->published_name);
                }
                if (cui_icon_button(ui, CUI_ICON_TRASH_2, .size = CUI_SIZE_SM,
                                    .tooltip = e->in_use
                                        ? "Package is currently in use by a hardware device"
                                        : "Remove unused package from Driver Store",
                                    .disabled = e->in_use)) {
                    if (!page->status.is_admin) {
                        cui_popover_open(ui, "store-elevate");
                    } else {
                        cui_popover_open(ui, "store-delete");
                    }
                }
                char ctitle[160];
                snprintf(ctitle, sizeof ctitle, "Remove %s?", e->published_name);
                if (cui_confirm_popover(ui, "store-delete",
                                        .title = ctitle,
                                        .description = "Deletes this unused driver package from the Windows Driver Store.",
                                        .confirm_label = "Remove",
                                        .danger = true)) {
                    if (drivers_service_enqueue_delete_store_pkg(page->service, e->published_name,
                                                                 e->original_name, NULL) &&
                        page->auto_open_log) {
                        page->drawer_open = true;
                    }
                }
                if (cui_confirm_popover(ui, "store-elevate",
                                        .title = "Administrator privileges required",
                                        .description = "Restart WinKit as Administrator to remove Driver Store packages?",
                                        .confirm_label = "Restart as Admin")) {
                    trigger_relaunch_admin(ui, chrome);
                }
            }
            cui_pop_id(ui);
        }
        cui_data_grid_end(ui);
    }
}

/* ---------------- Device Inspector Sheet ---------------- */

static void draw_kv_row(cui_ctx *ui, const char *label, const char *value, bool mono) {
    cui_row(ui, .width = CUI_FILL, .gap = 10, .align = CUI_ALIGN_CENTER) {
        cui_box(ui, .width = CUI_PX(104)) {
            cui_text(ui, label, .size = 12, .color = CUI_COLOR_TEXT_MUTED);
        }
        cui_text(ui, (value && value[0]) ? value : "—",
                 .font = mono ? CUI_FONT_MONO : CUI_FONT_BODY,
                 .size = mono ? 11.0f : 12.0f,
                 .width = CUI_FILL);
    }
}

static void draw_device_inspector_sheet(drivers_page_state *page, cui_ctx *ui,
                                        app_chrome *chrome, bool narrow) {
    if (!page->inspector_open) return;

    const driver_device *dev = find_device_by_instance(page, page->inspector_instance_id);
    const char *title = dev ? dev->name : "Device Details";
    float sheet_w = narrow ? 320.0f : 440.0f;

    cui_sheet(ui, title, &page->inspector_open, .side = CUI_SIDE_RIGHT, .size = sheet_w) {
        cui_id_scope(ui, "driver-inspector") {
            if (!dev) {
                cui_empty_state(ui, "Device no longer present",
                                .icon = CUI_ICON_CPU,
                                .description = "Refresh hardware inventory to inspect current devices.");
            } else {
                const driver_update *matched = (dev->matched_update_idx >= 0 &&
                                                (size_t)dev->matched_update_idx < page->updates.count)
                    ? &page->updates.items[dev->matched_update_idx] : NULL;

                cui_scroll(ui, .id = "driver-inspector-scroll", .width = CUI_FILL, .height = CUI_FILL,
                           .gap = 12) {
                    /* Status row */
                    cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
                        cui_badge(ui, status_badge_label(dev->status),
                                  .tone = status_badge_tone(dev->status),
                                  .dot = (dev->status == DRIVER_STATUS_OK));
                        cui_badge(ui, drivers_category_label(dev->category),
                                  .icon = drivers_category_icon(dev->category),
                                  .tone = CUI_TONE_NEUTRAL);
                        cui_badge(ui, dev->is_third_party ? "Third-Party" : "Windows Inbox",
                                  .tone = dev->is_third_party ? CUI_TONE_INFO : CUI_TONE_NEUTRAL);
                    }

                    if (dev->problem_code != 0) {
                        cui_alert(ui, dev->problem_desc, .tone = CUI_TONE_DANGER);
                    }

                    /* Pending WUA Update card */
                    if (matched) {
                        cui_card(ui, .pad = 12, .gap = 8, .border_color = CUI_COLOR_ACCENT) {
                            cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                                cui_icon(ui, CUI_ICON_ARROW_UP, 15, CUI_COLOR_ACCENT);
                                cui_text(ui, "Windows Update Driver Available",
                                         .font = CUI_FONT_MEDIUM, .size = 13);
                            }
                            cui_text(ui, matched->title, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
                            char meta[128];
                            char sz[32];
                            drivers_format_bytes(matched->download_bytes, sz, sizeof sz);
                            snprintf(meta, sizeof meta, "Date: %s  ·  Size: %s",
                                     matched->driver_date[0] ? matched->driver_date : "—", sz);
                            cui_muted(ui, meta);
                            if (cui_button(ui, "Download & Install Update", .icon = CUI_ICON_DOWNLOAD,
                                           .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM)) {
                                if (!page->status.is_admin) {
                                    cui_popover_open(ui, "insp-elevate");
                                } else {
                                    enqueue_driver_update(page, ui, chrome, matched);
                                }
                            }
                            if (cui_confirm_popover(ui, "insp-elevate",
                                                    .title = "Administrator privileges required",
                                                    .description = "Restart WinKit as Administrator to install this update?",
                                                    .confirm_label = "Restart as Admin")) {
                                trigger_relaunch_admin(ui, chrome);
                            }
                        }
                    }

                    /* Driver Metadata */
                    cui_card(ui, .pad = 12, .gap = 6) {
                        cui_label(ui, "Installed Driver");
                        draw_kv_row(ui, "Provider", dev->provider, false);
                        draw_kv_row(ui, "Manufacturer", dev->manufacturer, false);
                        draw_kv_row(ui, "Device Class", dev->device_class, false);
                        draw_kv_row(ui, "Version", dev->version, true);
                        draw_kv_row(ui, "Driver Date", dev->date, true);
                        draw_kv_row(ui, "INF Package", dev->inf_name, true);
                    }

                    /* Hardware IDs & Device Instance */
                    cui_card(ui, .pad = 12, .gap = 6) {
                        cui_row(ui, .width = CUI_FILL, .align = CUI_ALIGN_CENTER) {
                            cui_label(ui, "Hardware IDs");
                            cui_spacer(ui);
                            if (dev->hardware_id[0]) {
                                cui_copy_button(ui, "copy-hwid", dev->hardware_id);
                            }
                        }
                        if (dev->hardware_ids_all[0]) {
                            cui_text(ui, dev->hardware_ids_all, .font = CUI_FONT_MONO,
                                     .size = 11, .color = CUI_COLOR_TEXT_SECONDARY);
                        } else {
                            cui_muted(ui, "No Hardware IDs reported.");
                        }
                        cui_separator(ui);
                        cui_row(ui, .width = CUI_FILL, .align = CUI_ALIGN_CENTER) {
                            cui_text(ui, "Instance ID", .size = 11, .color = CUI_COLOR_TEXT_MUTED);
                            cui_spacer(ui);
                            if (dev->instance_id[0]) {
                                cui_copy_button(ui, "copy-inst", dev->instance_id);
                            }
                        }
                        cui_text(ui, dev->instance_id, .font = CUI_FONT_MONO,
                                 .size = 11, .color = CUI_COLOR_TEXT_MUTED);
                    }

                    /* Quick Actions */
                    cui_column(ui, .width = CUI_FILL, .gap = 8) {
                        cui_label(ui, "Actions & Download Sources");
                        cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true) {
                            if (dev->is_third_party) {
                                if (cui_button(ui, "Backup Driver…", .icon = CUI_ICON_ARCHIVE,
                                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                                    trigger_backup_one_dialog(page, ui, chrome, dev->inf_name, dev->name);
                                }
                            }
                            if (dev->hardware_id[0]) {
                                if (cui_button(ui, "Search MS Catalog", .icon = CUI_ICON_EXTERNAL_LINK,
                                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                                    open_ms_catalog_for_hwid(dev->hardware_id, ui, chrome);
                                }
                            }
                            char vendor_name[64] = { 0 };
                            char vendor_url[DRIVER_URL_MAX] = { 0 };
                            if (drivers_vendor_support_url(dev->hardware_id, dev->manufacturer,
                                                           dev->provider, vendor_name, sizeof vendor_name,
                                                           vendor_url, sizeof vendor_url)) {
                                char vbtn[96];
                                snprintf(vbtn, sizeof vbtn, "%s Downloads##insp-vendor", vendor_name);
                                if (cui_button(ui, vbtn, .icon = CUI_ICON_GLOBE,
                                               .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM)) {
                                    cui_app_open_url(vendor_url);
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}

/* ---------------- Collapsible Activity Queue & Output Drawer ---------------- */

static void draw_queue_list(drivers_page_state *page, cui_ctx *ui) {
    if (page->job_count == 0) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .pad = 12,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_muted(ui, "No driver tasks in queue.");
        }
        return;
    }

    cui_scroll(ui, .id = "drivers-queue-scroll", .width = CUI_FILL, .height = CUI_FILL,
               .pad = 8, .gap = 6) {
        for (size_t i = 0; i < page->job_count; ++i) {
            const driver_job *j = &page->jobs[i];
            cui_push_id_int(ui, (int)j->job_id);
            cui_row(ui, .width = CUI_FILL, .gap = 8, .pad_x = 8, .pad_y = 6,
                    .radius = 8, .bg = CUI_COLOR_SURFACE, .border = 1,
                    .border_color = CUI_COLOR_BORDER_SUBTLE, .align = CUI_ALIGN_CENTER) {
                if (j->status == DRIVER_JOB_RUNNING) {
                    cui_spinner(ui, 14);
                } else if (j->status == DRIVER_JOB_SUCCEEDED) {
                    cui_icon(ui, CUI_ICON_CIRCLE_CHECK, 15, CUI_COLOR_SUCCESS);
                } else if (j->status == DRIVER_JOB_FAILED) {
                    cui_icon(ui, CUI_ICON_CIRCLE_X, 15, CUI_COLOR_DANGER);
                } else if (j->status == DRIVER_JOB_CANCELLED) {
                    cui_icon(ui, CUI_ICON_CIRCLE_ALERT, 15, CUI_COLOR_WARNING);
                } else {
                    cui_icon(ui, CUI_ICON_CLOCK, 15, CUI_COLOR_TEXT_MUTED);
                }

                cui_column(ui, .width = CUI_FILL, .gap = 1) {
                    char line1[256];
                    snprintf(line1, sizeof line1, "%s · %s", job_kind_verb(j->kind), j->name);
                    cui_text(ui, line1, .font = CUI_FONT_MEDIUM, .size = 12, .nowrap = true);
                    if (j->error[0]) {
                        cui_text(ui, j->error, .size = 11,
                                 .color = j->status == DRIVER_JOB_FAILED
                                     ? CUI_COLOR_DANGER : CUI_COLOR_TEXT_MUTED,
                                 .nowrap = true);
                    } else if (j->target_id[0]) {
                        cui_text(ui, j->target_id, .font = CUI_FONT_MONO, .size = 11,
                                 .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
                    }
                }

                if (j->status == DRIVER_JOB_QUEUED) {
                    if (cui_icon_button(ui, CUI_ICON_X, .size = CUI_SIZE_SM,
                                        .tooltip = "Remove from queue")) {
                        drivers_service_remove_job(page->service, j->job_id);
                    }
                } else if (j->status == DRIVER_JOB_FAILED || j->status == DRIVER_JOB_CANCELLED) {
                    if (cui_icon_button(ui, CUI_ICON_ROTATE_CCW, .size = CUI_SIZE_SM,
                                        .tooltip = "Retry task")) {
                        drivers_service_retry_job(page->service, j->job_id);
                    }
                }
            }
            cui_pop_id(ui);
        }
    }
}

static void draw_output_drawer(drivers_page_state *page, cui_ctx *ui) {
    bool show_bar = page->drawer_open || page->job_count > 0 || page->status.queue_running;
    if (!show_bar) return;

    const driver_job *running = find_running_job(page);
    size_t finished_count = 0;
    for (size_t i = 0; i < page->job_count; ++i) {
        if (page->jobs[i].status != DRIVER_JOB_QUEUED &&
            page->jobs[i].status != DRIVER_JOB_RUNNING) {
            finished_count++;
        }
    }

    cui_vec2 vp = cui_viewport_size(ui);
    bool split_drawer = vp.x >= 880.0f;

    cui_separator(ui);
    cui_column(ui, .width = CUI_FILL, .bg = CUI_COLOR_SURFACE_MUTED) {
        cui_row(ui, .width = CUI_FILL, .pad_x = 12, .pad_y = 6,
                .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
            if (cui_icon_button(ui, page->drawer_open ? CUI_ICON_CHEVRON_DOWN : CUI_ICON_CHEVRON_UP,
                                .size = CUI_SIZE_SM,
                                .tooltip = page->drawer_open ? "Collapse output log" : "Expand output log")) {
                page->drawer_open = !page->drawer_open;
            }

            if (running) {
                cui_spinner(ui, 14);
                char summary[256];
                size_t done_now = finished_count + 1;
                if (page->job_count > 1) {
                    snprintf(summary, sizeof summary, "%s (%zu of %zu)…",
                             running->name, done_now, page->job_count);
                } else {
                    snprintf(summary, sizeof summary, "%s…", running->name);
                }
                cui_text(ui, summary, .font = CUI_FONT_MEDIUM, .size = 12, .nowrap = true);
                if (vp.x >= 600.0f) {
                    if (page->job_count > 1) {
                        float frac = (float)finished_count / (float)page->job_count;
                        cui_progress(ui, frac, .width = CUI_PX(96), .height = 5);
                    } else {
                        cui_progress(ui, 0.0f, .indeterminate = true, .width = CUI_PX(84), .height = 5);
                    }
                }
            } else {
                cui_icon(ui, CUI_ICON_TERMINAL, 14, CUI_COLOR_TEXT_SECONDARY);
                char summary[128];
                if (page->job_count == 0) {
                    snprintf(summary, sizeof summary, "Driver output log");
                } else if (page->status.failed_count > 0) {
                    snprintf(summary, sizeof summary, "Queue idle · %zu done, %zu failed",
                             page->status.succeeded_count, page->status.failed_count);
                } else {
                    snprintf(summary, sizeof summary, "Queue idle · %zu completed",
                             page->status.succeeded_count);
                }
                cui_text(ui, summary, .font = CUI_FONT_MEDIUM, .size = 12, .nowrap = true);
            }

            cui_spacer(ui);

            if (page->drawer_open && !split_drawer) {
                char q_label[32];
                snprintf(q_label, sizeof q_label, "Queue (%zu)", page->job_count);
                const char *panes[2] = { "Output", q_label };
                cui_segmented(ui, "drivers-drawer-pane", panes, 2, &page->drawer_narrow_tab,
                              .size = CUI_SIZE_SM);
            }

            if (running) {
                if (cui_button(ui, "Cancel", .variant = CUI_BUTTON_DANGER, .size = CUI_SIZE_SM,
                               .icon = CUI_ICON_X)) {
                    drivers_service_cancel_current(page->service);
                }
                if (page->status.queued_count > 0) {
                    if (cui_button(ui, "Cancel All", .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM)) {
                        drivers_service_cancel_all(page->service);
                    }
                }
            } else if (finished_count > 0) {
                if (cui_button(ui, "Clear Done", .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM)) {
                    drivers_service_clear_finished(page->service);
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

        if (page->drawer_open) {
            cui_separator(ui);
            float body_h = fmaxf(150.0f, fminf(vp.y * 0.30f, 250.0f));
            if (split_drawer) {
                cui_row(ui, .width = CUI_FILL, .height = CUI_PX(body_h),
                        .align = CUI_ALIGN_STRETCH) {
                    cui_box(ui, .width = CUI_PX(270), .height = CUI_FILL) {
                        draw_queue_list(page, ui);
                    }
                    cui_separator(ui);
                    cui_box(ui, .width = CUI_FILL, .height = CUI_FILL, .pad = 6) {
                        if (page->term_text && page->term_lines) {
                            cui_terminal_result tr = cui_terminal(ui, "drivers-terminal",
                                                                  &page->term, .height = -1,
                                                                  .size = 12, .no_input = true);
                            if (tr.link) cui_app_open_url(tr.link);
                        }
                    }
                }
            } else {
                cui_box(ui, .width = CUI_FILL, .height = CUI_PX(body_h)) {
                    if (page->drawer_narrow_tab == 1) {
                        draw_queue_list(page, ui);
                    } else if (page->term_text && page->term_lines) {
                        cui_box(ui, .width = CUI_FILL, .height = CUI_FILL, .pad = 6) {
                            cui_terminal_result tr = cui_terminal(ui, "drivers-terminal",
                                                                  &page->term, .height = -1,
                                                                  .size = 12, .no_input = true);
                            if (tr.link) cui_app_open_url(tr.link);
                        }
                    }
                }
            }
        }
    }
}

/* ---------------- Main Drivers Page Entry Point ---------------- */

void drivers_page_draw(drivers_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    if (!page || !ui) return;
    sync_service_state(page, ui, chrome, true);

    float pad_x = narrow ? 14.0f : 22.0f;

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL) {
        /* Top tab bar + Scan + Options + Log controls */
        cui_row(ui, .width = CUI_FILL, .pad_x = pad_x, .pad_y = 8,
                .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
            char upd_tab[32];
            char inst_tab[32];
            char store_tab[32];

            size_t actionable = page->updates.count + page->status.missing_count + page->status.error_count;
            if (page->status.wua_loaded || actionable > 0) {
                snprintf(upd_tab, sizeof upd_tab, "Updates (%zu)", actionable);
            } else {
                snprintf(upd_tab, sizeof upd_tab, "Updates");
            }
            if (page->status.local_loaded) {
                snprintf(inst_tab, sizeof inst_tab, "Installed (%zu)", page->status.key_device_count);
                snprintf(store_tab, sizeof store_tab, "Backup & Store (%zu)", page->store.count);
            } else {
                snprintf(inst_tab, sizeof inst_tab, "Installed");
                snprintf(store_tab, sizeof store_tab, "Backup & Store");
            }

            const char *tab_labels[DRIVERS_TAB_COUNT] = { upd_tab, inst_tab, store_tab };
            static const char *const tab_icons[DRIVERS_TAB_COUNT] = {
                CUI_ICON_ARROW_UP, CUI_ICON_CPU, CUI_ICON_ARCHIVE
            };

            cui_box(ui, .width = CUI_FILL, .min_width = 240.0f) {
                cui_tabs(ui, "drivers-tabs", tab_labels, DRIVERS_TAB_COUNT, &page->active_tab,
                         .variant = CUI_TABS_PILL, .icons = tab_icons);
            }

            cui_row(ui, .gap = 6, .align = CUI_ALIGN_CENTER) {
                bool scanning = page->status.local_busy || page->status.wua_busy;
                if (narrow) {
                    if (cui_icon_button(ui, CUI_ICON_REFRESH_CW, .size = CUI_SIZE_SM,
                                        .loading = scanning,
                                        .tooltip = "Scan hardware and check Windows Update for drivers")) {
                        drivers_service_request_local_scan(page->service);
                        drivers_service_request_wua_scan(page->service);
                    }
                } else {
                    if (cui_button(ui, "Check Updates", .icon = CUI_ICON_REFRESH_CW,
                                   .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                                   .loading = scanning,
                                   .tooltip = "Refresh hardware inventory and check Windows Update")) {
                        drivers_service_request_local_scan(page->service);
                        drivers_service_request_wua_scan(page->service);
                    }
                }

                if (cui_icon_button(ui, CUI_ICON_SLIDERS_HORIZONTAL, .size = CUI_SIZE_SM,
                                    .tooltip = "Driver options and permissions")) {
                    cui_popover_toggle(ui, "drivers-options-popover");
                }
                cui_popover(ui, "drivers-options-popover", .placement = CUI_PLACE_BOTTOM_END,
                            .width = 300, .pad = 14, .gap = 10) {
                    cui_label(ui, "Driver options");
                    cui_switch(ui, "Auto-open output log", &page->auto_open_log,
                               .description = "Show the live drawer when driver tasks start");
                    cui_switch(ui, "Create Restore Point first", &page->create_restore_point,
                               .description = "Create a Windows System Restore Point before installing updates");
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

                char log_btn_label[32];
                if (page->status.queue_running) {
                    snprintf(log_btn_label, sizeof log_btn_label, "Log (%zu)###drv-log-btn",
                             page->job_count);
                } else {
                    snprintf(log_btn_label, sizeof log_btn_label, "Log###drv-log-btn");
                }
                if (narrow) {
                    if (cui_icon_button(ui, CUI_ICON_TERMINAL, .size = CUI_SIZE_SM,
                                        .selected = page->drawer_open,
                                        .tooltip = "Toggle driver output log")) {
                        page->drawer_open = !page->drawer_open;
                    }
                } else {
                    if (cui_button(ui, log_btn_label, .icon = CUI_ICON_TERMINAL,
                                   .variant = page->drawer_open ? CUI_BUTTON_SECONDARY : CUI_BUTTON_GHOST,
                                   .size = CUI_SIZE_SM, .selected = page->drawer_open,
                                   .tooltip = "Toggle task queue and live output log")) {
                        page->drawer_open = !page->drawer_open;
                    }
                }
            }
        }
        cui_separator(ui);

        /* Main tab content area */
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .pad_x = pad_x, .pad_top = 12, .pad_bottom = 12, .gap = 10) {
            if (page->status.reboot_required && !page->reboot_banner_dismissed) {
                if (!cui_alert(ui, "Restart recommended",
                               .description = "One or more installed drivers require a Windows restart to take full effect.",
                               .tone = CUI_TONE_WARNING, .dismissible = true)) {
                    page->reboot_banner_dismissed = true;
                }
            }

            if (page->status.local_error[0]) {
                cui_alert(ui, "Hardware scan error",
                          .description = page->status.local_error,
                          .tone = CUI_TONE_DANGER);
            }

            switch (page->active_tab) {
            case DRIVERS_TAB_UPDATES:
                draw_updates_tab(page, ui, chrome, narrow);
                break;
            case DRIVERS_TAB_INSTALLED:
                draw_installed_tab(page, ui, chrome, narrow);
                break;
            case DRIVERS_TAB_BACKUP:
                draw_backup_tab(page, ui, chrome, narrow);
                break;
            default:
                page->active_tab = DRIVERS_TAB_UPDATES;
                draw_updates_tab(page, ui, chrome, narrow);
                break;
            }
        }

        draw_output_drawer(page, ui);
    }

    draw_device_inspector_sheet(page, ui, chrome, narrow);
}

/* ---------------- Command Palette Integration ---------------- */

static void cmd_scan_drivers(cui_ctx *ui, void *user) {
    (void)ui;
    drivers_page_state *page = user;
    if (page && page->service) {
        drivers_service_request_local_scan(page->service);
        drivers_service_request_wua_scan(page->service);
    }
}

static void cmd_backup_drivers(cui_ctx *ui, void *user) {
    drivers_page_state *page = user;
    if (page && page->service) {
        trigger_backup_all_dialog(page, ui, NULL);
    }
}

static void cmd_toggle_driver_log(cui_ctx *ui, void *user) {
    (void)ui;
    drivers_page_state *page = user;
    if (page) page->drawer_open = !page->drawer_open;
}

void drivers_page_provide_palette_commands(drivers_page_state *page, app_palette_builder *builder) {
    if (!page || !builder) return;
    app_palette_add(builder, &(app_palette_command){
        .title = "Drivers: Scan Hardware & Check Updates",
        .icon = CUI_ICON_REFRESH_CW,
        .group = "Drivers",
        .on_trigger = cmd_scan_drivers,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Drivers: Backup All Third-Party Drivers…",
        .icon = CUI_ICON_ARCHIVE,
        .group = "Drivers",
        .on_trigger = cmd_backup_drivers,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Drivers: Toggle Output Log",
        .icon = CUI_ICON_TERMINAL,
        .group = "Drivers",
        .on_trigger = cmd_toggle_driver_log,
        .user = page,
    });
}
