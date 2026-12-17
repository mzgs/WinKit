#include "bloat_page.h"
#include "platform.h"
#include <cui/cui_app.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BLOAT_TERM_TEXT_CAP  (256 * 1024)
#define BLOAT_TERM_LINE_CAP  4096

/* ---------------- Memory & lookup helpers ---------------- */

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

static bool ensure_view_scratch(bloat_page_state *page, size_t needed) {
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

static cui_tone tier_tone(bloat_tier tier) {
    switch (tier) {
    case BLOAT_TIER_RECOMMENDED: return CUI_TONE_WARNING;
    case BLOAT_TIER_OPTIONAL:    return CUI_TONE_INFO;
    case BLOAT_TIER_CAUTION:     return CUI_TONE_DANGER;
    case BLOAT_TIER_PROTECTED:   return CUI_TONE_NEUTRAL;
    default:                     return CUI_TONE_NEUTRAL;
    }
}

static const bloat_job *find_active_job(const bloat_page_state *page,
                                        bloat_job_kind kind, const char *target_id) {
    if (!page || !target_id || !target_id[0]) return NULL;
    for (size_t i = 0; i < page->job_count; ++i) {
        const bloat_job *j = &page->jobs[i];
        if ((j->status == BLOAT_JOB_QUEUED || j->status == BLOAT_JOB_RUNNING) &&
            j->kind == kind && bloat_str_eq_ci(j->target_id, target_id)) {
            return j;
        }
    }
    return NULL;
}

static const bloat_job *find_running_job(const bloat_page_state *page) {
    for (size_t i = 0; i < page->job_count; ++i) {
        if (page->jobs[i].status == BLOAT_JOB_RUNNING) return &page->jobs[i];
    }
    return NULL;
}

static const bloat_app *find_app_by_full_name(const bloat_page_state *page, const char *full_name) {
    if (!page || !full_name || !full_name[0]) return NULL;
    for (size_t i = 0; i < page->apps.count; ++i) {
        if (bloat_str_eq_ci(page->apps.items[i].full_name, full_name)) {
            return &page->apps.items[i];
        }
    }
    return NULL;
}

static void trigger_relaunch_admin(cui_ctx *ui, app_chrome *chrome) {
    bool cancelled = false;
    const char *settings_path = chrome ? chrome->cli.settings_path : NULL;
    bool sw = chrome ? chrome->cli.software_renderer : false;
    if (app_relaunch_as_admin("bloat", settings_path, sw, &cancelled)) {
        cui_app_quit(NULL);
    } else if (chrome && ui) {
        app_chrome_notify(chrome, ui,
                          cancelled ? "Administrator elevation cancelled."
                                    : "Could not restart WinKit as Administrator.",
                          cancelled ? CUI_TONE_INFO : CUI_TONE_DANGER);
    }
}

static void maybe_enqueue_restore_point(bloat_page_state *page) {
    if (!page || !page->service) return;
    if (page->create_restore_point && page->status.is_admin && !page->restore_point_created_session) {
        if (bloat_service_enqueue_restore_point(page->service, NULL)) {
            page->restore_point_created_session = true;
        }
    }
}

static bool enqueue_app_removal(bloat_page_state *page, const bloat_app *app) {
    if (!page || !page->service || !app) return false;
    if (app->tier == BLOAT_TIER_PROTECTED || app->non_removable) return false;
    maybe_enqueue_restore_point(page);
    bool ok = bloat_service_enqueue_remove_app(page->service, app,
                                               page->deprovision_all_users && page->status.is_admin,
                                               NULL);
    if (ok && page->auto_open_log) page->drawer_open = true;
    return ok;
}

static bool enqueue_feature_removal(bloat_page_state *page, const bloat_feature *feat) {
    if (!page || !page->service || !feat || !page->status.is_admin) return false;
    maybe_enqueue_restore_point(page);
    bool ok = bloat_service_enqueue_remove_feature(page->service, feat, NULL);
    if (ok && page->auto_open_log) page->drawer_open = true;
    return ok;
}

static size_t select_preset_apps(bloat_page_state *page, uint32_t preset_bit, bool additive) {
    if (!page || !ensure_bool_array(&page->apps_sel, &page->apps_sel_cap, page->apps.count)) return 0;
    size_t matched = 0;
    for (size_t i = 0; i < page->apps.count; ++i) {
        const bloat_app *a = &page->apps.items[i];
        bool hit = (a->tier != BLOAT_TIER_PROTECTED) && ((a->presets & preset_bit) != 0);
        if (hit) {
            page->apps_sel[i] = true;
            matched++;
        } else if (!additive) {
            page->apps_sel[i] = false;
        }
    }
    return matched;
}

/* ---------------- Sorting ---------------- */

typedef struct {
    const bloat_app_list *apps;
    const bloat_feature_list *feats;
    const bloat_startup_list *startup;
    int col;
    bool desc;
} bloat_sort_ctx;

static bloat_sort_ctx g_bloat_sort;

static int cmp_app_indices(const void *pa, const void *pb) {
    const bloat_app *a = &g_bloat_sort.apps->items[*(const int *)pa];
    const bloat_app *b = &g_bloat_sort.apps->items[*(const int *)pb];
    int cmp = 0;
    switch (g_bloat_sort.col) {
    case 0: cmp = _stricmp(a->display_name, b->display_name); break;
    case 1: cmp = _stricmp(a->category, b->category); break;
    case 2: cmp = _stricmp(a->publisher, b->publisher); break;
    case 3:
    default:
        cmp = (int)a->tier - (int)b->tier;
        break;
    }
    if (cmp == 0) cmp = _stricmp(a->display_name, b->display_name);
    return g_bloat_sort.desc ? -cmp : cmp;
}

static int cmp_feature_indices(const void *pa, const void *pb) {
    const bloat_feature *a = &g_bloat_sort.feats->items[*(const int *)pa];
    const bloat_feature *b = &g_bloat_sort.feats->items[*(const int *)pb];
    int cmp = 0;
    switch (g_bloat_sort.col) {
    case 0: cmp = _stricmp(a->display_name, b->display_name); break;
    case 1: cmp = (int)a->tier - (int)b->tier; break;
    case 2:
    default: cmp = _stricmp(a->name, b->name); break;
    }
    if (cmp == 0) cmp = _stricmp(a->display_name, b->display_name);
    return g_bloat_sort.desc ? -cmp : cmp;
}

static int cmp_startup_indices(const void *pa, const void *pb) {
    const bloat_startup *a = &g_bloat_sort.startup->items[*(const int *)pa];
    const bloat_startup *b = &g_bloat_sort.startup->items[*(const int *)pb];
    int cmp = 0;
    switch (g_bloat_sort.col) {
    case 0: cmp = _stricmp(a->name, b->name); break;
    case 1: cmp = _stricmp(a->location, b->location); break;
    case 2: cmp = (a->enabled ? 0 : 1) - (b->enabled ? 0 : 1); break;
    default: cmp = _stricmp(a->name, b->name); break;
    }
    if (cmp == 0) cmp = _stricmp(a->name, b->name);
    return g_bloat_sort.desc ? -cmp : cmp;
}

/* ---------------- Service synchronization ---------------- */

static void sync_apps_selection(const bloat_app_list *old_list, const bool *old_sel,
                                const bloat_app_list *new_list,
                                bool **sel_ptr, size_t *sel_cap) {
    if (!ensure_bool_array(sel_ptr, sel_cap, new_list->count)) return;
    bool *next_sel = new_list->count > 0 ? calloc(new_list->count, sizeof(bool)) : NULL;
    if (next_sel && old_list && old_sel) {
        for (size_t i = 0; i < new_list->count; ++i) {
            if (new_list->items[i].tier == BLOAT_TIER_PROTECTED) continue;
            for (size_t j = 0; j < old_list->count; ++j) {
                if (old_sel[j] && bloat_str_eq_ci(new_list->items[i].full_name, old_list->items[j].full_name)) {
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

static void sync_service_state(bloat_page_state *page, cui_ctx *ui, app_chrome *chrome,
                               bool start_if_needed) {
    if (!page || !page->service) return;

    if (start_if_needed && !page->initial_scan_started && !page->screenshot_mode) {
        page->initial_scan_started = true;
        bloat_service_request_apps_scan(page->service);
    }

    bloat_service_get_status(page->service, &page->status);

    if (page->status.apps_generation != page->synced_apps_gen) {
        page->synced_apps_gen = page->status.apps_generation;
        bloat_app_list next;
        bloat_app_list_init(&next);
        if (bloat_service_copy_apps(page->service, &next)) {
            sync_apps_selection(&page->apps, page->apps_sel, &next, &page->apps_sel, &page->apps_sel_cap);
            bloat_app_list_free(&page->apps);
            page->apps = next;
        } else {
            bloat_app_list_free(&next);
        }
    }

    if (page->status.features_generation != page->synced_features_gen) {
        page->synced_features_gen = page->status.features_generation;
        bloat_feature_list next;
        bloat_feature_list_init(&next);
        if (bloat_service_copy_features(page->service, &next)) {
            if (ensure_bool_array(&page->features_sel, &page->features_sel_cap, next.count) && next.count > 0) {
                memset(page->features_sel, 0, next.count * sizeof(bool));
            }
            bloat_feature_list_free(&page->features);
            page->features = next;
        } else {
            bloat_feature_list_free(&next);
        }
    }

    if (page->status.startup_generation != page->synced_startup_gen) {
        page->synced_startup_gen = page->status.startup_generation;
        bloat_service_copy_startup(page->service, &page->startup);
    }

    if (page->status.queue_generation != page->synced_queue_gen) {
        page->synced_queue_gen = page->status.queue_generation;
        page->job_count = bloat_service_copy_jobs(page->service, page->jobs, BLOAT_MAX_JOBS);
    }

    char chunk[4096];
    for (int iter = 0; iter < 16; ++iter) {
        size_t got = bloat_service_drain_output(page->service, chunk, sizeof chunk);
        if (got == 0) break;
        if (page->term_text && page->term_lines) {
            cui_terminal_write(&page->term, chunk, (int)got);
            page->has_term_output = true;
        }
    }

    bloat_job ev;
    while (bloat_service_pop_event(page->service, &ev)) {
        if (!chrome || !ui) continue;
        char msg[256];
        if (ev.status == BLOAT_JOB_SUCCEEDED) {
            snprintf(msg, sizeof msg, "Removed: %s.", ev.name);
            app_chrome_notify(chrome, ui, msg, CUI_TONE_SUCCESS);
        } else if (ev.status == BLOAT_JOB_CANCELLED) {
            snprintf(msg, sizeof msg, "Cancelled: %s.", ev.name);
            app_chrome_notify(chrome, ui, msg, CUI_TONE_WARNING);
        } else if (ev.status == BLOAT_JOB_FAILED) {
            snprintf(msg, sizeof msg, "Failed: %s — %s",
                     ev.name, ev.error[0] ? ev.error : "See output log.");
            app_chrome_notify(chrome, ui, msg, CUI_TONE_DANGER);
        }
    }

    if (ui && bloat_service_is_busy(page->service)) {
        cui_request_wakeup(ui, 0.08f);
    }
}

/* ---------------- Lifecycle ---------------- */

void bloat_page_init(bloat_page_state *page, bool screenshot_mode) {
    if (!page) return;
    memset(page, 0, sizeof *page);
    page->screenshot_mode = screenshot_mode;
    page->active_tab = BLOAT_TAB_APPS;
    page->apps_tier_filter = 1; /* Removable apps by default, sorted by tier so Bloatware rises to top */
    page->apps_sort.column = 3;
    page->apps_sort.descending = false;
    page->features_sort.column = 1;
    page->startup_sort.column = 2;
    page->deprovision_all_users = true;
    page->create_restore_point = true;
    page->auto_open_log = true;

    bloat_app_list_init(&page->apps);
    bloat_feature_list_init(&page->features);
    bloat_startup_list_init(&page->startup);

    page->term_text = malloc(BLOAT_TERM_TEXT_CAP);
    page->term_lines = malloc(BLOAT_TERM_LINE_CAP * sizeof *page->term_lines);
    if (page->term_text && page->term_lines) {
        cui_terminal_init(&page->term, page->term_text, BLOAT_TERM_TEXT_CAP,
                          page->term_lines, BLOAT_TERM_LINE_CAP);
        cui_terminal_printf(&page->term,
                            "\x1b[2mReady. App removal, WinGet uninstalls, and deprovisioning logs stream here.\x1b[0m\n");
    }

    page->service = bloat_service_create();
    if (page->service) {
        bloat_service_refresh_startup(page->service);
        bloat_service_get_status(page->service, &page->status);
        bloat_service_copy_startup(page->service, &page->startup);
        page->synced_startup_gen = page->status.startup_generation;
    }
}

void bloat_page_shutdown(bloat_page_state *page) {
    if (!page) return;
    if (page->service) {
        bloat_service_destroy(page->service);
        page->service = NULL;
    }
    bloat_app_list_free(&page->apps);
    bloat_feature_list_free(&page->features);
    bloat_startup_list_free(&page->startup);
    free(page->apps_sel);
    free(page->features_sel);
    free(page->view_indices);
    free(page->view_sel);
    free(page->term_text);
    free(page->term_lines);
    memset(page, 0, sizeof *page);
}

void bloat_page_tick_background(bloat_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    sync_service_state(page, ui, chrome, false);
}

void bloat_page_focus_search(bloat_page_state *page) {
    if (page) page->focus_search_pending = true;
}

const char *bloat_page_sidebar_badge(bloat_page_state *page) {
    if (!page || !page->status.apps_loaded || page->status.default_preset_count == 0) return NULL;
    snprintf(page->badge_buf, sizeof page->badge_buf, "%zu", page->status.default_preset_count);
    return page->badge_buf;
}

static void draw_search_box(bloat_page_state *page, cui_ctx *ui, const char *id,
                            char *buf, size_t cap, const char *placeholder) {
    cui_search(ui, id, buf, cap, .placeholder = placeholder, .width = CUI_FILL);
    if (page->focus_search_pending) {
        cui_set_focus(ui, cui_last_id(ui));
        page->focus_search_pending = false;
    }
}

/* ---------------- Tab 1: Preinstalled Apps ---------------- */

static void draw_apps_tab(bloat_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    if (!narrow) {
        cui_box(ui, .dir = CUI_GRID, .columns = 3, .min_column_width = 185.0f, .gap = 10) {
            cui_card(ui, .pad = 10, .gap = 4) {
                cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
                    cui_icon(ui, CUI_ICON_TRASH_2, 15, CUI_COLOR_WARNING);
                    cui_text(ui, "Default Bloatware", .font = CUI_FONT_MEDIUM, .size = 13, .nowrap = true);
                    cui_spacer(ui);
                    if (page->status.apps_busy) cui_spinner(ui, 13);
                }
                char num[32];
                snprintf(num, sizeof num, page->status.apps_loaded ? "%zu" : "—",
                         page->status.default_preset_count);
                cui_text(ui, num, .font = CUI_FONT_DISPLAY, .size = 20, .tabular = true);
                char meta[96];
                snprintf(meta, sizeof meta, "%zu OEM · %zu Xbox apps detected",
                         page->status.oem_preset_count, page->status.xbox_preset_count);
                cui_text(ui, meta, .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
            }
            cui_card(ui, .pad = 10, .gap = 4) {
                cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
                    cui_icon(ui, CUI_ICON_PACKAGE, 15, CUI_COLOR_TEXT_SECONDARY);
                    cui_text(ui, "Store / Appx & WinGet", .font = CUI_FONT_MEDIUM, .size = 13, .nowrap = true);
                }
                char num[48];
                if (page->status.apps_loaded) {
                    snprintf(num, sizeof num, "%zu installed", page->apps.count);
                } else {
                    snprintf(num, sizeof num, "%s", page->status.apps_busy ? "Scanning…" : "Not scanned");
                }
                cui_text(ui, num, .font = CUI_FONT_DISPLAY, .size = 18, .tabular = true, .nowrap = true);
                char meta[80];
                snprintf(meta, sizeof meta, "%zu provisioned for all new users",
                         page->status.provisioned_count);
                cui_text(ui, meta, .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
            }
            cui_card(ui, .pad = 10, .gap = 4) {
                cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
                    cui_icon(ui, CUI_ICON_SHIELD, 15, CUI_COLOR_SUCCESS);
                    cui_text(ui, "Safety Guard", .font = CUI_FONT_MEDIUM, .size = 13, .nowrap = true);
                    cui_spacer(ui);
                    cui_badge(ui, page->status.is_admin ? "Admin" : "Standard",
                              .tone = page->status.is_admin ? CUI_TONE_SUCCESS : CUI_TONE_NEUTRAL,
                              .dot = page->status.is_admin, .size = CUI_SIZE_SM);
                }
                cui_text(ui, "Core runtimes guarded",
                         .font = CUI_FONT_MEDIUM, .size = 13, .nowrap = true);
                cui_text(ui, page->status.is_admin
                             ? "All Users + deprovision ready"
                             : "Elevate for All Users & Features",
                         .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
            }
        }
    }

    /* Win11Debloat-inspired Quick Selection Presets strip */
    cui_row(ui, .width = CUI_FILL, .pad_x = 12, .pad_y = 7, .gap = 6, .radius = 8,
            .bg = CUI_COLOR_SURFACE, .border = 1, .border_color = CUI_COLOR_BORDER_SUBTLE,
            .align = CUI_ALIGN_CENTER, .wrap = true) {
        cui_text(ui, "Presets:", .font = CUI_FONT_MEDIUM, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
        char lbl[48];
        snprintf(lbl, sizeof lbl, "Default Bloat (%zu)###preset-def", page->status.default_preset_count);
        if (cui_button(ui, lbl, .icon = CUI_ICON_SPARKLES, .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                       .disabled = !page->status.apps_loaded || page->status.default_preset_count == 0,
                       .tooltip = "Select Win11Debloat's safe default bloatware & 3rd-party promos")) {
            select_preset_apps(page, BLOAT_PRESET_DEFAULT, false);
        }
        snprintf(lbl, sizeof lbl, "OEM Bloat (%zu)###preset-oem", page->status.oem_preset_count);
        if (cui_button(ui, lbl, .icon = CUI_ICON_CPU, .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                       .disabled = !page->status.apps_loaded || page->status.oem_preset_count == 0,
                       .tooltip = "Add detected Acer, ASUS, Dell, HP, Lenovo, LG, MSI, and Samsung OEM apps")) {
            select_preset_apps(page, BLOAT_PRESET_OEM, true);
        }
        snprintf(lbl, sizeof lbl, "Xbox Apps (%zu)###preset-xbox", page->status.xbox_preset_count);
        if (cui_button(ui, lbl, .icon = CUI_ICON_ROCKET, .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                       .disabled = !page->status.apps_loaded || page->status.xbox_preset_count == 0,
                       .tooltip = "Add Xbox App & Game Bar overlays (preserves Xbox sign-in & core providers)")) {
            select_preset_apps(page, BLOAT_PRESET_XBOX, true);
        }
    }

    if (page->status.apps_error[0]) {
        cui_alert(ui, "Package scan error", .description = page->status.apps_error, .tone = CUI_TONE_DANGER);
    }

    if (!ensure_bool_array(&page->apps_sel, &page->apps_sel_cap, page->apps.count)) return;
    if (!ensure_view_scratch(page, page->apps.count)) return;

    size_t view_count = 0;
    size_t sel_count = 0;
    for (size_t i = 0; i < page->apps.count; ++i) {
        const bloat_app *a = &page->apps.items[i];
        if (a->tier == BLOAT_TIER_PROTECTED) page->apps_sel[i] = false;
        if (page->apps_sel[i]) sel_count++;

        if (page->apps_tier_filter == 0 && a->tier != BLOAT_TIER_RECOMMENDED) continue;
        if (page->apps_tier_filter == 1 && a->tier == BLOAT_TIER_PROTECTED) continue;
        if (page->apps_filter[0]) {
            if (!bloat_str_contains_ci(a->display_name, page->apps_filter) &&
                !bloat_str_contains_ci(a->name, page->apps_filter) &&
                !bloat_str_contains_ci(a->category, page->apps_filter) &&
                !bloat_str_contains_ci(a->publisher, page->apps_filter) &&
                !bloat_str_contains_ci(a->description, page->apps_filter)) {
                continue;
            }
        }
        page->view_indices[view_count++] = (int)i;
    }

    if (view_count > 1) {
        g_bloat_sort.apps = &page->apps;
        g_bloat_sort.col = page->apps_sort.column;
        g_bloat_sort.desc = page->apps_sort.descending;
        qsort(page->view_indices, view_count, sizeof(int), cmp_app_indices);
    }
    for (size_t r = 0; r < view_count; ++r) {
        page->view_sel[r] = page->apps_sel[page->view_indices[r]];
    }

    /* Toolbar */
    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
        cui_box(ui, .width = CUI_FILL, .min_width = narrow ? 160.0f : 200.0f) {
            draw_search_box(page, ui, "bloat-apps-search",
                            page->apps_filter, sizeof page->apps_filter,
                            "Filter preinstalled apps by name, OEM, package ID, or publisher…");
        }

        static const char *const tier_filters[] = { "Bloatware", "Removable", "All" };
        cui_segmented(ui, "bloat-tier-seg", tier_filters, 3, &page->apps_tier_filter, .size = CUI_SIZE_SM);

        if (sel_count > 0) {
            if (cui_button(ui, "Clear", .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM)) {
                memset(page->apps_sel, 0, page->apps.count * sizeof(bool));
            }
        }

        char rem_btn[64];
        snprintf(rem_btn, sizeof rem_btn,
                 sel_count > 0 ? "Remove Selected (%zu)###bloat-rem-sel" : "Remove Selected###bloat-rem-sel",
                 sel_count);
        if (cui_button(ui, rem_btn, .icon = CUI_ICON_TRASH_2,
                       .variant = CUI_BUTTON_DANGER, .size = CUI_SIZE_SM,
                       .disabled = sel_count == 0)) {
            cui_popover_open(ui, "bloat-confirm-rem-apps");
        }
        char confirm_desc[192];
        snprintf(confirm_desc, sizeof confirm_desc,
                 "Uninstall %zu selected app%s%s? Most Store apps can be reinstalled from the Microsoft Store.",
                 sel_count, sel_count == 1 ? "" : "s",
                 (page->deprovision_all_users && page->status.is_admin) ? " for all users & deprovision" : "");
        if (cui_confirm_popover(ui, "bloat-confirm-rem-apps",
                                .title = "Confirm App Removal",
                                .description = confirm_desc,
                                .confirm_label = "Remove Apps",
                                .danger = true)) {
            size_t queued = 0;
            for (size_t i = 0; i < page->apps.count; ++i) {
                if (page->apps_sel[i]) {
                    if (enqueue_app_removal(page, &page->apps.items[i])) queued++;
                    page->apps_sel[i] = false;
                }
            }
            if (queued > 0 && chrome) {
                char msg[96];
                snprintf(msg, sizeof msg, "Queued %zu app%s for removal.", queued, queued == 1 ? "" : "s");
                app_chrome_notify(chrome, ui, msg, CUI_TONE_INFO);
            }
        }
    }

    if (page->status.apps_busy && !page->status.apps_loaded) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 10,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_spinner(ui, 24);
            cui_secondary(ui, "Scanning installed Appx, provisioned, and WinGet packages…");
        }
        return;
    }

    if (view_count == 0) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            if (!page->status.apps_loaded) {
                if (cui_empty_state(ui, "No packages scanned yet",
                                    .icon = CUI_ICON_PACKAGE,
                                    .description = "Scan this PC to inspect preinstalled Windows apps, OEM utilities, OneDrive/Copilot, and provisioned packages.",
                                    .action = "Scan Installed Apps")) {
                    bloat_service_request_apps_scan(page->service);
                }
            } else if (page->apps_tier_filter == 0 && page->status.recommended_count == 0) {
                cui_empty_state(ui, "No recommended bloatware found",
                                .icon = CUI_ICON_CIRCLE_CHECK,
                                .description = "Switch to Removable to inspect optional Windows apps, Xbox, or OEM software.");
            } else {
                cui_empty_state(ui, "No matching apps",
                                .icon = CUI_ICON_FILTER,
                                .description = "Clear the search filter or switch tier filter to view packages.");
            }
        }
        return;
    }

    static const cui_grid_column cols[] = {
        { "Application", 280, CUI_TEXT_LEFT, true,  false, 0 },
        { "Category",    120, CUI_TEXT_LEFT, true,  false, 2 },
        { "Publisher",   145, CUI_TEXT_LEFT, true,  false, 3 },
        { "Safety",      115, CUI_TEXT_LEFT, true,  false, 1 },
        { "Actions",     135, CUI_TEXT_END,  false, true,  0 },
    };

    int first = 0, last = 0;
    if (cui_data_grid_begin(ui, "bloat-apps-grid", cols, 5, (int)view_count, &first, &last,
                            .height = CUI_FILL, .row_height = 46, .striped = true,
                            .selected = page->view_sel, .sort = &page->apps_sort)) {
        for (int r = first; r < last; ++r) {
            const bloat_app *a = &page->apps.items[page->view_indices[r]];
            const bloat_job *job = find_active_job(page, BLOAT_JOB_REMOVE_APP, a->full_name);

            cui_data_grid_row(ui, r);

            /* Col 0: Application */
            cui_data_grid_cell(ui);
            cui_column(ui, .width = CUI_FILL, .gap = 1) {
                cui_row(ui, .width = CUI_FILL, .gap = 5, .align = CUI_ALIGN_CENTER) {
                    cui_text(ui, a->display_name, .font = CUI_FONT_MEDIUM, .size = 12, .nowrap = true);
                    if (a->method == BLOAT_METHOD_WINGET) {
                        cui_badge(ui, "WinGet", .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
                    } else if (a->is_provisioned) {
                        cui_badge(ui, "Provisioned", .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                    }
                }
                cui_text(ui, a->description, .size = 11, .color = CUI_COLOR_TEXT_MUTED,
                         .nowrap = true, .width = CUI_FILL);
            }

            /* Col 1: Category */
            cui_data_grid_cell(ui);
            cui_badge(ui, a->category, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);

            /* Col 2: Publisher */
            cui_data_grid_cell(ui);
            cui_text(ui, a->publisher[0] ? a->publisher : "—", .size = 12,
                     .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true, .width = CUI_FILL);

            /* Col 3: Safety Tier */
            cui_data_grid_cell(ui);
            cui_badge(ui, bloat_tier_label(a->tier), .tone = tier_tone(a->tier),
                      .dot = (a->tier == BLOAT_TIER_RECOMMENDED), .size = CUI_SIZE_SM);

            /* Col 4: Actions */
            cui_data_grid_cell(ui);
            cui_push_id(ui, a->full_name);
            cui_spacer(ui);
            if (job) {
                if (job->status == BLOAT_JOB_RUNNING) cui_spinner(ui, 13);
                cui_badge(ui, job->status == BLOAT_JOB_RUNNING ? "Removing…" : "Queued",
                          .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
            } else if (a->tier == BLOAT_TIER_PROTECTED || a->non_removable) {
                cui_badge(ui, "Locked", .icon = CUI_ICON_LOCK, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
            } else {
                if (cui_confirm_button(ui, "Remove", .confirm_label = "Confirm",
                                       .size = CUI_SIZE_SM, .variant = CUI_BUTTON_SECONDARY)) {
                    enqueue_app_removal(page, a);
                }
            }
            if (cui_icon_button(ui, CUI_ICON_INFO, .size = CUI_SIZE_SM,
                                .tooltip = "Inspect package details & reinstall info")) {
                snprintf(page->inspector_full_name, sizeof page->inspector_full_name, "%s", a->full_name);
                page->inspector_open = true;
            }
            cui_pop_id(ui);
        }
        cui_data_grid_end(ui);
    }

    for (size_t r = 0; r < view_count; ++r) {
        int idx = page->view_indices[r];
        if (page->apps.items[idx].tier != BLOAT_TIER_PROTECTED) {
            page->apps_sel[idx] = page->view_sel[r];
        }
    }
}

/* ---------------- Tab 2: Optional Windows Features ---------------- */

static void draw_features_tab(bloat_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    if (!page->features_scan_started && !page->screenshot_mode) {
        page->features_scan_started = true;
        bloat_service_request_features_scan(page->service);
    }

    if (!page->status.is_admin || page->status.features_needs_admin) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 12,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            if (cui_empty_state(ui, "Administrator privileges required",
                                .icon = CUI_ICON_SHIELD,
                                .description = "Inspecting and removing Windows Optional Capabilities (Steps Recorder, IE Mode, Legacy Media Player, Fax & Scan) requires running WinKit as Administrator.",
                                .action = "Restart as Administrator")) {
                trigger_relaunch_admin(ui, chrome);
            }
        }
        return;
    }

    if (page->status.features_error[0]) {
        cui_alert(ui, "Capabilities scan error", .description = page->status.features_error, .tone = CUI_TONE_DANGER);
    }

    if (!ensure_bool_array(&page->features_sel, &page->features_sel_cap, page->features.count)) return;
    if (!ensure_view_scratch(page, page->features.count)) return;

    size_t view_count = 0;
    size_t sel_count = 0;
    for (size_t i = 0; i < page->features.count; ++i) {
        const bloat_feature *f = &page->features.items[i];
        if (page->features_sel[i]) sel_count++;
        if (page->features_filter[0] &&
            !bloat_str_contains_ci(f->display_name, page->features_filter) &&
            !bloat_str_contains_ci(f->name, page->features_filter) &&
            !bloat_str_contains_ci(f->description, page->features_filter)) {
            continue;
        }
        page->view_indices[view_count++] = (int)i;
    }

    if (view_count > 1) {
        g_bloat_sort.feats = &page->features;
        g_bloat_sort.col = page->features_sort.column;
        g_bloat_sort.desc = page->features_sort.descending;
        qsort(page->view_indices, view_count, sizeof(int), cmp_feature_indices);
    }
    for (size_t r = 0; r < view_count; ++r) {
        page->view_sel[r] = page->features_sel[page->view_indices[r]];
    }

    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
        cui_box(ui, .width = CUI_FILL, .min_width = narrow ? 160.0f : 220.0f) {
            draw_search_box(page, ui, "bloat-feats-search",
                            page->features_filter, sizeof page->features_filter,
                            "Filter installed Windows optional capabilities…");
        }
        if (sel_count > 0) {
            char label[64];
            snprintf(label, sizeof label, "Remove Selected (%zu)###bloat-rem-feats", sel_count);
            if (cui_confirm_button(ui, label, .confirm_label = "Confirm Removal",
                                   .variant = CUI_BUTTON_DANGER, .size = CUI_SIZE_SM)) {
                for (size_t i = 0; i < page->features.count; ++i) {
                    if (page->features_sel[i]) {
                        enqueue_feature_removal(page, &page->features.items[i]);
                        page->features_sel[i] = false;
                    }
                }
            }
        }
    }

    if (page->status.features_busy && !page->status.features_loaded) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 10,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_spinner(ui, 24);
            cui_secondary(ui, "Querying installed Windows Optional Capabilities…");
        }
        return;
    }

    if (view_count == 0) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_empty_state(ui, "No removable optional capabilities found",
                            .icon = CUI_ICON_CIRCLE_CHECK,
                            .description = "All tracked legacy optional capabilities are already removed.");
        }
        return;
    }

    static const cui_grid_column cols[] = {
        { "Optional Feature", 290, CUI_TEXT_LEFT, true,  false, 0 },
        { "Safety",           115, CUI_TEXT_LEFT, true,  false, 1 },
        { "Capability ID",    220, CUI_TEXT_LEFT, true,  false, 2 },
        { "Actions",          110, CUI_TEXT_END,  false, true,  0 },
    };

    int first = 0, last = 0;
    if (cui_data_grid_begin(ui, "bloat-feats-grid", cols, 4, (int)view_count, &first, &last,
                            .height = CUI_FILL, .row_height = 46, .striped = true,
                            .selected = page->view_sel, .sort = &page->features_sort)) {
        for (int r = first; r < last; ++r) {
            const bloat_feature *f = &page->features.items[page->view_indices[r]];
            const bloat_job *job = find_active_job(page, BLOAT_JOB_REMOVE_FEATURE, f->name);

            cui_data_grid_row(ui, r);

            cui_data_grid_cell(ui);
            cui_column(ui, .width = CUI_FILL, .gap = 1) {
                cui_text(ui, f->display_name, .font = CUI_FONT_MEDIUM, .size = 12, .nowrap = true);
                cui_text(ui, f->description, .size = 11, .color = CUI_COLOR_TEXT_MUTED,
                         .nowrap = true, .width = CUI_FILL);
            }

            cui_data_grid_cell(ui);
            cui_badge(ui, bloat_tier_label(f->tier), .tone = tier_tone(f->tier), .size = CUI_SIZE_SM);

            cui_data_grid_cell(ui);
            cui_text(ui, f->name, .font = CUI_FONT_MONO, .size = 11,
                     .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true, .width = CUI_FILL);

            cui_data_grid_cell(ui);
            cui_push_id(ui, f->name);
            cui_spacer(ui);
            if (job) {
                if (job->status == BLOAT_JOB_RUNNING) cui_spinner(ui, 13);
                cui_badge(ui, job->status == BLOAT_JOB_RUNNING ? "Removing…" : "Queued",
                          .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
            } else {
                if (cui_confirm_button(ui, "Remove", .confirm_label = "Confirm",
                                       .size = CUI_SIZE_SM, .variant = CUI_BUTTON_SECONDARY)) {
                    enqueue_feature_removal(page, f);
                }
            }
            cui_pop_id(ui);
        }
        cui_data_grid_end(ui);
    }

    for (size_t r = 0; r < view_count; ++r) {
        page->features_sel[page->view_indices[r]] = page->view_sel[r];
    }
}

/* ---------------- Tab 4: Startup Apps ---------------- */

static void draw_startup_tab(bloat_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    if (!ensure_view_scratch(page, page->startup.count)) return;

    size_t view_count = 0;
    for (size_t i = 0; i < page->startup.count; ++i) {
        const bloat_startup *s = &page->startup.items[i];
        if (page->startup_status_filter == 1 && !s->enabled) continue;
        if (page->startup_status_filter == 2 && s->enabled) continue;
        if (page->startup_filter[0] &&
            !bloat_str_contains_ci(s->name, page->startup_filter) &&
            !bloat_str_contains_ci(s->command, page->startup_filter) &&
            !bloat_str_contains_ci(s->location, page->startup_filter)) {
            continue;
        }
        page->view_indices[view_count++] = (int)i;
    }

    if (view_count > 1) {
        g_bloat_sort.startup = &page->startup;
        g_bloat_sort.col = page->startup_sort.column;
        g_bloat_sort.desc = page->startup_sort.descending;
        qsort(page->view_indices, view_count, sizeof(int), cmp_startup_indices);
    }

    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
        cui_box(ui, .width = CUI_FILL, .min_width = narrow ? 160.0f : 220.0f) {
            draw_search_box(page, ui, "bloat-startup-search",
                            page->startup_filter, sizeof page->startup_filter,
                            "Filter startup entries by name, command, or registry hive…");
        }
        static const char *const st_filters[] = { "All", "Enabled", "Disabled" };
        cui_segmented(ui, "bloat-startup-seg", st_filters, 3, &page->startup_status_filter, .size = CUI_SIZE_SM);
    }

    if (view_count == 0) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_empty_state(ui, "No startup apps found",
                            .icon = CUI_ICON_ZAP,
                            .description = "Adjust filters or click Refresh to rescan Registry Run keys and the Startup folder.");
        }
        return;
    }

    static const cui_grid_column cols[] = {
        { "Startup Entry", 310, CUI_TEXT_LEFT, true,  false, 0 },
        { "Location",      165, CUI_TEXT_LEFT, true,  false, 2 },
        { "Status",         95, CUI_TEXT_LEFT, true,  false, 1 },
        { "Enabled",        95, CUI_TEXT_END,  false, true,  0 },
    };

    int first = 0, last = 0;
    if (cui_data_grid_begin(ui, "bloat-startup-grid", cols, 4, (int)view_count, &first, &last,
                            .height = CUI_FILL, .row_height = 46, .striped = true,
                            .sort = &page->startup_sort)) {
        for (int r = first; r < last; ++r) {
            const bloat_startup *s = &page->startup.items[page->view_indices[r]];
            cui_data_grid_row(ui, r);

            cui_data_grid_cell(ui);
            cui_column(ui, .width = CUI_FILL, .gap = 1) {
                cui_text(ui, s->name, .font = CUI_FONT_MEDIUM, .size = 12, .nowrap = true);
                cui_text(ui, s->command, .font = CUI_FONT_MONO, .size = 11,
                         .color = CUI_COLOR_TEXT_MUTED, .nowrap = true, .width = CUI_FILL);
            }

            cui_data_grid_cell(ui);
            cui_badge(ui, s->location, .tone = s->is_hklm ? CUI_TONE_INFO : CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);

            cui_data_grid_cell(ui);
            cui_badge(ui, s->enabled ? "Enabled" : "Disabled",
                      .tone = s->enabled ? CUI_TONE_SUCCESS : CUI_TONE_NEUTRAL,
                      .dot = s->enabled, .size = CUI_SIZE_SM);

            cui_data_grid_cell(ui);
            cui_push_id_int(ui, page->view_indices[r]);
            cui_spacer(ui);
            bool val = s->enabled;
            bool need_admin = s->is_hklm && !page->status.is_admin;
            if (cui_switch(ui, "##startup-toggle", &val, .disabled = need_admin)) {
                char err[160] = { 0 };
                if (bloat_service_set_startup_enabled(page->service, s, val, err, sizeof err)) {
                    if (chrome) {
                        char msg[160];
                        snprintf(msg, sizeof msg, "%s startup for %s.",
                                 val ? "Enabled" : "Disabled", s->name);
                        app_chrome_notify(chrome, ui, msg, CUI_TONE_SUCCESS);
                    }
                } else if (chrome) {
                    app_chrome_notify(chrome, ui, err[0] ? err : "Could not toggle startup item.", CUI_TONE_DANGER);
                }
            }
            if (need_admin) {
                cui_tooltip(ui, "Restart as Administrator to change HKLM startup entries.");
            }
            cui_pop_id(ui);
        }
        cui_data_grid_end(ui);
    }
}

/* ---------------- Inspector Sheet & Output Drawer ---------------- */

static void draw_kv_row(cui_ctx *ui, const char *label, const char *val, bool mono) {
    cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
        cui_text(ui, label, .size = 12, .color = CUI_COLOR_TEXT_MUTED, .width = CUI_PX(106));
        cui_text(ui, (val && val[0]) ? val : "—",
                 .font = mono ? CUI_FONT_MONO : CUI_FONT_BODY,
                 .size = mono ? 11.0f : 12.0f, .width = CUI_FILL);
    }
}

static void draw_inspector_sheet(bloat_page_state *page, cui_ctx *ui, bool narrow) {
    if (!page->inspector_open) return;
    const bloat_app *a = find_app_by_full_name(page, page->inspector_full_name);
    const char *title = a ? a->display_name : "Package Details";
    float sheet_w = narrow ? 310.0f : 430.0f;

    cui_sheet(ui, title, &page->inspector_open, .side = CUI_SIDE_RIGHT, .size = sheet_w) {
        cui_id_scope(ui, "bloat-inspector") {
            if (!a) {
                cui_empty_state(ui, "Package no longer installed", .icon = CUI_ICON_PACKAGE);
            } else {
                cui_scroll(ui, .id = "bloat-insp-scroll", .width = CUI_FILL, .height = CUI_FILL, .gap = 12) {
                    cui_row(ui, .width = CUI_FILL, .gap = 6, .wrap = true) {
                        cui_badge(ui, bloat_tier_label(a->tier), .tone = tier_tone(a->tier), .size = CUI_SIZE_SM);
                        cui_badge(ui, a->category, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                        cui_badge(ui, a->method == BLOAT_METHOD_WINGET ? "WinGet" : "Appx",
                                  .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
                        if (a->is_provisioned) {
                            cui_badge(ui, "Provisioned", .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                        }
                    }

                    cui_text(ui, a->description, .size = 12.5f, .color = CUI_COLOR_TEXT_SECONDARY);

                    if (a->tier == BLOAT_TIER_CAUTION) {
                        cui_alert(ui, "Proceed with caution",
                                  .description = "Removing this package may affect Windows Troubleshooters, Store downloads, WinGet, Terminal, or Xbox sign-in.",
                                  .tone = CUI_TONE_WARNING);
                    } else if (a->tier == BLOAT_TIER_PROTECTED) {
                        cui_alert(ui, "Protected system component",
                                  .description = "WinKit blocks removal of core Windows hosts and shared frameworks to keep Windows stable.",
                                  .tone = CUI_TONE_INFO);
                    }

                    cui_card(ui, .pad = 12, .gap = 6) {
                        cui_label(ui, "Package Metadata");
                        draw_kv_row(ui, "Removal Method", a->method == BLOAT_METHOD_WINGET ? "WinGet CLI" : "Appx / Provisioned", false);
                        draw_kv_row(ui, "Package Name", a->name, true);
                        draw_kv_row(ui, "Full Name", a->full_name, true);
                        draw_kv_row(ui, "Publisher", a->publisher, false);
                        draw_kv_row(ui, "Version", a->version, true);
                        if (a->provisioned_name[0]) {
                            draw_kv_row(ui, "Provisioned ID", a->provisioned_name, true);
                        }
                    }

                    cui_card(ui, .pad = 12, .gap = 6) {
                        cui_label(ui, "Reinstall Guidance");
                        cui_text(ui, a->reinstall_hint, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
                    }

                    if (a->install_location[0]) {
                        cui_card(ui, .pad = 12, .gap = 6) {
                            cui_row(ui, .width = CUI_FILL, .align = CUI_ALIGN_CENTER) {
                                cui_label(ui, "Install Location");
                                cui_spacer(ui);
                                if (cui_icon_button(ui, CUI_ICON_FOLDER_OPEN, .size = CUI_SIZE_SM,
                                                    .tooltip = "Open folder")) {
                                    cui_app_open_url(a->install_location);
                                }
                            }
                            cui_text(ui, a->install_location, .font = CUI_FONT_MONO, .size = 11,
                                     .color = CUI_COLOR_TEXT_MUTED);
                        }
                    }
                }
            }
        }
    }
}

static void draw_queue_list(bloat_page_state *page, cui_ctx *ui) {
    if (page->job_count == 0) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .pad = 12,
                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_muted(ui, "No debloat tasks queued.");
        }
        return;
    }

    cui_scroll(ui, .id = "bloat-queue-scroll", .width = CUI_FILL, .height = CUI_FILL, .pad = 8, .gap = 6) {
        for (size_t i = 0; i < page->job_count; ++i) {
            const bloat_job *j = &page->jobs[i];
            cui_push_id_int(ui, (int)j->job_id);
            cui_row(ui, .width = CUI_FILL, .gap = 8, .pad_x = 8, .pad_y = 6,
                    .radius = 8, .bg = CUI_COLOR_SURFACE, .border = 1,
                    .border_color = CUI_COLOR_BORDER_SUBTLE, .align = CUI_ALIGN_CENTER) {
                if (j->status == BLOAT_JOB_RUNNING) cui_spinner(ui, 14);
                else if (j->status == BLOAT_JOB_SUCCEEDED) cui_icon(ui, CUI_ICON_CIRCLE_CHECK, 15, CUI_COLOR_SUCCESS);
                else if (j->status == BLOAT_JOB_FAILED) cui_icon(ui, CUI_ICON_CIRCLE_X, 15, CUI_COLOR_DANGER);
                else if (j->status == BLOAT_JOB_CANCELLED) cui_icon(ui, CUI_ICON_CIRCLE_ALERT, 15, CUI_COLOR_WARNING);
                else cui_icon(ui, CUI_ICON_CLOCK, 15, CUI_COLOR_TEXT_MUTED);

                cui_column(ui, .width = CUI_FILL, .gap = 1) {
                    cui_text(ui, j->name, .font = CUI_FONT_MEDIUM, .size = 12, .nowrap = true);
                    if (j->error[0]) {
                        cui_text(ui, j->error, .size = 11,
                                 .color = j->status == BLOAT_JOB_FAILED ? CUI_COLOR_DANGER : CUI_COLOR_TEXT_MUTED,
                                 .nowrap = true);
                    }
                }

                if (j->status == BLOAT_JOB_QUEUED) {
                    if (cui_icon_button(ui, CUI_ICON_X, .size = CUI_SIZE_SM, .tooltip = "Remove from queue")) {
                        bloat_service_remove_job(page->service, j->job_id);
                    }
                } else if (j->status == BLOAT_JOB_FAILED || j->status == BLOAT_JOB_CANCELLED) {
                    if (cui_icon_button(ui, CUI_ICON_ROTATE_CCW, .size = CUI_SIZE_SM, .tooltip = "Retry task")) {
                        bloat_service_retry_job(page->service, j->job_id);
                    }
                }
            }
            cui_pop_id(ui);
        }
    }
}

static void draw_output_drawer(bloat_page_state *page, cui_ctx *ui) {
    bool show_bar = page->drawer_open || page->job_count > 0 || page->status.queue_running;
    if (!show_bar) return;

    const bloat_job *running = find_running_job(page);
    size_t finished = 0;
    for (size_t i = 0; i < page->job_count; ++i) {
        if (page->jobs[i].status != BLOAT_JOB_QUEUED && page->jobs[i].status != BLOAT_JOB_RUNNING) {
            finished++;
        }
    }

    cui_vec2 vp = cui_viewport_size(ui);
    bool split = vp.x >= 880.0f;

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
                char summary[192];
                snprintf(summary, sizeof summary, "%s (%zu of %zu)…",
                         running->name, finished + 1, page->job_count);
                cui_text(ui, summary, .font = CUI_FONT_MEDIUM, .size = 12, .nowrap = true);
            } else {
                cui_icon(ui, CUI_ICON_TERMINAL, 14, CUI_COLOR_TEXT_SECONDARY);
                char summary[96];
                if (page->job_count == 0) snprintf(summary, sizeof summary, "Debloat output log");
                else snprintf(summary, sizeof summary, "Queue idle · %zu done, %zu failed",
                              page->status.succeeded_count, page->status.failed_count);
                cui_text(ui, summary, .font = CUI_FONT_MEDIUM, .size = 12, .nowrap = true);
            }

            cui_spacer(ui);

            if (page->drawer_open && !split) {
                char q_label[32];
                snprintf(q_label, sizeof q_label, "Queue (%zu)", page->job_count);
                const char *panes[2] = { "Output", q_label };
                cui_segmented(ui, "bloat-drawer-pane", panes, 2, &page->drawer_narrow_tab, .size = CUI_SIZE_SM);
            }
            if (running) {
                if (cui_button(ui, "Cancel", .variant = CUI_BUTTON_DANGER, .size = CUI_SIZE_SM, .icon = CUI_ICON_X)) {
                    bloat_service_cancel_current(page->service);
                }
                if (page->status.queued_count > 0) {
                    if (cui_button(ui, "Cancel All", .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM)) {
                        bloat_service_cancel_all(page->service);
                    }
                }
            } else if (finished > 0) {
                if (cui_button(ui, "Clear Done", .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM)) {
                    bloat_service_clear_finished(page->service);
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
            float body_h = fmaxf(150.0f, fminf(vp.y * 0.28f, 240.0f));
            if (split) {
                cui_row(ui, .width = CUI_FILL, .height = CUI_PX(body_h), .align = CUI_ALIGN_STRETCH) {
                    cui_box(ui, .width = CUI_PX(260), .height = CUI_FILL) {
                        draw_queue_list(page, ui);
                    }
                    cui_separator(ui);
                    cui_box(ui, .width = CUI_FILL, .height = CUI_FILL, .pad = 6) {
                        if (page->term_text && page->term_lines) {
                            cui_terminal_result tr = cui_terminal(ui, "bloat-terminal",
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
                            cui_terminal_result tr = cui_terminal(ui, "bloat-terminal",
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

/* ---------------- Main Entry Point ---------------- */

void bloat_page_draw(bloat_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    if (!page || !ui) return;
    sync_service_state(page, ui, chrome, true);

    float pad_x = narrow ? 14.0f : 22.0f;

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL) {
        cui_row(ui, .width = CUI_FILL, .pad_x = pad_x, .pad_y = 8,
                .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
            char apps_lbl[36], feats_lbl[36], start_lbl[36];
            if (page->status.apps_loaded) {
                snprintf(apps_lbl, sizeof apps_lbl, "Apps (%zu)", page->status.default_preset_count);
            } else {
                snprintf(apps_lbl, sizeof apps_lbl, "Apps");
            }
            if (page->status.features_loaded) {
                snprintf(feats_lbl, sizeof feats_lbl, "Features (%zu)", page->features.count);
            } else {
                snprintf(feats_lbl, sizeof feats_lbl, "Features");
            }
            snprintf(start_lbl, sizeof start_lbl, "Startup (%zu)", page->startup.count);

            const char *tabs[BLOAT_TAB_COUNT] = { apps_lbl, feats_lbl, start_lbl };
            static const char *const icons[BLOAT_TAB_COUNT] = {
                CUI_ICON_PACKAGE, CUI_ICON_LAYERS, CUI_ICON_ZAP
            };

            cui_box(ui, .width = CUI_FILL, .min_width = narrow ? 160.0f : 240.0f) {
                if (narrow) {
                    cui_select(ui, "bloat-tab-select", tabs, BLOAT_TAB_COUNT,
                               &page->active_tab, .icons = icons, .width = CUI_FILL);
                } else {
                    cui_tabs(ui, "bloat-tabs", tabs, BLOAT_TAB_COUNT, &page->active_tab,
                             .variant = CUI_TABS_PILL, .icons = icons);
                }
            }

            cui_row(ui, .gap = 6, .align = CUI_ALIGN_CENTER) {
                bool scanning = page->status.apps_busy || page->status.features_busy;
                if (narrow) {
                    if (cui_icon_button(ui, CUI_ICON_REFRESH_CW, .size = CUI_SIZE_SM,
                                        .loading = scanning, .tooltip = "Rescan apps, features, and startup")) {
                        bloat_service_request_apps_scan(page->service);
                        if (page->features_scan_started) bloat_service_request_features_scan(page->service);
                    }
                } else {
                    if (cui_button(ui, "Refresh", .icon = CUI_ICON_REFRESH_CW,
                                   .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                                   .loading = scanning)) {
                        bloat_service_request_apps_scan(page->service);
                        if (page->features_scan_started) bloat_service_request_features_scan(page->service);
                    }
                }

                if (cui_icon_button(ui, CUI_ICON_SLIDERS_HORIZONTAL, .size = CUI_SIZE_SM,
                                    .tooltip = "Removal options and permissions")) {
                    cui_popover_toggle(ui, "bloat-options-popover");
                }
                cui_popover(ui, "bloat-options-popover", .placement = CUI_PLACE_BOTTOM_END,
                            .width = 300, .pad = 14, .gap = 10) {
                    cui_label(ui, "Removal options");
                    cui_switch(ui, "All Users & deprovision", &page->deprovision_all_users,
                               .description = "Remove for all accounts and deprovision so apps don't return for new users (Admin)",
                               .disabled = !page->status.is_admin);
                    cui_switch(ui, "Create Restore Point first", &page->create_restore_point,
                               .description = "Create a Windows System Restore Point before removing bloat (Admin)",
                               .disabled = !page->status.is_admin);
                    cui_switch(ui, "Auto-open output log", &page->auto_open_log,
                               .description = "Show the live drawer when app removal jobs start");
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
                                        .selected = page->drawer_open, .tooltip = "Toggle output log")) {
                        page->drawer_open = !page->drawer_open;
                    }
                } else {
                    if (cui_button(ui, "Log###bloat-log-btn", .icon = CUI_ICON_TERMINAL,
                                   .variant = page->drawer_open ? CUI_BUTTON_SECONDARY : CUI_BUTTON_GHOST,
                                   .size = CUI_SIZE_SM, .selected = page->drawer_open)) {
                        page->drawer_open = !page->drawer_open;
                    }
                }
            }
        }
        cui_separator(ui);

        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .pad_x = pad_x, .pad_top = 12, .pad_bottom = 12, .gap = 10) {
            switch (page->active_tab) {
            case BLOAT_TAB_APPS:
                draw_apps_tab(page, ui, chrome, narrow);
                break;
            case BLOAT_TAB_FEATURES:
                draw_features_tab(page, ui, chrome, narrow);
                break;
            case BLOAT_TAB_STARTUP:
                draw_startup_tab(page, ui, chrome, narrow);
                break;
            default:
                page->active_tab = BLOAT_TAB_APPS;
                draw_apps_tab(page, ui, chrome, narrow);
                break;
            }
        }

        draw_output_drawer(page, ui);
    }

    draw_inspector_sheet(page, ui, narrow);
}

/* ---------------- Command Palette Integration ---------------- */

static void cmd_bloat_rescan(cui_ctx *ui, void *user) {
    (void)ui;
    bloat_page_state *page = user;
    if (page && page->service) bloat_service_request_apps_scan(page->service);
}

static void cmd_bloat_select_def(cui_ctx *ui, void *user) {
    (void)ui;
    bloat_page_state *page = user;
    if (page) select_preset_apps(page, BLOAT_PRESET_DEFAULT, false);
}

static void cmd_bloat_select_oem(cui_ctx *ui, void *user) {
    (void)ui;
    bloat_page_state *page = user;
    if (page) select_preset_apps(page, BLOAT_PRESET_OEM, true);
}

static void cmd_bloat_toggle_log(cui_ctx *ui, void *user) {
    (void)ui;
    bloat_page_state *page = user;
    if (page) page->drawer_open = !page->drawer_open;
}

void bloat_page_provide_palette_commands(bloat_page_state *page, app_palette_builder *builder) {
    if (!page || !builder) return;
    app_palette_add(builder, &(app_palette_command){
        .title = "Remove Bloat: Rescan Installed Packages",
        .icon = CUI_ICON_REFRESH_CW,
        .group = "Remove Bloat",
        .on_trigger = cmd_bloat_rescan,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Remove Bloat: Select Default Bloatware Preset",
        .icon = CUI_ICON_SPARKLES,
        .group = "Remove Bloat",
        .on_trigger = cmd_bloat_select_def,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Remove Bloat: Add OEM Bloatware Preset",
        .icon = CUI_ICON_CPU,
        .group = "Remove Bloat",
        .on_trigger = cmd_bloat_select_oem,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Remove Bloat: Toggle Output Log",
        .icon = CUI_ICON_TERMINAL,
        .group = "Remove Bloat",
        .on_trigger = cmd_bloat_toggle_log,
        .user = page,
    });
}
