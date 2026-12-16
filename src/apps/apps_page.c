#include "apps_page.h"
#include "apps_catalog.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define APPS_TERM_TEXT_CAP  (256 * 1024)
#define APPS_TERM_LINE_CAP  4096
#define APPS_STORE_URL      "https://apps.microsoft.com/detail/9NBLGGH4NNS1"

static bool str_contains_ci(const char *text, const char *query) {
    if (!query || !query[0]) return true;
    if (!text || !text[0]) return false;
    for (; *text; ++text) {
        const char *a = text;
        const char *b = query;
        while (*a && *b && tolower((unsigned char)*a) == tolower((unsigned char)*b)) {
            ++a;
            ++b;
        }
        if (!*b) return true;
    }
    return false;
}

static int str_cmp_ci(const char *a, const char *b) {
    if (!a) a = "";
    if (!b) b = "";
    while (*a && *b) {
        int ca = tolower((unsigned char)*a);
        int cb = tolower((unsigned char)*b);
        if (ca != cb) return ca - cb;
        ++a;
        ++b;
    }
    return tolower((unsigned char)*a) - tolower((unsigned char)*b);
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

static bool ensure_view_scratch(apps_page_state *page, size_t needed) {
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

    if (!page->initial_refresh_started && !page->screenshot_mode) {
        page->initial_refresh_started = true;
        winget_service_request_refresh(page->service);
    }

    winget_service_get_status(page->service, &page->status);

    if (page->status.inventory_generation != page->synced_inv_gen) {
        page->synced_inv_gen = page->status.inventory_generation;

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

    /* Drain finished job notifications into toasts. */
    winget_job ev;
    while (winget_service_pop_event(page->service, &ev)) {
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
            if (page->icons) app_icons_refresh_index(page->icons);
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

    if (page->icons && ui) {
        app_icons_poll(page->icons, ui);
    }

    if (ui && winget_service_is_busy(page->service)) {
        cui_request_wakeup(ui, 0.08f);
    }
}

void apps_page_init(apps_page_state *page, bool screenshot_mode) {
    if (!page) return;
    memset(page, 0, sizeof *page);
    page->screenshot_mode = screenshot_mode;
    page->catalog_category = -1;
    page->discover_sort.column = -1;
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
    free(page->view_indices);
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

static void draw_app_icon(apps_page_state *page, cui_ctx *ui,
                          const char *pkg_id, const char *name,
                          const char *domain, const char *fallback_icon,
                          float size) {
    if ((!domain || !domain[0]) && pkg_id && pkg_id[0]) {
        const apps_catalog_entry *cat = apps_catalog_find_by_id(pkg_id);
        if (cat) domain = cat->domain;
    }
    cui_texture tex = app_icons_get(page->icons, pkg_id, name, domain);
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

/* ---------------- Tab 1: Curated Catalog ---------------- */

static void draw_catalog_card(apps_page_state *page, cui_ctx *ui, size_t index,
                              bool actions_enabled) {
    const apps_catalog_entry *entry = apps_catalog_get(index);
    if (!entry) return;

    const apps_category_info *cinfo = apps_catalog_category_info(entry->category);
    const winget_package *inst = find_pkg_by_id(&page->installed, entry->id);
    const winget_package *upd = find_pkg_by_id(&page->updates, entry->id);
    const winget_job *active_job = find_active_job_for_id(page, entry->id);

    bool is_installed = (inst != NULL);
    bool has_update = (upd != NULL) || (inst && inst->available[0] != '\0');
    bool *sel = &page->catalog_selected[index];

    cui_push_id_int(ui, (int)index);
    cui_card(ui, .pad = 12, .gap = 8, .selected = *sel) {
        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
            cui_checkbox(ui, "##sel", sel);
            draw_app_icon(page, ui, entry->id, entry->name, entry->domain, cinfo->icon, 26.0f);
            cui_text(ui, entry->name, .font = CUI_FONT_MEDIUM, .nowrap = true, .width = CUI_FILL);
            if (active_job) {
                cui_row(ui, .gap = 4, .align = CUI_ALIGN_CENTER) {
                    if (active_job->status == WINGET_JOB_RUNNING) cui_spinner(ui, 12);
                    cui_badge(ui, active_job_badge_label(active_job),
                              .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
                }
            } else if (has_update) {
                cui_badge(ui, "Update", .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
            } else if (is_installed) {
                cui_badge(ui, "Installed", .tone = CUI_TONE_SUCCESS, .dot = true, .size = CUI_SIZE_SM);
            }
        }

        cui_text(ui, entry->description, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
        cui_spacer(ui);

        cui_row(ui, .width = CUI_FILL, .min_height = 30, .gap = 8, .align = CUI_ALIGN_CENTER) {
            cui_text(ui, entry->id, .font = CUI_FONT_MONO, .size = 11,
                     .color = CUI_COLOR_TEXT_MUTED, .nowrap = true, .width = CUI_FILL);
            if (!active_job) {
                if (has_update) {
                    if (cui_button(ui, "Update", .icon = CUI_ICON_ARROW_UP,
                                   .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                                   .disabled = !actions_enabled)) {
                        enqueue_job(page, WINGET_JOB_UPGRADE, entry->id, entry->name, "winget");
                    }
                } else if (is_installed) {
                    cui_text(ui, inst->version, .font = CUI_FONT_MONO, .size = 11,
                             .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
                } else {
                    if (cui_button(ui, "Install", .icon = CUI_ICON_DOWNLOAD,
                                   .variant = CUI_BUTTON_OUTLINE, .size = CUI_SIZE_SM,
                                   .disabled = !actions_enabled)) {
                        enqueue_job(page, WINGET_JOB_INSTALL, entry->id, entry->name, "winget");
                    }
                }
            }
        }
    }
    cui_pop_id(ui);
}

static void draw_catalog_tab(apps_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    bool actions_enabled = winget_ready_for_actions(page);
    size_t total = apps_catalog_count();
    if (total > APPS_CATALOG_MAX) total = APPS_CATALOG_MAX;

    size_t sel_total = 0;
    size_t sel_to_install = 0;
    size_t sel_to_upgrade = 0;
    size_t sel_installed = 0;
    for (size_t i = 0; i < total; ++i) {
        if (!page->catalog_selected[i]) continue;
        const apps_catalog_entry *e = apps_catalog_get(i);
        const winget_package *inst = find_pkg_by_id(&page->installed, e->id);
        const winget_package *upd = find_pkg_by_id(&page->updates, e->id);
        bool has_upd = (upd != NULL) || (inst && inst->available[0] != '\0');
        sel_total++;
        if (!inst) sel_to_install++;
        else {
            sel_installed++;
            if (has_upd) sel_to_upgrade++;
        }
    }

    /* Search & selection actions toolbar */
    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
        cui_box(ui, .width = CUI_FILL, .min_width = narrow ? 180.0f : 220.0f) {
            draw_search_input(page, ui, "apps-catalog-search",
                              page->catalog_filter, sizeof page->catalog_filter,
                              "Filter curated apps by name, category, or ID…", NULL);
        }

        if (sel_total > 0) {
            char label[64];
            if (sel_to_install > 0) {
                snprintf(label, sizeof label, "Install Selected (%zu)###cat-install", sel_to_install);
                if (cui_button(ui, label, .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM,
                               .icon = CUI_ICON_DOWNLOAD, .disabled = !actions_enabled)) {
                    size_t queued = 0;
                    for (size_t i = 0; i < total; ++i) {
                        if (!page->catalog_selected[i]) continue;
                        const apps_catalog_entry *e = apps_catalog_get(i);
                        if (!find_pkg_by_id(&page->installed, e->id)) {
                            if (enqueue_job(page, WINGET_JOB_INSTALL, e->id, e->name, "winget")) {
                                queued++;
                            }
                        }
                        page->catalog_selected[i] = false;
                    }
                    if (queued > 0) {
                        snprintf(label, sizeof label, "Queued %zu app%s for install.",
                                 queued, queued == 1 ? "" : "s");
                        app_chrome_notify(chrome, ui, label, CUI_TONE_INFO);
                    }
                }
            }
            if (sel_to_upgrade > 0) {
                snprintf(label, sizeof label, "Update Selected (%zu)###cat-upgrade", sel_to_upgrade);
                if (cui_button(ui, label, .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                               .icon = CUI_ICON_ARROW_UP, .disabled = !actions_enabled)) {
                    size_t queued = 0;
                    for (size_t i = 0; i < total; ++i) {
                        if (!page->catalog_selected[i]) continue;
                        const apps_catalog_entry *e = apps_catalog_get(i);
                        const winget_package *inst = find_pkg_by_id(&page->installed, e->id);
                        const winget_package *upd = find_pkg_by_id(&page->updates, e->id);
                        if (upd || (inst && inst->available[0])) {
                            if (enqueue_job(page, WINGET_JOB_UPGRADE, e->id, e->name, "winget")) {
                                queued++;
                            }
                        }
                        page->catalog_selected[i] = false;
                    }
                    if (queued > 0) {
                        snprintf(label, sizeof label, "Queued %zu app%s for update.",
                                 queued, queued == 1 ? "" : "s");
                        app_chrome_notify(chrome, ui, label, CUI_TONE_INFO);
                    }
                }
            }
            if (sel_installed > 0) {
                snprintf(label, sizeof label, "Uninstall (%zu)###cat-uninstall", sel_installed);
                if (cui_button(ui, label, .variant = CUI_BUTTON_OUTLINE, .size = CUI_SIZE_SM,
                               .icon = CUI_ICON_TRASH_2, .disabled = !actions_enabled)) {
                    cui_popover_open(ui, "cat-uninstall-confirm");
                }
                char confirm_title[64];
                snprintf(confirm_title, sizeof confirm_title, "Uninstall %zu selected app%s?",
                         sel_installed, sel_installed == 1 ? "" : "s");
                if (cui_confirm_popover(ui, "cat-uninstall-confirm",
                                        .title = confirm_title,
                                        .description = "Selected installed apps will be removed via winget.",
                                        .confirm_label = "Uninstall",
                                        .danger = true)) {
                    for (size_t i = 0; i < total; ++i) {
                        if (!page->catalog_selected[i]) continue;
                        const apps_catalog_entry *e = apps_catalog_get(i);
                        const winget_package *inst = find_pkg_by_id(&page->installed, e->id);
                        if (inst) {
                            enqueue_job(page, WINGET_JOB_UNINSTALL, inst->id, e->name, inst->source);
                        }
                        page->catalog_selected[i] = false;
                    }
                }
            }
            if (cui_button(ui, "Clear", .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM)) {
                memset(page->catalog_selected, 0, sizeof page->catalog_selected);
            }
        }
    }

    /* Category filter chips */
    cui_row(ui, .width = CUI_FILL, .gap = 6, .wrap = true) {
        bool all_on = (page->catalog_category < 0);
        if (cui_chip(ui, "All", &all_on)) {
            page->catalog_category = -1;
        }
        for (int c = 0; c < APPS_CAT_COUNT; ++c) {
            const apps_category_info *info = apps_catalog_category_info((apps_category)c);
            bool on = (page->catalog_category == c);
            if (cui_chip(ui, info->label, &on, .icon = info->icon)) {
                page->catalog_category = on ? c : -1;
            }
        }
    }

    /* Scrollable categorized app cards */
    cui_scroll(ui, .id = "apps-catalog-scroll", .width = CUI_FILL, .height = CUI_FILL,
               .gap = 16, .fade_edges = true) {
        size_t total_matches = 0;
        bool grouping = (page->catalog_category < 0 && !page->catalog_filter[0]);

        if (grouping) {
            for (int c = 0; c < APPS_CAT_COUNT; ++c) {
                const apps_category_info *info = apps_catalog_category_info((apps_category)c);
                size_t cat_count = 0;
                size_t cat_selected = 0;
                for (size_t i = 0; i < total; ++i) {
                    const apps_catalog_entry *e = apps_catalog_get(i);
                    if (e->category == (apps_category)c) {
                        cat_count++;
                        if (page->catalog_selected[i]) cat_selected++;
                    }
                }
                if (cat_count == 0) continue;
                total_matches += cat_count;

                cui_push_id_int(ui, c);
                cui_column(ui, .width = CUI_FILL, .gap = 8) {
                    cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                        cui_icon(ui, info->icon, 15, CUI_COLOR_TEXT_SECONDARY);
                        cui_label(ui, info->label);
                        char cnt[16];
                        snprintf(cnt, sizeof cnt, "%zu", cat_count);
                        cui_badge(ui, cnt, .size = CUI_SIZE_SM);
                        cui_spacer(ui);
                        bool all_cat_sel = (cat_selected == cat_count);
                        if (cui_button(ui, all_cat_sel ? "Deselect all" : "Select all",
                                       .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM)) {
                            for (size_t i = 0; i < total; ++i) {
                                if (apps_catalog_get(i)->category == (apps_category)c) {
                                    page->catalog_selected[i] = !all_cat_sel;
                                }
                            }
                        }
                    }
                    cui_box(ui, .dir = CUI_GRID, .columns = 3, .min_column_width = 250, .gap = 10) {
                        for (size_t i = 0; i < total; ++i) {
                            if (apps_catalog_get(i)->category == (apps_category)c) {
                                draw_catalog_card(page, ui, i, actions_enabled);
                            }
                        }
                    }
                }
                cui_pop_id(ui);
            }
        } else {
            for (size_t i = 0; i < total; ++i) {
                const apps_catalog_entry *e = apps_catalog_get(i);
                if (page->catalog_category >= 0 && e->category != (apps_category)page->catalog_category)
                    continue;
                const apps_category_info *cinfo = apps_catalog_category_info(e->category);
                if (!str_contains_ci(e->name, page->catalog_filter) &&
                    !str_contains_ci(e->id, page->catalog_filter) &&
                    !str_contains_ci(e->description, page->catalog_filter) &&
                    !str_contains_ci(cinfo->label, page->catalog_filter)) {
                    continue;
                }
                total_matches++;
            }

            if (total_matches > 0) {
                cui_box(ui, .dir = CUI_GRID, .columns = 3, .min_column_width = 250, .gap = 10) {
                    for (size_t i = 0; i < total; ++i) {
                        const apps_catalog_entry *e = apps_catalog_get(i);
                        if (page->catalog_category >= 0 &&
                            e->category != (apps_category)page->catalog_category)
                            continue;
                        const apps_category_info *cinfo = apps_catalog_category_info(e->category);
                        if (!str_contains_ci(e->name, page->catalog_filter) &&
                            !str_contains_ci(e->id, page->catalog_filter) &&
                            !str_contains_ci(e->description, page->catalog_filter) &&
                            !str_contains_ci(cinfo->label, page->catalog_filter)) {
                            continue;
                        }
                        draw_catalog_card(page, ui, i, actions_enabled);
                    }
                }
            }
        }

        if (total_matches == 0) {
            cui_column(ui, .width = CUI_FILL, .pad_y = 32, .align = CUI_ALIGN_CENTER) {
                if (cui_empty_state(ui, "No matching apps in catalog",
                                    .icon = CUI_ICON_SEARCH,
                                    .description = "Try clearing the filter or search the full winget catalog in Discover.",
                                    .action = "Search in Discover")) {
                    snprintf(page->discover_query, sizeof page->discover_query, "%s", page->catalog_filter);
                    page->active_tab = APPS_TAB_DISCOVER;
                    if (page->discover_query[0] && actions_enabled) {
                        winget_service_request_search(page->service, page->discover_query, "");
                    }
                }
            }
        }
    }
}

/* ---------------- Tab 2: Installed Apps ---------------- */

static bool matches_source_filter(const char *src, int filter) {
    if (filter == 0) return true;
    if (filter == 1) return winget_str_eq_ci(src, "winget");
    if (filter == 2) return winget_str_eq_ci(src, "msstore");
    return !src || !src[0];
}

static void draw_installed_tab(apps_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    bool actions_enabled = winget_ready_for_actions(page);

    if (!ensure_bool_array(&page->installed_sel, &page->installed_sel_cap, page->installed.count))
        return;
    if (!ensure_view_scratch(page, page->installed.count))
        return;

    size_t view_count = 0;
    size_t sel_count = 0;
    size_t sel_upgradeable = 0;
    for (size_t i = 0; i < page->installed.count; ++i) {
        const winget_package *p = &page->installed.items[i];
        if (page->installed_sel[i]) {
            sel_count++;
            if (p->available[0]) sel_upgradeable++;
        }
        if (!matches_source_filter(p->source, page->installed_source_filter)) continue;
        if (!str_contains_ci(p->name, page->installed_filter) &&
            !str_contains_ci(p->id, page->installed_filter) &&
            !str_contains_ci(p->version, page->installed_filter) &&
            !str_contains_ci(source_display_name(p->source), page->installed_filter)) {
            continue;
        }
        page->view_indices[view_count++] = (int)i;
    }

    sort_view_indices(&page->installed, page->view_indices, view_count,
                      page->installed_sort.column, page->installed_sort.descending);

    for (size_t r = 0; r < view_count; ++r) {
        page->view_sel[r] = page->installed_sel[page->view_indices[r]];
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
            const winget_package *p = &page->installed.items[page->view_indices[r]];
            const winget_job *active_job = find_active_job_for_id(page, p->id);

            cui_data_grid_row(ui, r);

            /* Col 0: Name */
            cui_data_grid_cell(ui);
            draw_app_icon(page, ui, p->id, p->name, NULL, CUI_ICON_PACKAGE, 22.0f);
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
        page->installed_sel[page->view_indices[r]] = page->view_sel[r];
    }
}

/* ---------------- Tab 3: Available Updates ---------------- */

static void draw_updates_tab(apps_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    bool actions_enabled = winget_ready_for_actions(page);

    if (!ensure_bool_array(&page->updates_sel, &page->updates_sel_cap, page->updates.count))
        return;
    if (!ensure_view_scratch(page, page->updates.count))
        return;

    size_t view_count = 0;
    size_t sel_count = 0;
    for (size_t i = 0; i < page->updates.count; ++i) {
        const winget_package *p = &page->updates.items[i];
        if (page->updates_sel[i]) sel_count++;
        if (!str_contains_ci(p->name, page->updates_filter) &&
            !str_contains_ci(p->id, page->updates_filter) &&
            !str_contains_ci(p->version, page->updates_filter) &&
            !str_contains_ci(p->available, page->updates_filter)) {
            continue;
        }
        page->view_indices[view_count++] = (int)i;
    }

    int sort_col = page->updates_sort.column;
    if (sort_col == 4) sort_col = 3; /* Source column index in comparator */
    sort_view_indices(&page->updates, page->view_indices, view_count,
                      sort_col, page->updates_sort.descending);

    for (size_t r = 0; r < view_count; ++r) {
        page->view_sel[r] = page->updates_sel[page->view_indices[r]];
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
            const winget_package *p = &page->updates.items[page->view_indices[r]];
            const winget_job *active_job = find_active_job_for_id(page, p->id);

            cui_data_grid_row(ui, r);

            /* Col 0: Name */
            cui_data_grid_cell(ui);
            draw_app_icon(page, ui, p->id, p->name, NULL, CUI_ICON_PACKAGE, 22.0f);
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
        page->updates_sel[page->view_indices[r]] = page->view_sel[r];
    }
}

/* ---------------- Tab 4: Discover (winget search) ---------------- */

static const char *discover_source_arg(int idx) {
    if (idx == 1) return "winget";
    if (idx == 2) return "msstore";
    return "";
}

static void trigger_discover_search(apps_page_state *page) {
    if (!page->service || !page->discover_query[0]) return;
    winget_service_request_search(page->service, page->discover_query,
                                  discover_source_arg(page->discover_source));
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

    if (page->status.search_error[0]) {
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

    if (!page->status.search_completed) {
        static const char *const suggestions[] = {
            "browser", "terminal", "editor", "media", "archive", "pdf", "git", "notes"
        };
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 14,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_empty_state(ui, "Search Windows Package Manager",
                            .icon = CUI_ICON_COMPASS,
                            .description = "Find any application from winget or Microsoft Store by name, tag, or package ID.");
            cui_row(ui, .gap = 6, .wrap = true, .justify = CUI_JUSTIFY_CENTER) {
                for (size_t i = 0; i < sizeof suggestions / sizeof suggestions[0]; ++i) {
                    if (cui_button(ui, suggestions[i], .variant = CUI_BUTTON_OUTLINE,
                                   .size = CUI_SIZE_SM, .icon = CUI_ICON_SEARCH,
                                   .disabled = !actions_enabled)) {
                        snprintf(page->discover_query, sizeof page->discover_query, "%s", suggestions[i]);
                        trigger_discover_search(page);
                    }
                }
            }
        }
        return;
    }

    if (page->search_results.count == 0) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_empty_state(ui, "No packages found",
                            .icon = CUI_ICON_SEARCH,
                            .description = "Try a shorter keyword, publisher name, or exact winget package ID.");
        }
        return;
    }

    if (!ensure_view_scratch(page, page->search_results.count)) return;
    for (size_t i = 0; i < page->search_results.count; ++i) {
        page->view_indices[i] = (int)i;
    }
    if (page->discover_sort.column >= 0) {
        sort_view_indices(&page->search_results, page->view_indices, page->search_results.count,
                          page->discover_sort.column, page->discover_sort.descending);
    }

    static const cui_grid_column cols[] = {
        { "Name",       240, CUI_TEXT_LEFT, true,  false, 0 },
        { "Package ID", 220, CUI_TEXT_LEFT, true,  false, 1 },
        { "Version",    115, CUI_TEXT_LEFT, false, false, 2 },
        { "Source",      90, CUI_TEXT_LEFT, true,  false, 3 },
        { "Action",     140, CUI_TEXT_END,  false, true,  0 },
    };

    int first = 0, last = 0;
    if (cui_data_grid_begin(ui, "apps-discover-grid", cols, 5, (int)page->search_results.count,
                            &first, &last, .height = CUI_FILL, .row_height = 42, .striped = true,
                            .sort = &page->discover_sort)) {
        for (int r = first; r < last; ++r) {
            const winget_package *p = &page->search_results.items[page->view_indices[r]];
            const winget_package *inst = find_pkg_by_id(&page->installed, p->id);
            const winget_package *upd = find_pkg_by_id(&page->updates, p->id);
            const winget_job *active_job = find_active_job_for_id(page, p->id);
            bool has_upd = (upd != NULL) || (inst && inst->available[0] != '\0');

            cui_data_grid_row(ui, r);

            /* Col 0: Name */
            cui_data_grid_cell(ui);
            draw_app_icon(page, ui, p->id, p->name, NULL, CUI_ICON_PACKAGE, 22.0f);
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
                "Catalog", inst_tab, upd_tab, "Discover"
            };
            static const char *const tab_icons[APPS_TAB_COUNT] = {
                CUI_ICON_GRID_3X3, CUI_ICON_PACKAGE, CUI_ICON_ARROW_UP, CUI_ICON_COMPASS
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
            case APPS_TAB_CATALOG:
                draw_catalog_tab(page, ui, chrome, narrow);
                break;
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
                page->active_tab = APPS_TAB_CATALOG;
                draw_catalog_tab(page, ui, chrome, narrow);
                break;
            }
        }

        /* Docked collapsible activity queue & live output drawer */
        draw_output_drawer(page, ui);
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
