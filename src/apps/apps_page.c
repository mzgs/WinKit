#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0600
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif
#include <windows.h>
#include <cui/cui_app.h>
#include "apps_page.h"
#include "apps_popular.h"
#include "winkit_common.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define APPS_TERM_TEXT_CAP  (256 * 1024)
#define APPS_TERM_LINE_CAP  4096
#define APPS_STORE_URL      "https://apps.microsoft.com/detail/9NBLGGH4NNS1"

static bool str_contains_ci(const char *text, const char *query) {
    return winkit_str_contains_ci(text, query);
}

static int str_cmp_ci(const char *a, const char *b) {
    return winkit_str_cmp_ci(a, b);
}

static bool ensure_bool_array(bool **arr, size_t *cap, size_t needed) {
    if (needed <= *cap) return true;
    size_t next = *cap ? *cap * 2 : 64;
    while (next < needed) next *= 2;
    bool *grown = realloc(*arr, next * sizeof(bool));
    if (!grown) return false;
    memset(grown + *cap, 0, (next - *cap) * sizeof(bool));
    *arr = grown;
    *cap = next;
    return true;
}

static bool ensure_int_array(int **arr, size_t *cap, size_t needed) {
    if (needed <= *cap) return true;
    size_t next = *cap ? *cap * 2 : 64;
    while (next < needed) next *= 2;
    int *grown = realloc(*arr, next * sizeof(int));
    if (!grown) return false;
    *arr = grown;
    *cap = next;
    return true;
}

static bool ensure_view_sel(apps_page_state *page, size_t needed) {
    return ensure_bool_array(&page->view_sel, &page->view_sel_cap, needed);
}

static void win32_hwnd_wakeup(void *user) {
    HWND hwnd = (HWND)user;
    if (hwnd) {
        PostMessageW(hwnd, WM_NULL, 0, 0);
    }
}

static void bind_window_wakeup_if_ready(apps_page_state *page) {
    if (!page || page->wakeup_bound || page->screenshot_mode) return;
    void *native = cui_app_native_window(NULL);
    if (!native) return;
    page->wakeup_bound = true;
    if (page->service) {
        winget_service_set_wakeup(page->service, win32_hwnd_wakeup, native);
    }
    if (page->icons) {
        app_icons_set_wakeup(page->icons, win32_hwnd_wakeup, native);
    }
}

static const winget_package *find_pkg_by_id(const winget_package_list *list, const char *id) {
    if (!list || !id || !id[0]) return NULL;
    for (size_t i = 0; i < list->count; ++i) {
        if (winget_str_eq_ci(list->items[i].id, id)) return &list->items[i];
    }
    return NULL;
}

static const winget_job *find_active_job_for_id(const apps_page_state *page, const char *id) {
    if (!page || !id || !id[0]) return NULL;
    for (size_t i = 0; i < page->job_count; ++i) {
        const winget_job *j = &page->jobs[i];
        if ((j->status == WINGET_JOB_QUEUED || j->status == WINGET_JOB_RUNNING) &&
            winget_str_eq_ci(j->pkg_id, id)) {
            return j;
        }
    }
    return NULL;
}

static const winget_job *find_running_job(const apps_page_state *page) {
    for (size_t i = 0; i < page->job_count; ++i) {
        if (page->jobs[i].status == WINGET_JOB_RUNNING) return &page->jobs[i];
    }
    return NULL;
}

static const char *active_job_badge_label(const winget_job *job) {
    if (!job) return "";
    if (job->status == WINGET_JOB_QUEUED) return "Queued";
    switch (job->kind) {
    case WINGET_JOB_INSTALL: return "Installing…";
    case WINGET_JOB_UPGRADE: return "Updating…";
    case WINGET_JOB_UNINSTALL: return "Removing…";
    default: return "Working…";
    }
}

static const char *job_kind_verb(winget_job_kind kind) {
    switch (kind) {
    case WINGET_JOB_INSTALL: return "Install";
    case WINGET_JOB_UPGRADE: return "Update";
    case WINGET_JOB_UNINSTALL: return "Uninstall";
    default: return "Task";
    }
}

static const char *source_display_name(const char *src) {
    return (src && src[0]) ? src : "Local";
}

/* Preserve row selections across refreshes by matching package ID. */
static void sync_selection_on_refresh(const winget_package_list *old_list, const bool *old_sel,
                                      const winget_package_list *new_list,
                                      bool **sel_ptr, size_t *sel_cap) {
    if (!ensure_bool_array(sel_ptr, sel_cap, new_list->count)) return;
    bool *next_sel = NULL;
    if (new_list->count > 0) {
        next_sel = calloc(new_list->count, sizeof(bool));
    }
    if (next_sel && old_list && old_sel) {
        for (size_t i = 0; i < new_list->count; ++i) {
            for (size_t j = 0; j < old_list->count; ++j) {
                if (old_sel[j] && winget_str_eq_ci(new_list->items[i].id, old_list->items[j].id)) {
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

static bool enqueue_job(apps_page_state *page, winget_job_kind kind,
                        const char *pkg_id, const char *name, const char *source) {
    if (!page->service) return false;
    bool ok = winget_service_enqueue(page->service, kind, pkg_id, name, source,
                                     page->silent_mode, NULL);
    if (ok && page->auto_open_log) {
        page->drawer_open = true;
    }
    return ok;
}

static void sync_service_state(apps_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    if (!page || !page->service) return;

    bind_window_wakeup_if_ready(page);

    if (!page->initial_refresh_started && !page->screenshot_mode) {
        page->initial_refresh_started = true;
        winget_service_request_refresh(page->service);
    }

    winget_service_get_status(page->service, &page->status);

    if (page->status.inventory_generation != page->synced_inv_gen) {
        page->synced_inv_gen = page->status.inventory_generation;
        page->inst_view_valid = false;
        page->upd_view_valid = false;
        page->pop_cache_valid = false;

        winget_package_list next_installed;
        winget_package_list_init(&next_installed);
        if (winget_service_copy_installed(page->service, &next_installed)) {
            sync_selection_on_refresh(&page->installed, page->installed_sel,
                                      &next_installed, &page->installed_sel, &page->installed_sel_cap);
            winget_package_list_free(&page->installed);
            page->installed = next_installed;
        } else {
            winget_package_list_free(&next_installed);
        }

        winget_package_list next_updates;
        winget_package_list_init(&next_updates);
        if (winget_service_copy_updates(page->service, &next_updates)) {
            sync_selection_on_refresh(&page->updates, page->updates_sel,
                                      &next_updates, &page->updates_sel, &page->updates_sel_cap);
            winget_package_list_free(&page->updates);
            page->updates = next_updates;
        } else {
            winget_package_list_free(&next_updates);
        }
    }

    if (page->status.search_generation != page->synced_search_gen) {
        page->synced_search_gen = page->status.search_generation;
        page->disc_view_valid = false;
        page->discover_hide_results = false;
        winget_service_copy_search(page->service, &page->search_results, &page->search_truncated);
    }

    if (page->status.queue_generation != page->synced_queue_gen) {
        page->synced_queue_gen = page->status.queue_generation;
        page->job_count = winget_service_copy_jobs(page->service, page->jobs, WINGET_MAX_JOBS);
    }

    /* Drain any streaming output bytes into the built-in terminal ring buffer. */
    char chunk[4096];
    for (int iter = 0; iter < 16; ++iter) {
        size_t got = winget_service_drain_output(page->service, chunk, sizeof chunk);
        if (got == 0) break;
        if (page->term_text && page->term_lines) {
            cui_terminal_write(&page->term, chunk, (int)got);
            page->has_term_output = true;
        }
    }

    /* Drain finished job notifications into toasts (deduplicating icon index refreshes). */
    bool need_icon_refresh = false;
    winget_job ev;
    while (winget_service_pop_event(page->service, &ev)) {
        if (ev.status == WINGET_JOB_SUCCEEDED) {
            need_icon_refresh = true;
        }
        if (!chrome || !ui) continue;
        char msg[256];
        if (ev.status == WINGET_JOB_SUCCEEDED) {
            const char *past = ev.kind == WINGET_JOB_INSTALL ? "Installed"
                             : ev.kind == WINGET_JOB_UPGRADE ? "Updated"
                             : "Uninstalled";
            if (ev.error[0]) {
                snprintf(msg, sizeof msg, "%s %s (%s)", past, ev.name, ev.error);
            } else {
                snprintf(msg, sizeof msg, "%s %s.", past, ev.name);
            }
            app_chrome_notify(chrome, ui, msg, CUI_TONE_SUCCESS);
        } else if (ev.status == WINGET_JOB_CANCELLED) {
            snprintf(msg, sizeof msg, "Cancelled %s (%s).", ev.name, job_kind_verb(ev.kind));
            app_chrome_notify(chrome, ui, msg, CUI_TONE_WARNING);
        } else if (ev.status == WINGET_JOB_FAILED) {
            snprintf(msg, sizeof msg, "Failed to %s %s: %s",
                     ev.kind == WINGET_JOB_INSTALL ? "install"
                     : ev.kind == WINGET_JOB_UPGRADE ? "update" : "uninstall",
                     ev.name,
                     ev.error[0] ? ev.error : "See output log.");
            app_chrome_notify(chrome, ui, msg, CUI_TONE_DANGER);
        }
    }
    if (need_icon_refresh && page->icons) {
        app_icons_refresh_index(page->icons);
    }

    if (page->icons && ui) {
        app_icons_poll(page->icons, ui);
    }

    if (ui && winget_service_is_busy(page->service)) {
        cui_request_wakeup(ui, page->wakeup_bound ? 0.25f : 0.08f);
    }
}

void apps_page_init(apps_page_state *page, bool screenshot_mode) {
    if (!page) return;
    memset(page, 0, sizeof *page);
    page->screenshot_mode = screenshot_mode;
    page->discover_sort.column = -1;
    page->popular_category = -1;
    page->silent_mode = true;
    page->auto_open_log = true;

    winget_package_list_init(&page->installed);
    winget_package_list_init(&page->updates);
    winget_package_list_init(&page->search_results);

    page->term_text = malloc(APPS_TERM_TEXT_CAP);
    page->term_lines = malloc(APPS_TERM_LINE_CAP * sizeof *page->term_lines);
    if (page->term_text && page->term_lines) {
        cui_terminal_init(&page->term, page->term_text, APPS_TERM_TEXT_CAP,
                          page->term_lines, APPS_TERM_LINE_CAP);
        cui_terminal_printf(&page->term,
                            "\x1b[2mReady. Install, update, or uninstall packages to stream live winget output here.\x1b[0m\n");
    }

    page->service = winget_service_create();
    page->icons = app_icons_create(screenshot_mode);
}

static void sort_view_indices(const winget_package_list *list, int *indices, size_t count,
                              int col, bool desc);

static void prewarm_initial_icons(apps_page_state *page) {
    if (!page || !page->icons || page->screenshot_mode || page->installed.count == 0) return;
    if (!ensure_int_array(&page->inst_view_indices, &page->inst_view_cap, page->installed.count))
        return;

    for (size_t i = 0; i < page->installed.count; ++i) {
        page->inst_view_indices[i] = (int)i;
    }
    sort_view_indices(&page->installed, page->inst_view_indices, page->installed.count,
                      page->installed_sort.column, page->installed_sort.descending);
    page->inst_view_count = page->installed.count;
    page->inst_view_gen = page->synced_inv_gen;
    page->inst_view_src_count = page->installed.count;
    page->inst_view_filter[0] = '\0';
    page->inst_view_source_filter = page->installed_source_filter;
    page->inst_view_sort = page->installed_sort;
    page->inst_view_valid = true;

    /* Pre-request the top visible screen of icons while the window & GPU initialize. */
    size_t prewarm_n = page->inst_view_count < 24 ? page->inst_view_count : 24;
    for (size_t r = 0; r < prewarm_n; ++r) {
        const winget_package *p = &page->installed.items[page->inst_view_indices[r]];
        const apps_popular_entry *pop = apps_popular_find_by_id(p->id);
        app_icons_get_discover_url(page->icons, p->id, p->name,
                                   p->version, p->source,
                                   pop ? pop->homepage_url : NULL);
    }
}

void apps_page_configure_cache(apps_page_state *page, const char *cache_dir_utf8) {
    if (!page || !page->service) return;

    if (cache_dir_utf8 && cache_dir_utf8[0]) {
        char path[4096];
        size_t len = strlen(cache_dir_utf8);
        bool has_sep = (len > 0 && (cache_dir_utf8[len - 1] == '\\' || cache_dir_utf8[len - 1] == '/'));
        snprintf(path, sizeof path, "%s%sapps-cache.json", cache_dir_utf8, has_sep ? "" : "\\");
        winget_service_set_cache_path(page->service, path);
    }

    if (!page->screenshot_mode) {
        if (winget_service_load_cache(page->service)) {
            winget_service_get_status(page->service, &page->status);
            page->synced_inv_gen = page->status.inventory_generation;
            winget_service_copy_installed(page->service, &page->installed);
            winget_service_copy_updates(page->service, &page->updates);
            ensure_bool_array(&page->installed_sel, &page->installed_sel_cap, page->installed.count);
            ensure_bool_array(&page->updates_sel, &page->updates_sel_cap, page->updates.count);
            prewarm_initial_icons(page);
        }
        /* Pre-warm live WinGet refresh immediately in parallel with window/renderer init. */
        if (!page->initial_refresh_started) {
            page->initial_refresh_started = true;
            winget_service_request_refresh(page->service);
            winget_service_get_status(page->service, &page->status);
        }
    }
}

void apps_page_shutdown(apps_page_state *page) {
    if (!page) return;
    if (page->icons) {
        app_icons_destroy(page->icons);
        page->icons = NULL;
    }
    if (page->service) {
        winget_service_destroy(page->service);
        page->service = NULL;
    }
    winget_package_list_free(&page->installed);
    winget_package_list_free(&page->updates);
    winget_package_list_free(&page->search_results);
    free(page->installed_sel);
    free(page->updates_sel);
    free(page->inst_view_indices);
    free(page->upd_view_indices);
    free(page->disc_view_indices);
    free(page->view_sel);
    free(page->term_text);
    free(page->term_lines);
    memset(page, 0, sizeof *page);
}

void apps_page_tick_background(apps_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    sync_service_state(page, ui, chrome);
}

void apps_page_focus_search(apps_page_state *page) {
    if (page) page->focus_search_pending = true;
}

const char *apps_page_sidebar_badge(apps_page_state *page) {
    if (!page || page->updates.count == 0) return NULL;
    if (page->updates.count > 99) {
        snprintf(page->badge_buf, sizeof page->badge_buf, "99+");
    } else {
        snprintf(page->badge_buf, sizeof page->badge_buf, "%zu", page->updates.count);
    }
    return page->badge_buf;
}

/* ---------------- Sorting helpers for data grids ---------------- */

typedef struct {
    const winget_package_list *list;
    int col;
    bool desc;
} pkg_sort_ctx;

static pkg_sort_ctx g_sort_ctx;

static int cmp_pkg_indices(const void *pa, const void *pb) {
    int ia = *(const int *)pa;
    int ib = *(const int *)pb;
    const winget_package *a = &g_sort_ctx.list->items[ia];
    const winget_package *b = &g_sort_ctx.list->items[ib];
    int cmp = 0;
    switch (g_sort_ctx.col) {
    case 0: cmp = str_cmp_ci(a->name, b->name); break;
    case 1: cmp = str_cmp_ci(a->id, b->id); break;
    case 2: cmp = str_cmp_ci(a->version, b->version); break;
    case 3: cmp = str_cmp_ci(source_display_name(a->source), source_display_name(b->source)); break;
    default: cmp = str_cmp_ci(a->name, b->name); break;
    }
    if (cmp == 0) cmp = str_cmp_ci(a->name, b->name);
    if (cmp == 0) cmp = ia - ib;
    return g_sort_ctx.desc ? -cmp : cmp;
}

static void sort_view_indices(const winget_package_list *list, int *indices, size_t count,
                              int col, bool desc) {
    if (count < 2) return;
    g_sort_ctx.list = list;
    g_sort_ctx.col = col;
    g_sort_ctx.desc = desc;
    qsort(indices, count, sizeof(int), cmp_pkg_indices);
}

static bool winget_ready_for_actions(const apps_page_state *page) {
    return page->service && page->status.availability != WINGET_AVAIL_UNAVAILABLE;
}

static void draw_search_input(apps_page_state *page, cui_ctx *ui, const char *id,
                              char *buf, size_t cap, const char *placeholder,
                              int *flags_out) {
    int flags = cui_search(ui, id, buf, cap,
                           .placeholder = placeholder,
                           .size = CUI_SIZE_SM,
                           .width = CUI_FILL);
    if (page->focus_search_pending) {
        page->focus_search_pending = false;
        cui_set_focus(ui, cui_make_id(ui, id));
    }
    if (flags_out) *flags_out = flags;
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

static void draw_discover_icon(apps_page_state *page, cui_ctx *ui,
                               const winget_package *pkg, float size) {
    const apps_popular_entry *pop = apps_popular_find_by_id(pkg->id);
    draw_icon_texture(ui,
                      app_icons_get_discover_url(page->icons, pkg->id, pkg->name,
                                                 pkg->version, pkg->source,
                                                 pop ? pop->homepage_url : NULL),
                      NULL, size);
}

static void draw_popular_icon(apps_page_state *page, cui_ctx *ui,
                              const apps_popular_entry *entry,
                              const winget_package *inst,
                              const char *fallback_icon, float size) {
    draw_icon_texture(ui,
                      app_icons_get_discover_url(page->icons, entry->id, entry->name,
                                                 inst ? inst->version : NULL,
                                                 entry->source, entry->homepage_url),
                      fallback_icon, size);
}

/* ---------------- Tab 1: Installed Apps ---------------- */

static bool matches_source_filter(const char *src, int filter) {
    if (filter == 0) return true;
    if (filter == 1) return winget_str_eq_ci(src, "winget");
    if (filter == 2) return winget_str_eq_ci(src, "msstore");
    return !src || !src[0];
}

static void draw_installed_tab(apps_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    bool actions_enabled = winget_ready_for_actions(page) && !page->status.inventory_preliminary;

    if (!ensure_bool_array(&page->installed_sel, &page->installed_sel_cap, page->installed.count))
        return;
    if (!ensure_int_array(&page->inst_view_indices, &page->inst_view_cap, page->installed.count))
        return;

    bool need_rebuild = !page->inst_view_valid ||
                        page->inst_view_gen != page->synced_inv_gen ||
                        page->inst_view_src_count != page->installed.count ||
                        page->inst_view_source_filter != page->installed_source_filter ||
                        page->inst_view_sort.column != page->installed_sort.column ||
                        page->inst_view_sort.descending != page->installed_sort.descending ||
                        strcmp(page->inst_view_filter, page->installed_filter) != 0;

    if (need_rebuild) {
        size_t vc = 0;
        bool has_filter = page->installed_filter[0] != '\0';
        for (size_t i = 0; i < page->installed.count; ++i) {
            const winget_package *p = &page->installed.items[i];
            if (!matches_source_filter(p->source, page->installed_source_filter)) continue;
            if (has_filter &&
                !str_contains_ci(p->name, page->installed_filter) &&
                !str_contains_ci(p->id, page->installed_filter) &&
                !str_contains_ci(p->version, page->installed_filter) &&
                !str_contains_ci(source_display_name(p->source), page->installed_filter)) {
                continue;
            }
            page->inst_view_indices[vc++] = (int)i;
        }
        sort_view_indices(&page->installed, page->inst_view_indices, vc,
                          page->installed_sort.column, page->installed_sort.descending);
        page->inst_view_count = vc;
        page->inst_view_gen = page->synced_inv_gen;
        page->inst_view_src_count = page->installed.count;
        snprintf(page->inst_view_filter, sizeof page->inst_view_filter, "%s", page->installed_filter);
        page->inst_view_source_filter = page->installed_source_filter;
        page->inst_view_sort = page->installed_sort;
        page->inst_view_valid = true;
    }

    size_t view_count = page->inst_view_count;
    if (!ensure_view_sel(page, view_count))
        return;

    size_t sel_count = 0;
    size_t sel_upgradeable = 0;
    for (size_t i = 0; i < page->installed.count; ++i) {
        if (page->installed_sel[i]) {
            sel_count++;
            if (page->installed.items[i].available[0]) sel_upgradeable++;
        }
    }

    for (size_t r = 0; r < view_count; ++r) {
        page->view_sel[r] = page->installed_sel[page->inst_view_indices[r]];
    }

    /* Toolbar */
    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
        cui_box(ui, .width = CUI_FILL, .min_width = narrow ? 160.0f : 200.0f) {
            draw_search_input(page, ui, "apps-installed-search",
                              page->installed_filter, sizeof page->installed_filter,
                              "Filter installed apps by name, ID, or version…", NULL);
        }

        static const char *const src_items[] = { "All", "winget", "msstore", "Local" };
        cui_segmented(ui, "installed-src", src_items, 4, &page->installed_source_filter,
                      .size = CUI_SIZE_SM);

        if (sel_upgradeable > 0) {
            char label[64];
            snprintf(label, sizeof label, "Update Selected (%zu)###inst-upg", sel_upgradeable);
            if (cui_button(ui, label, .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM,
                           .icon = CUI_ICON_ARROW_UP, .disabled = !actions_enabled)) {
                size_t queued = 0;
                for (size_t i = 0; i < page->installed.count; ++i) {
                    if (page->installed_sel[i] && page->installed.items[i].available[0]) {
                        const winget_package *p = &page->installed.items[i];
                        if (enqueue_job(page, WINGET_JOB_UPGRADE, p->id, p->name, p->source)) queued++;
                        page->installed_sel[i] = false;
                    }
                }
                if (queued > 0) {
                    snprintf(label, sizeof label, "Queued %zu update%s.", queued, queued == 1 ? "" : "s");
                    app_chrome_notify(chrome, ui, label, CUI_TONE_INFO);
                }
            }
        }

        if (sel_count > 0) {
            char label[64];
            snprintf(label, sizeof label, "Uninstall (%zu)###inst-rm", sel_count);
            if (cui_button(ui, label, .variant = CUI_BUTTON_DANGER, .size = CUI_SIZE_SM,
                           .icon = CUI_ICON_TRASH_2, .disabled = !actions_enabled)) {
                cui_popover_open(ui, "inst-bulk-uninstall");
            }
            char title[64];
            snprintf(title, sizeof title, "Uninstall %zu selected app%s?",
                     sel_count, sel_count == 1 ? "" : "s");
            if (cui_confirm_popover(ui, "inst-bulk-uninstall",
                                    .title = title,
                                    .description = "Each selected application will be uninstalled via winget.",
                                    .confirm_label = "Uninstall",
                                    .danger = true)) {
                size_t queued = 0;
                for (size_t i = 0; i < page->installed.count; ++i) {
                    if (page->installed_sel[i]) {
                        const winget_package *p = &page->installed.items[i];
                        if (enqueue_job(page, WINGET_JOB_UNINSTALL, p->id, p->name, p->source)) queued++;
                        page->installed_sel[i] = false;
                    }
                }
                if (queued > 0) {
                    snprintf(label, sizeof label, "Queued %zu uninstall%s.", queued, queued == 1 ? "" : "s");
                    app_chrome_notify(chrome, ui, label, CUI_TONE_INFO);
                }
            }
        }
    }

    if (page->status.inventory_busy && !page->status.inventory_loaded) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 10,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_spinner(ui, 24);
            cui_secondary(ui, "Scanning installed applications via winget…");
        }
        return;
    }

    if (view_count == 0) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            if (page->installed.count == 0) {
                if (cui_empty_state(ui, "No installed packages loaded",
                                    .icon = CUI_ICON_PACKAGE,
                                    .description = "Refresh to query installed Windows applications through winget.",
                                    .action = actions_enabled ? "Refresh" : NULL)) {
                    winget_service_request_refresh(page->service);
                }
            } else {
                cui_empty_state(ui, "No matching installed apps",
                                .icon = CUI_ICON_FILTER,
                                .description = "Adjust your search filter or source selection.");
            }
        }
        return;
    }

    static const cui_grid_column cols[] = {
        { "Name",       235, CUI_TEXT_LEFT, true,  false, 0 },
        { "Package ID", 178, CUI_TEXT_LEFT, true,  false, 2 },
        { "Version",    100, CUI_TEXT_LEFT, true,  false, 1 },
        { "Source",      92, CUI_TEXT_LEFT, true,  false, 3 },
        { "Actions",    194, CUI_TEXT_END,  false, true,  0 },
    };

    int first = 0, last = 0;
    if (cui_data_grid_begin(ui, "apps-installed-grid", cols, 5, (int)view_count, &first, &last,
                            .height = CUI_FILL, .row_height = 42, .striped = true,
                            .selected = page->view_sel, .sort = &page->installed_sort)) {
        for (int r = first; r < last; ++r) {
            const winget_package *p = &page->installed.items[page->inst_view_indices[r]];
            const winget_job *active_job = find_active_job_for_id(page, p->id);

            cui_data_grid_row(ui, r);

            /* Col 0: Name */
            cui_data_grid_cell(ui);
            draw_discover_icon(page, ui, p, 22.0f);
            cui_text(ui, p->name, .nowrap = true, .width = CUI_FILL);
            if (p->available[0]) {
                cui_badge(ui, "Update", .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
            }

            /* Col 1: Package ID */
            cui_data_grid_cell(ui);
            cui_text(ui, p->id, .font = CUI_FONT_MONO, .size = 12,
                     .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true, .width = CUI_FILL);

            /* Col 2: Version */
            cui_data_grid_cell(ui);
            cui_text(ui, p->version, .tabular = true, .size = 12,
                     .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);

            /* Col 3: Source */
            cui_data_grid_cell(ui);
            cui_badge(ui, source_display_name(p->source),
                      .tone = winget_str_eq_ci(p->source, "winget") ? CUI_TONE_INFO : CUI_TONE_NEUTRAL,
                      .size = CUI_SIZE_SM);

            /* Col 4: Actions */
            cui_data_grid_cell(ui);
            cui_push_id(ui, p->id);
            cui_spacer(ui);
            if (active_job) {
                if (active_job->status == WINGET_JOB_RUNNING) cui_spinner(ui, 13);
                cui_badge(ui, active_job_badge_label(active_job),
                          .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
            } else {
                if (p->available[0]) {
                    if (cui_button(ui, "Update", .icon = CUI_ICON_ARROW_UP,
                                   .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                                   .disabled = !actions_enabled)) {
                        enqueue_job(page, WINGET_JOB_UPGRADE, p->id, p->name, p->source);
                    }
                }
                if (cui_icon_button(ui, CUI_ICON_TRASH_2, .size = CUI_SIZE_SM,
                                    .tooltip = "Uninstall", .disabled = !actions_enabled)) {
                    cui_popover_open(ui, "row-uninstall");
                }
                char ctitle[192];
                snprintf(ctitle, sizeof ctitle, "Uninstall %s?", p->name);
                if (cui_confirm_popover(ui, "row-uninstall",
                                        .title = ctitle,
                                        .description = p->id,
                                        .confirm_label = "Uninstall",
                                        .danger = true)) {
                    enqueue_job(page, WINGET_JOB_UNINSTALL, p->id, p->name, p->source);
                }
                cui_copy_button(ui, "copy-id", p->id);
            }
            cui_pop_id(ui);
        }
        cui_data_grid_end(ui);
    }

    for (size_t r = 0; r < view_count; ++r) {
        page->installed_sel[page->inst_view_indices[r]] = page->view_sel[r];
    }
}

/* ---------------- Tab 2: Available Updates ---------------- */

static void draw_updates_tab(apps_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    bool actions_enabled = winget_ready_for_actions(page);

    if (!ensure_bool_array(&page->updates_sel, &page->updates_sel_cap, page->updates.count))
        return;
    if (!ensure_int_array(&page->upd_view_indices, &page->upd_view_cap, page->updates.count))
        return;

    bool need_rebuild = !page->upd_view_valid ||
                        page->upd_view_gen != page->synced_inv_gen ||
                        page->upd_view_src_count != page->updates.count ||
                        page->upd_view_sort.column != page->updates_sort.column ||
                        page->upd_view_sort.descending != page->updates_sort.descending ||
                        strcmp(page->upd_view_filter, page->updates_filter) != 0;

    if (need_rebuild) {
        size_t vc = 0;
        bool has_filter = page->updates_filter[0] != '\0';
        for (size_t i = 0; i < page->updates.count; ++i) {
            const winget_package *p = &page->updates.items[i];
            if (has_filter &&
                !str_contains_ci(p->name, page->updates_filter) &&
                !str_contains_ci(p->id, page->updates_filter) &&
                !str_contains_ci(p->version, page->updates_filter) &&
                !str_contains_ci(p->available, page->updates_filter)) {
                continue;
            }
            page->upd_view_indices[vc++] = (int)i;
        }
        int sort_col = page->updates_sort.column;
        if (sort_col == 4) sort_col = 3; /* Source column index in comparator */
        sort_view_indices(&page->updates, page->upd_view_indices, vc,
                          sort_col, page->updates_sort.descending);
        page->upd_view_count = vc;
        page->upd_view_gen = page->synced_inv_gen;
        page->upd_view_src_count = page->updates.count;
        snprintf(page->upd_view_filter, sizeof page->upd_view_filter, "%s", page->updates_filter);
        page->upd_view_sort = page->updates_sort;
        page->upd_view_valid = true;
    }

    size_t view_count = page->upd_view_count;
    if (!ensure_view_sel(page, view_count))
        return;

    size_t sel_count = 0;
    for (size_t i = 0; i < page->updates.count; ++i) {
        if (page->updates_sel[i]) sel_count++;
    }

    for (size_t r = 0; r < view_count; ++r) {
        page->view_sel[r] = page->updates_sel[page->upd_view_indices[r]];
    }

    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
        cui_box(ui, .width = CUI_FILL, .min_width = narrow ? 160.0f : 200.0f) {
            draw_search_input(page, ui, "apps-updates-search",
                              page->updates_filter, sizeof page->updates_filter,
                              "Filter available updates…", NULL);
        }

        if (sel_count > 0) {
            char label[64];
            snprintf(label, sizeof label, "Update Selected (%zu)###upd-sel", sel_count);
            if (cui_button(ui, label, .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                           .icon = CUI_ICON_ARROW_UP, .disabled = !actions_enabled)) {
                size_t queued = 0;
                for (size_t i = 0; i < page->updates.count; ++i) {
                    if (page->updates_sel[i]) {
                        const winget_package *p = &page->updates.items[i];
                        if (enqueue_job(page, WINGET_JOB_UPGRADE, p->id, p->name, p->source)) queued++;
                        page->updates_sel[i] = false;
                    }
                }
                if (queued > 0) {
                    snprintf(label, sizeof label, "Queued %zu update%s.", queued, queued == 1 ? "" : "s");
                    app_chrome_notify(chrome, ui, label, CUI_TONE_INFO);
                }
            }
        }

        if (page->updates.count > 0) {
            char label[64];
            snprintf(label, sizeof label, "Upgrade All (%zu)###upd-all", page->updates.count);
            if (cui_button(ui, label, .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM,
                           .icon = CUI_ICON_DOWNLOAD, .disabled = !actions_enabled)) {
                size_t queued = 0;
                for (size_t i = 0; i < page->updates.count; ++i) {
                    const winget_package *p = &page->updates.items[i];
                    if (enqueue_job(page, WINGET_JOB_UPGRADE, p->id, p->name, p->source)) queued++;
                }
                if (queued > 0) {
                    snprintf(label, sizeof label, "Queued %zu package%s to upgrade.",
                             queued, queued == 1 ? "" : "s");
                    app_chrome_notify(chrome, ui, label, CUI_TONE_INFO);
                }
            }
        }
    }

    if (page->status.inventory_busy && !page->status.inventory_loaded) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 10,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_spinner(ui, 24);
            cui_secondary(ui, "Checking for package updates…");
        }
        return;
    }

    if (view_count == 0) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            if (page->updates.count == 0) {
                if (cui_empty_state(ui, "Everything is up to date",
                                    .icon = CUI_ICON_CIRCLE_CHECK,
                                    .description = "All winget-tracked applications are running the latest available version.",
                                    .action = actions_enabled ? "Check Again" : NULL)) {
                    winget_service_request_refresh(page->service);
                }
            } else {
                cui_empty_state(ui, "No matching updates",
                                .icon = CUI_ICON_FILTER,
                                .description = "Clear the filter to see all available updates.");
            }
        }
        return;
    }

    static const cui_grid_column cols[] = {
        { "Name",       210, CUI_TEXT_LEFT, true,  false, 0 },
        { "Package ID", 180, CUI_TEXT_LEFT, true,  false, 2 },
        { "Current",    108, CUI_TEXT_LEFT, false, false, 1 },
        { "Available",  126, CUI_TEXT_LEFT, false, false, 0 },
        { "Source",      80, CUI_TEXT_LEFT, true,  false, 3 },
        { "Action",     110, CUI_TEXT_END,  false, true,  0 },
    };

    int first = 0, last = 0;
    if (cui_data_grid_begin(ui, "apps-updates-grid", cols, 6, (int)view_count, &first, &last,
                            .height = CUI_FILL, .row_height = 42, .striped = true,
                            .selected = page->view_sel, .sort = &page->updates_sort)) {
        for (int r = first; r < last; ++r) {
            const winget_package *p = &page->updates.items[page->upd_view_indices[r]];
            const winget_job *active_job = find_active_job_for_id(page, p->id);

            cui_data_grid_row(ui, r);

            /* Col 0: Name */
            cui_data_grid_cell(ui);
            draw_discover_icon(page, ui, p, 22.0f);
            cui_text(ui, p->name, .nowrap = true, .width = CUI_FILL);
            if (p->explicit_target) {
                cui_badge(ui, "Explicit", .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
            }

            /* Col 1: ID */
            cui_data_grid_cell(ui);
            cui_text(ui, p->id, .font = CUI_FONT_MONO, .size = 12,
                     .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true, .width = CUI_FILL);

            /* Col 2: Current */
            cui_data_grid_cell(ui);
            cui_text(ui, p->version, .tabular = true, .size = 12,
                     .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);

            /* Col 3: Available */
            cui_data_grid_cell(ui);
            cui_badge(ui, p->available[0] ? p->available : "Latest",
                      .tone = CUI_TONE_SUCCESS, .size = CUI_SIZE_SM);

            /* Col 4: Source */
            cui_data_grid_cell(ui);
            cui_badge(ui, source_display_name(p->source),
                      .tone = winget_str_eq_ci(p->source, "winget") ? CUI_TONE_INFO : CUI_TONE_NEUTRAL,
                      .size = CUI_SIZE_SM);

            /* Col 5: Action */
            cui_data_grid_cell(ui);
            cui_push_id(ui, p->id);
            cui_spacer(ui);
            if (active_job) {
                if (active_job->status == WINGET_JOB_RUNNING) cui_spinner(ui, 13);
                cui_badge(ui, active_job_badge_label(active_job),
                          .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
            } else {
                if (cui_button(ui, "Update", .icon = CUI_ICON_ARROW_UP,
                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                               .disabled = !actions_enabled)) {
                    enqueue_job(page, WINGET_JOB_UPGRADE, p->id, p->name, p->source);
                }
            }
            cui_pop_id(ui);
        }
        cui_data_grid_end(ui);
    }

    for (size_t r = 0; r < view_count; ++r) {
        page->updates_sel[page->upd_view_indices[r]] = page->view_sel[r];
    }
}

/* ---------------- Tab 3: Discover (winget search) ---------------- */

static const char *discover_source_arg(int idx) {
    if (idx == 1) return "winget";
    if (idx == 2) return "msstore";
    return "";
}

static void trigger_discover_search(apps_page_state *page) {
    if (!page->service || !page->discover_query[0]) return;
    page->discover_hide_results = false;
    winget_service_request_search(page->service, page->discover_query,
                                  discover_source_arg(page->discover_source));
}

static void refresh_popular_status_cache(apps_page_state *page) {
    if (page->pop_cache_valid &&
        page->pop_cache_gen == page->synced_inv_gen &&
        page->pop_cache_inst_count == page->installed.count &&
        page->pop_cache_upd_count == page->updates.count) {
        return;
    }
    size_t total = apps_popular_count();
    if (total > 64) total = 64;
    for (size_t i = 0; i < total; ++i) {
        const apps_popular_entry *entry = apps_popular_get(i);
        page->pop_inst_idx[i] = -1;
        page->pop_upd_idx[i] = -1;
        if (!entry) continue;
        for (size_t j = 0; j < page->installed.count; ++j) {
            if (winget_str_eq_ci(page->installed.items[j].id, entry->id)) {
                page->pop_inst_idx[i] = (int)j;
                break;
            }
        }
        for (size_t j = 0; j < page->updates.count; ++j) {
            if (winget_str_eq_ci(page->updates.items[j].id, entry->id)) {
                page->pop_upd_idx[i] = (int)j;
                break;
            }
        }
    }
    page->pop_cache_gen = page->synced_inv_gen;
    page->pop_cache_inst_count = page->installed.count;
    page->pop_cache_upd_count = page->updates.count;
    page->pop_cache_valid = true;
}

static void draw_popular_app_card(apps_page_state *page, cui_ctx *ui,
                                  size_t pop_index,
                                  const apps_popular_entry *entry, bool actions_enabled) {
    if (!entry) return;
    const apps_popular_category_info *cinfo = apps_popular_category_meta(entry->category);
    const char *cat_label = cinfo ? cinfo->label : "App";
    const char *cat_icon = cinfo ? cinfo->icon : CUI_ICON_PACKAGE;

    const winget_package *inst = NULL;
    const winget_package *upd = NULL;
    if (pop_index < 64) {
        int ii = page->pop_inst_idx[pop_index];
        int ui_idx = page->pop_upd_idx[pop_index];
        if (ii >= 0 && (size_t)ii < page->installed.count) inst = &page->installed.items[ii];
        if (ui_idx >= 0 && (size_t)ui_idx < page->updates.count) upd = &page->updates.items[ui_idx];
    } else {
        inst = find_pkg_by_id(&page->installed, entry->id);
        upd = find_pkg_by_id(&page->updates, entry->id);
    }
    const winget_job *active_job = find_active_job_for_id(page, entry->id);
    bool has_upd = (upd != NULL) || (inst && inst->available[0] != '\0');

    cui_push_id(ui, entry->id);
    cui_card(ui, .pad = 12, .gap = 8) {
        cui_row(ui, .width = CUI_FILL, .gap = 10, .align = CUI_ALIGN_CENTER) {
            draw_popular_icon(page, ui, entry, inst, cat_icon, 28.0f);
            cui_column(ui, .width = CUI_FILL, .gap = 1) {
                cui_text(ui, entry->name, .font = CUI_FONT_MEDIUM, .size = 13,
                         .nowrap = true, .width = CUI_FILL);
                cui_text(ui, cat_label, .size = 11,
                         .color = CUI_COLOR_TEXT_MUTED, .nowrap = true, .width = CUI_FILL);
            }
        }

        cui_text(ui, entry->description, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
        cui_spacer(ui);

        cui_row(ui, .width = CUI_FILL, .min_height = 28, .gap = 6, .align = CUI_ALIGN_CENTER) {
            cui_text(ui, entry->id, .font = CUI_FONT_MONO, .size = 11,
                     .color = CUI_COLOR_TEXT_MUTED, .nowrap = true, .width = CUI_FILL);
            if (active_job) {
                if (active_job->status == WINGET_JOB_RUNNING) cui_spinner(ui, 13);
                cui_badge(ui, active_job_badge_label(active_job),
                          .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
            } else if (has_upd) {
                if (cui_button(ui, "Update", .icon = CUI_ICON_ARROW_UP,
                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                               .disabled = !actions_enabled)) {
                    enqueue_job(page, WINGET_JOB_UPGRADE, entry->id, entry->name, entry->source);
                }
            } else if (inst) {
                cui_badge(ui, "Installed", .tone = CUI_TONE_SUCCESS, .dot = true, .size = CUI_SIZE_SM);
            } else {
                if (cui_button(ui, "Install", .icon = CUI_ICON_DOWNLOAD,
                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                               .disabled = !actions_enabled)) {
                    enqueue_job(page, WINGET_JOB_INSTALL, entry->id, entry->name, entry->source);
                }
            }
        }
    }
    cui_pop_id(ui);
}

static void draw_popular_apps_section(apps_page_state *page, cui_ctx *ui, bool actions_enabled) {
    refresh_popular_status_cache(page);
    size_t total = apps_popular_count();
    size_t visible = 0;
    size_t installed_count = 0;
    for (size_t i = 0; i < total; ++i) {
        const apps_popular_entry *entry = apps_popular_get(i);
        if (!entry) continue;
        bool matches_cat = (page->popular_category < 0 || (int)entry->category == page->popular_category);
        if (!matches_cat) continue;
        visible++;
        if (i < 64 ? (page->pop_inst_idx[i] >= 0) : (find_pkg_by_id(&page->installed, entry->id) != NULL)) {
            installed_count++;
        }
    }

    cui_column(ui, .width = CUI_FILL, .pad_top = 14, .pad_bottom = 6, .gap = 10) {
        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
            cui_icon(ui, CUI_ICON_STAR, 15, CUI_COLOR_ACCENT);
            cui_text(ui, "Popular Apps", .font = CUI_FONT_MEDIUM, .size = 14);
            char count_badge[24];
            if (page->popular_category < 0) {
                snprintf(count_badge, sizeof count_badge, "%zu", total);
            } else {
                snprintf(count_badge, sizeof count_badge, "%zu / %zu", visible, total);
            }
            cui_badge(ui, count_badge, .size = CUI_SIZE_SM);
            cui_spacer(ui);
            if (page->status.inventory_loaded && installed_count > 0) {
                char inst_lbl[32];
                snprintf(inst_lbl, sizeof inst_lbl, "%zu installed", installed_count);
                cui_muted(ui, inst_lbl);
            }
        }

        cui_row(ui, .width = CUI_FILL, .gap = 6, .wrap = true) {
            bool all_on = (page->popular_category < 0);
            if (cui_chip(ui, "All", &all_on)) {
                page->popular_category = -1;
            }
            for (int c = 0; c < APPS_POPULAR_CAT_COUNT; ++c) {
                const apps_popular_category_info *info = apps_popular_category_meta((apps_popular_category)c);
                if (!info) continue;
                bool on = (page->popular_category == c);
                if (cui_chip(ui, info->label, &on, .icon = info->icon)) {
                    page->popular_category = on ? c : -1;
                }
            }
        }

        cui_box(ui, .dir = CUI_GRID, .columns = 4, .min_column_width = 250.0f,
                .gap = 10, .width = CUI_FILL) {
            for (size_t i = 0; i < total; ++i) {
                const apps_popular_entry *entry = apps_popular_get(i);
                if (!entry) continue;
                if (page->popular_category >= 0 && (int)entry->category != page->popular_category) {
                    continue;
                }
                draw_popular_app_card(page, ui, i, entry, actions_enabled);
            }
        }
    }
}

static void draw_discover_tab(apps_page_state *page, cui_ctx *ui, bool narrow) {
    bool actions_enabled = winget_ready_for_actions(page);
    int input_flags = 0;

    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
        cui_box(ui, .width = CUI_FILL, .min_width = narrow ? 160.0f : 220.0f) {
            draw_search_input(page, ui, "apps-discover-search",
                              page->discover_query, sizeof page->discover_query,
                              "Search winget packages (press Enter)…", &input_flags);
        }

        if ((input_flags & CUI_CHANGED) && !page->discover_query[0]) {
            page->discover_hide_results = true;
        }

        static const char *const src_opts[] = { "All", "winget", "msstore" };
        if (cui_segmented(ui, "discover-src", src_opts, 3, &page->discover_source,
                          .size = CUI_SIZE_SM)) {
            if (page->discover_query[0] && actions_enabled) {
                trigger_discover_search(page);
            }
        }

        bool submit = (input_flags & CUI_SUBMITTED) != 0;
        if (cui_button(ui, "Search", .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM,
                       .icon = CUI_ICON_SEARCH, .loading = page->status.search_busy,
                       .disabled = !actions_enabled || !page->discover_query[0])) {
            submit = true;
        }
        if (submit && actions_enabled && page->discover_query[0]) {
            trigger_discover_search(page);
        }
    }

    if (page->status.search_error[0] && !page->discover_hide_results) {
        cui_alert(ui, "Search failed",
                  .description = page->status.search_error,
                  .tone = CUI_TONE_DANGER);
    }

    if (page->status.search_busy) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 10,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_spinner(ui, 24);
            char msg[192];
            snprintf(msg, sizeof msg, "Searching winget for \"%s\"…",
                     page->status.search_query[0] ? page->status.search_query : page->discover_query);
            cui_secondary(ui, msg);
        }
        return;
    }

    bool show_search_results = page->status.search_completed && !page->discover_hide_results;
    if (!show_search_results) {
        cui_scroll(ui, .id = "apps-discover-scroll", .width = CUI_FILL, .height = CUI_FILL,
                   .gap = 12, .fade_edges = true) {
            draw_popular_apps_section(page, ui, actions_enabled);
        }
        return;
    }

    cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
        char summary[192];
        const char *q = page->status.search_query[0] ? page->status.search_query : page->discover_query;
        if (q && q[0]) {
            snprintf(summary, sizeof summary, "%zu result%s for \"%s\"",
                     page->search_results.count,
                     page->search_results.count == 1 ? "" : "s", q);
        } else {
            snprintf(summary, sizeof summary, "%zu search result%s",
                     page->search_results.count,
                     page->search_results.count == 1 ? "" : "s");
        }
        cui_text(ui, summary, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
        cui_spacer(ui);
        if (cui_button(ui, "Popular Apps", .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                       .icon = CUI_ICON_ARROW_LEFT)) {
            page->discover_hide_results = true;
            page->discover_query[0] = '\0';
        }
    }

    if (page->search_results.count == 0) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            if (cui_empty_state(ui, "No packages found",
                                .icon = CUI_ICON_SEARCH,
                                .description = "Try a shorter keyword, publisher name, or exact winget package ID.",
                                .action = "Browse Popular Apps")) {
                page->discover_hide_results = true;
                page->discover_query[0] = '\0';
            }
        }
        return;
    }

    if (!ensure_int_array(&page->disc_view_indices, &page->disc_view_cap, page->search_results.count))
        return;

    bool need_disc_rebuild = !page->disc_view_valid ||
                             page->disc_view_gen != page->synced_search_gen ||
                             page->disc_view_src_count != page->search_results.count ||
                             page->disc_view_sort.column != page->discover_sort.column ||
                             page->disc_view_sort.descending != page->discover_sort.descending;
    if (need_disc_rebuild) {
        for (size_t i = 0; i < page->search_results.count; ++i) {
            page->disc_view_indices[i] = (int)i;
        }
        if (page->discover_sort.column >= 0) {
            sort_view_indices(&page->search_results, page->disc_view_indices, page->search_results.count,
                              page->discover_sort.column, page->discover_sort.descending);
        }
        page->disc_view_count = page->search_results.count;
        page->disc_view_gen = page->synced_search_gen;
        page->disc_view_src_count = page->search_results.count;
        page->disc_view_sort = page->discover_sort;
        page->disc_view_valid = true;
    }

    static const cui_grid_column cols[] = {
        { "Name",       240, CUI_TEXT_LEFT, true,  false, 0 },
        { "Package ID", 220, CUI_TEXT_LEFT, true,  false, 1 },
        { "Version",    115, CUI_TEXT_LEFT, false, false, 2 },
        { "Source",      90, CUI_TEXT_LEFT, true,  false, 3 },
        { "Action",     140, CUI_TEXT_END,  false, true,  0 },
    };

    int first = 0, last = 0;
    if (cui_data_grid_begin(ui, "apps-discover-grid", cols, 5, (int)page->disc_view_count,
                            &first, &last, .height = CUI_FILL, .row_height = 42, .striped = true,
                            .sort = &page->discover_sort)) {
        for (int r = first; r < last; ++r) {
            const winget_package *p = &page->search_results.items[page->disc_view_indices[r]];
            const winget_package *inst = find_pkg_by_id(&page->installed, p->id);
            const winget_package *upd = find_pkg_by_id(&page->updates, p->id);
            const winget_job *active_job = find_active_job_for_id(page, p->id);
            bool has_upd = (upd != NULL) || (inst && inst->available[0] != '\0');

            cui_data_grid_row(ui, r);

            /* Col 0: Name */
            cui_data_grid_cell(ui);
            draw_discover_icon(page, ui, p, 22.0f);
            cui_text(ui, p->name, .nowrap = true, .width = CUI_FILL);

            /* Col 1: ID */
            cui_data_grid_cell(ui);
            cui_text(ui, p->id, .font = CUI_FONT_MONO, .size = 12,
                     .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true, .width = CUI_FILL);

            /* Col 2: Version */
            cui_data_grid_cell(ui);
            cui_text(ui, p->version, .tabular = true, .size = 12,
                     .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);

            /* Col 3: Source */
            cui_data_grid_cell(ui);
            cui_badge(ui, source_display_name(p->source),
                      .tone = winget_str_eq_ci(p->source, "winget") ? CUI_TONE_INFO : CUI_TONE_NEUTRAL,
                      .size = CUI_SIZE_SM);

            /* Col 4: Action */
            cui_data_grid_cell(ui);
            cui_push_id(ui, p->id);
            cui_spacer(ui);
            if (active_job) {
                if (active_job->status == WINGET_JOB_RUNNING) cui_spinner(ui, 13);
                cui_badge(ui, active_job_badge_label(active_job),
                          .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
            } else if (has_upd) {
                if (cui_button(ui, "Update", .icon = CUI_ICON_ARROW_UP,
                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                               .disabled = !actions_enabled)) {
                    enqueue_job(page, WINGET_JOB_UPGRADE, p->id, p->name, p->source);
                }
            } else if (inst) {
                cui_badge(ui, "Installed", .tone = CUI_TONE_SUCCESS, .dot = true, .size = CUI_SIZE_SM);
            } else {
                if (cui_button(ui, "Install", .icon = CUI_ICON_DOWNLOAD,
                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                               .disabled = !actions_enabled)) {
                    enqueue_job(page, WINGET_JOB_INSTALL, p->id, p->name, p->source);
                }
            }
            cui_copy_button(ui, "copy-id", p->id);
            cui_pop_id(ui);
        }
        cui_data_grid_end(ui);
    }

    if (page->search_truncated) {
        cui_muted(ui, "Showing the top 50 results. Refine your search query for more specific matches.");
    }
}

/* ---------------- Collapsible Activity Queue & Output Drawer ---------------- */

static void draw_queue_list(apps_page_state *page, cui_ctx *ui) {
    if (page->job_count == 0) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .pad = 12,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_muted(ui, "No tasks in queue.");
        }
        return;
    }

    cui_scroll(ui, .id = "apps-queue-scroll", .width = CUI_FILL, .height = CUI_FILL,
               .pad = 8, .gap = 6) {
        for (size_t i = 0; i < page->job_count; ++i) {
            const winget_job *j = &page->jobs[i];
            cui_push_id_int(ui, (int)j->job_id);
            cui_row(ui, .width = CUI_FILL, .gap = 8, .pad_x = 8, .pad_y = 6,
                    .radius = 8, .bg = CUI_COLOR_SURFACE, .border = 1,
                    .border_color = CUI_COLOR_BORDER_SUBTLE, .align = CUI_ALIGN_CENTER) {
                if (j->status == WINGET_JOB_RUNNING) {
                    cui_spinner(ui, 14);
                } else if (j->status == WINGET_JOB_SUCCEEDED) {
                    cui_icon(ui, CUI_ICON_CIRCLE_CHECK, 15, CUI_COLOR_SUCCESS);
                } else if (j->status == WINGET_JOB_FAILED) {
                    cui_icon(ui, CUI_ICON_CIRCLE_X, 15, CUI_COLOR_DANGER);
                } else if (j->status == WINGET_JOB_CANCELLED) {
                    cui_icon(ui, CUI_ICON_CIRCLE_ALERT, 15, CUI_COLOR_WARNING);
                } else {
                    cui_icon(ui, CUI_ICON_CLOCK, 15, CUI_COLOR_TEXT_MUTED);
                }

                cui_column(ui, .width = CUI_FILL, .gap = 1) {
                    char line1[192];
                    snprintf(line1, sizeof line1, "%s · %s", job_kind_verb(j->kind), j->name);
                    cui_text(ui, line1, .font = CUI_FONT_MEDIUM, .size = 12, .nowrap = true);
                    if (j->error[0]) {
                        cui_text(ui, j->error, .size = 11,
                                 .color = j->status == WINGET_JOB_FAILED
                                     ? CUI_COLOR_DANGER : CUI_COLOR_TEXT_MUTED,
                                 .nowrap = true);
                    } else {
                        cui_text(ui, j->pkg_id, .font = CUI_FONT_MONO, .size = 11,
                                 .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
                    }
                }

                if (j->status == WINGET_JOB_QUEUED) {
                    if (cui_icon_button(ui, CUI_ICON_X, .size = CUI_SIZE_SM,
                                        .tooltip = "Remove from queue")) {
                        winget_service_remove_job(page->service, j->job_id);
                    }
                } else if (j->status == WINGET_JOB_FAILED || j->status == WINGET_JOB_CANCELLED) {
                    if (cui_icon_button(ui, CUI_ICON_ROTATE_CCW, .size = CUI_SIZE_SM,
                                        .tooltip = "Retry task")) {
                        winget_service_retry_job(page->service, j->job_id);
                    }
                }
            }
            cui_pop_id(ui);
        }
    }
}

static void draw_output_drawer(apps_page_state *page, cui_ctx *ui) {
    bool show_bar = page->drawer_open || page->job_count > 0 || page->status.queue_running;
    if (!show_bar) return;

    const winget_job *running = find_running_job(page);
    size_t finished_count = 0;
    for (size_t i = 0; i < page->job_count; ++i) {
        if (page->jobs[i].status != WINGET_JOB_QUEUED &&
            page->jobs[i].status != WINGET_JOB_RUNNING) {
            finished_count++;
        }
    }

    cui_vec2 vp = cui_viewport_size(ui);
    bool split_drawer = vp.x >= 880.0f;

    cui_separator(ui);
    cui_column(ui, .width = CUI_FILL, .bg = CUI_COLOR_SURFACE_MUTED) {
        /* Drawer header bar */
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
                    snprintf(summary, sizeof summary, "%s %s (%zu of %zu)…",
                             running->kind == WINGET_JOB_INSTALL ? "Installing"
                             : running->kind == WINGET_JOB_UPGRADE ? "Updating" : "Uninstalling",
                             running->name, done_now, page->job_count);
                } else {
                    snprintf(summary, sizeof summary, "%s %s…",
                             running->kind == WINGET_JOB_INSTALL ? "Installing"
                             : running->kind == WINGET_JOB_UPGRADE ? "Updating" : "Uninstalling",
                             running->name);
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
                    snprintf(summary, sizeof summary, "Output log");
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
                cui_segmented(ui, "drawer-pane", panes, 2, &page->drawer_narrow_tab,
                              .size = CUI_SIZE_SM);
            }

            if (running) {
                if (cui_button(ui, "Cancel", .variant = CUI_BUTTON_DANGER, .size = CUI_SIZE_SM,
                               .icon = CUI_ICON_X, .tooltip = "Cancel the active winget process")) {
                    winget_service_cancel_current(page->service);
                }
                if (page->status.queued_count > 0) {
                    if (cui_button(ui, "Cancel All", .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM)) {
                        winget_service_cancel_all(page->service);
                    }
                }
            } else if (finished_count > 0) {
                if (cui_button(ui, "Clear Done", .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM)) {
                    winget_service_clear_finished(page->service);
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
                            cui_terminal_result tr = cui_terminal(ui, "apps-winget-terminal",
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
                            cui_terminal_result tr = cui_terminal(ui, "apps-winget-terminal",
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

/* ---------------- Main Apps Page Draw Entry Point ---------------- */

void apps_page_draw(apps_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    if (!page || !ui) return;
    sync_service_state(page, ui, chrome);

    float pad_x = narrow ? 14.0f : 22.0f;

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL) {
        /* Top tab bar + Refresh + Options + Output Log controls */
        cui_row(ui, .width = CUI_FILL, .pad_x = pad_x, .pad_y = 8,
                .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
            char inst_tab[32];
            char upd_tab[32];
            if (page->status.inventory_loaded) {
                snprintf(inst_tab, sizeof inst_tab, "Installed (%zu)", page->installed.count);
                snprintf(upd_tab, sizeof upd_tab, "Updates (%zu)", page->updates.count);
            } else {
                snprintf(inst_tab, sizeof inst_tab, "Installed");
                snprintf(upd_tab, sizeof upd_tab, "Updates");
            }
            const char *tab_labels[APPS_TAB_COUNT] = {
                inst_tab, upd_tab, "Discover"
            };
            static const char *const tab_icons[APPS_TAB_COUNT] = {
                CUI_ICON_PACKAGE, CUI_ICON_ARROW_UP, CUI_ICON_COMPASS
            };

            cui_box(ui, .width = CUI_FILL, .min_width = 240.0f) {
                cui_tabs(ui, "apps-tabs", tab_labels, APPS_TAB_COUNT, &page->active_tab,
                         .variant = CUI_TABS_PILL, .icons = tab_icons);
            }

            cui_row(ui, .gap = 6, .align = CUI_ALIGN_CENTER) {
                if (narrow) {
                    if (cui_icon_button(ui, CUI_ICON_REFRESH_CW, .size = CUI_SIZE_SM,
                                        .loading = page->status.inventory_busy,
                                        .tooltip = "Refresh installed apps and updates")) {
                        winget_service_request_refresh(page->service);
                        if (page->icons) app_icons_refresh_index(page->icons);
                    }
                } else {
                    if (cui_button(ui, "Refresh", .icon = CUI_ICON_REFRESH_CW,
                                   .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                                   .loading = page->status.inventory_busy,
                                   .tooltip = "Refresh installed apps and updates")) {
                        winget_service_request_refresh(page->service);
                        if (page->icons) app_icons_refresh_index(page->icons);
                    }
                }

                if (cui_icon_button(ui, CUI_ICON_SLIDERS_HORIZONTAL, .size = CUI_SIZE_SM,
                                    .tooltip = "Install & winget options")) {
                    cui_popover_toggle(ui, "apps-options-popover");
                }
                cui_popover(ui, "apps-options-popover", .placement = CUI_PLACE_BOTTOM_END,
                            .width = 290, .pad = 14, .gap = 10) {
                    cui_label(ui, "Winget options");
                    cui_switch(ui, "Silent mode (--silent)", &page->silent_mode,
                               .description = "Run installers unattended when supported");
                    cui_switch(ui, "Auto-open output log", &page->auto_open_log,
                               .description = "Show the live drawer when tasks are queued");
                    cui_separator(ui);
                    char ver_line[96];
                    if (page->status.winget_version[0]) {
                        snprintf(ver_line, sizeof ver_line, "Windows Package Manager %s",
                                 page->status.winget_version);
                    } else if (page->status.availability == WINGET_AVAIL_UNAVAILABLE) {
                        snprintf(ver_line, sizeof ver_line, "winget not detected");
                    } else {
                        snprintf(ver_line, sizeof ver_line, "Detecting winget…");
                    }
                    cui_muted(ui, ver_line);
                }

                char log_btn_label[32];
                if (page->status.queue_running) {
                    snprintf(log_btn_label, sizeof log_btn_label, "Log (%zu)###apps-log-btn",
                             page->job_count);
                } else {
                    snprintf(log_btn_label, sizeof log_btn_label, "Log###apps-log-btn");
                }
                if (narrow) {
                    if (cui_icon_button(ui, CUI_ICON_TERMINAL, .size = CUI_SIZE_SM,
                                        .selected = page->drawer_open,
                                        .tooltip = "Toggle output log")) {
                        page->drawer_open = !page->drawer_open;
                    }
                } else {
                    if (cui_button(ui, log_btn_label, .icon = CUI_ICON_TERMINAL,
                                   .variant = page->drawer_open ? CUI_BUTTON_SECONDARY : CUI_BUTTON_GHOST,
                                   .size = CUI_SIZE_SM, .selected = page->drawer_open,
                                   .tooltip = "Toggle activity queue and live output log")) {
                        page->drawer_open = !page->drawer_open;
                    }
                }
            }
        }
        cui_separator(ui);

        /* Main tab content area */
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .pad_x = pad_x, .pad_top = 12, .pad_bottom = 12, .gap = 10) {
            if (page->status.availability == WINGET_AVAIL_UNAVAILABLE) {
                cui_column(ui, .width = CUI_FILL, .gap = 8) {
                    cui_alert(ui, "Windows Package Manager (winget) not found",
                              .description = "Install Microsoft App Installer from the Microsoft Store to install, update, and search packages.",
                              .tone = CUI_TONE_WARNING);
                    cui_row(ui, .gap = 8, .wrap = true) {
                        if (cui_button(ui, "Get App Installer", .variant = CUI_BUTTON_PRIMARY,
                                       .size = CUI_SIZE_SM, .icon = CUI_ICON_EXTERNAL_LINK)) {
                            cui_app_open_url(APPS_STORE_URL);
                        }
                        if (cui_button(ui, "Retry Detection", .variant = CUI_BUTTON_SECONDARY,
                                       .size = CUI_SIZE_SM, .icon = CUI_ICON_REFRESH_CW)) {
                            winget_service_request_refresh(page->service);
                        }
                    }
                }
            }

            switch (page->active_tab) {
            case APPS_TAB_INSTALLED:
                draw_installed_tab(page, ui, chrome, narrow);
                break;
            case APPS_TAB_UPDATES:
                draw_updates_tab(page, ui, chrome, narrow);
                break;
            case APPS_TAB_DISCOVER:
                draw_discover_tab(page, ui, narrow);
                break;
            default:
                page->active_tab = APPS_TAB_INSTALLED;
                draw_installed_tab(page, ui, chrome, narrow);
                break;
            }
        }

        /* Docked collapsible activity queue & live output drawer */
        draw_output_drawer(page, ui);
    }

    if (page->icons && app_icons_is_busy(page->icons)) {
        cui_request_wakeup(ui, page->wakeup_bound ? 0.25f : 0.08f);
    }
}

/* ---------------- Command Palette Integration ---------------- */

static void cmd_refresh_apps(cui_ctx *ui, void *user) {
    (void)ui;
    apps_page_state *page = user;
    if (page && page->service) winget_service_request_refresh(page->service);
}

static void cmd_toggle_log(cui_ctx *ui, void *user) {
    (void)ui;
    apps_page_state *page = user;
    if (page) page->drawer_open = !page->drawer_open;
}

static void cmd_upgrade_all(cui_ctx *ui, void *user) {
    (void)ui;
    apps_page_state *page = user;
    if (!page || !winget_ready_for_actions(page)) return;
    for (size_t i = 0; i < page->updates.count; ++i) {
        const winget_package *p = &page->updates.items[i];
        enqueue_job(page, WINGET_JOB_UPGRADE, p->id, p->name, p->source);
    }
}

void apps_page_provide_palette_commands(apps_page_state *page, app_palette_builder *builder) {
    if (!page || !builder) return;
    app_palette_add(builder, &(app_palette_command){
        .title = "Apps: Refresh Installed & Updates",
        .icon = CUI_ICON_REFRESH_CW,
        .group = "Apps",
        .on_trigger = cmd_refresh_apps,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Apps: Toggle Output Log",
        .icon = CUI_ICON_TERMINAL,
        .group = "Apps",
        .on_trigger = cmd_toggle_log,
        .user = page,
    });
    if (page->updates.count > 0 && winget_ready_for_actions(page)) {
        app_palette_add(builder, &(app_palette_command){
            .title = "Apps: Upgrade All Packages",
            .icon = CUI_ICON_DOWNLOAD,
            .group = "Apps",
            .on_trigger = cmd_upgrade_all,
            .user = page,
        });
    }
}
