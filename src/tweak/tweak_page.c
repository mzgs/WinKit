#include "tweak_page.h"
#include <cui/cui_app.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- Memory & App Helpers ---------------- */

static bool ensure_array_cap(void **arr, size_t *cap, size_t needed, size_t elem_size, bool zero_new) {
    if (needed <= *cap) return true;
    size_t next = *cap ? *cap * 2 : 64;
    while (next < needed) next *= 2;
    void *grown = realloc(*arr, next * elem_size);
    if (!grown) return false;
    if (zero_new) {
        memset((char *)grown + (*cap * elem_size), 0, (next - *cap) * elem_size);
    }
    *arr = grown;
    *cap = next;
    return true;
}

static bool ensure_bool_array(bool **arr, size_t *cap, size_t needed) {
    void *p = *arr;
    bool ok = ensure_array_cap(&p, cap, needed, sizeof(bool), true);
    *arr = p;
    return ok;
}

static bool ensure_int_array(int **arr, size_t *cap, size_t needed) {
    void *p = *arr;
    bool ok = ensure_array_cap(&p, cap, needed, sizeof(int), false);
    *arr = p;
    return ok;
}

static bool is_apps_queue_busy(const tweak_page_state *page) {
    return page && (page->bloat_status.queue_running || page->bloat_status.queued_count > 0);
}

static bool is_app_removable(const bloat_app *a) {
    return a && a->in_catalog && !a->non_removable &&
           (a->tier == BLOAT_TIER_RECOMMENDED || a->tier == BLOAT_TIER_OPTIONAL);
}

static cui_tone bloat_tier_tone(bloat_tier tier) {
    switch (tier) {
    case BLOAT_TIER_RECOMMENDED: return CUI_TONE_WARNING;
    case BLOAT_TIER_OPTIONAL:    return CUI_TONE_INFO;
    case BLOAT_TIER_CAUTION:     return CUI_TONE_DANGER;
    case BLOAT_TIER_PROTECTED:   return CUI_TONE_NEUTRAL;
    default:                     return CUI_TONE_NEUTRAL;
    }
}

static const bloat_job *find_active_bloat_job(const tweak_page_state *page, const char *full_name) {
    if (!page || !full_name || !full_name[0]) return NULL;
    for (size_t i = 0; i < page->bloat_job_count; ++i) {
        const bloat_job *j = &page->bloat_jobs[i];
        if ((j->status == BLOAT_JOB_QUEUED || j->status == BLOAT_JOB_RUNNING) &&
            j->kind == BLOAT_JOB_REMOVE_APP && bloat_str_eq_ci(j->target_id, full_name)) {
            return j;
        }
    }
    return NULL;
}

static const bloat_job *find_running_bloat_job(const tweak_page_state *page) {
    if (!page) return NULL;
    for (size_t i = 0; i < page->bloat_job_count; ++i) {
        if (page->bloat_jobs[i].status == BLOAT_JOB_RUNNING) return &page->bloat_jobs[i];
    }
    return NULL;
}

static const bloat_app *find_app_by_full_name(const tweak_page_state *page, const char *full_name) {
    if (!page || !full_name || !full_name[0]) return NULL;
    for (size_t i = 0; i < page->bloat_apps.count; ++i) {
        if (bloat_str_eq_ci(page->bloat_apps.items[i].full_name, full_name)) {
            return &page->bloat_apps.items[i];
        }
    }
    return NULL;
}

static void sync_apps_selection(const bloat_app_list *old_list, const bool *old_sel,
                                const bloat_app_list *new_list,
                                bool **sel_ptr, size_t *sel_cap) {
    if (!ensure_bool_array(sel_ptr, sel_cap, new_list->count)) return;
    bool *next_sel = new_list->count > 0 ? calloc(new_list->count, sizeof(bool)) : NULL;
    if (next_sel && old_list && old_sel) {
        for (size_t i = 0; i < new_list->count; ++i) {
            if (!is_app_removable(&new_list->items[i])) continue;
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

static size_t select_preset_apps(tweak_page_state *page, uint32_t preset_bit, bool additive) {
    if (!page || !ensure_bool_array(&page->bloat_sel, &page->bloat_sel_cap, page->bloat_apps.count)) return 0;
    size_t newly_selected = 0;
    for (size_t i = 0; i < page->bloat_apps.count; ++i) {
        const bloat_app *a = &page->bloat_apps.items[i];
        bool hit = is_app_removable(a) && ((a->presets & preset_bit) != 0);
        if (hit) {
            if (!page->bloat_sel[i]) newly_selected++;
            page->bloat_sel[i] = true;
        } else if (!additive) {
            page->bloat_sel[i] = false;
        }
    }
    return newly_selected;
}

static const bloat_app_list *g_sort_apps = NULL;

static int cmp_app_indices(const void *pa, const void *pb) {
    const bloat_app *a = &g_sort_apps->items[*(const int *)pa];
    const bloat_app *b = &g_sort_apps->items[*(const int *)pb];
    int cmp = (int)a->tier - (int)b->tier;
    if (cmp == 0) cmp = _stricmp(a->display_name, b->display_name);
    if (cmp == 0) cmp = _stricmp(a->name, b->name);
    return cmp;
}

static bool app_matches_query(const bloat_app *a, const char *query) {
    if (!a) return false;
    if (!query || !query[0]) return true;
    return bloat_str_contains_ci(a->display_name, query) ||
           bloat_str_contains_ci(a->name, query) ||
           bloat_str_contains_ci(a->category, query) ||
           bloat_str_contains_ci(a->publisher, query) ||
           bloat_str_contains_ci(a->description, query) ||
           bloat_str_contains_ci(bloat_tier_label(a->tier), query) ||
           bloat_str_contains_ci("Remove Apps Preinstalled Bloatware", query);
}

static void format_app_tooltip(const bloat_app *a, bool selected, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!a) return;

    const char *prefix = "";
    if (selected) {
        prefix = "[Will Remove] ";
    } else if (a->tier == BLOAT_TIER_RECOMMENDED) {
        prefix = "[Bloatware] ";
    } else if (a->tier == BLOAT_TIER_CAUTION) {
        prefix = "[Caution] ";
    }

    char tags[128] = { 0 };
    size_t tpos = 0;
    if (a->category[0]) {
        tpos += (size_t)snprintf(tags + tpos, sizeof tags - tpos, "%s", a->category);
    }
    if (a->method == BLOAT_METHOD_WINGET) {
        tpos += (size_t)snprintf(tags + tpos, sizeof tags - tpos, "%sWinGet", tpos ? " · " : "");
    } else if (a->is_provisioned) {
        tpos += (size_t)snprintf(tags + tpos, sizeof tags - tpos, "%sProvisioned", tpos ? " · " : "");
    }

    if (tpos > 0) {
        snprintf(out, cap, "%s%s (%s · Right-click for details)", prefix, a->description, tags);
    } else {
        snprintf(out, cap, "%s%s (Right-click for details)", prefix, a->description);
    }
}

static size_t count_selected_apps(const tweak_page_state *page) {
    if (!page || !page->bloat_sel) return 0;
    size_t n = 0;
    for (size_t i = 0; i < page->bloat_apps.count && i < page->bloat_sel_cap; ++i) {
        if (page->bloat_sel[i] && is_app_removable(&page->bloat_apps.items[i])) n++;
    }
    return n;
}

static void clear_selected_apps(tweak_page_state *page) {
    if (!page || !page->bloat_sel || page->bloat_sel_cap == 0) return;
    memset(page->bloat_sel, 0, page->bloat_sel_cap * sizeof(bool));
}

/* ---------------- Tweak Helpers ---------------- */

static const char *category_card_title(tweak_category cat) {
    switch (cat) {
    case TWEAK_CAT_PRIVACY:     return "Privacy & Telemetry";
    case TWEAK_CAT_AI:          return "AI Features";
    case TWEAK_CAT_UI:          return "UI & Explorer";
    case TWEAK_CAT_PERFORMANCE: return "Performance & System";
    case TWEAK_CAT_GAMING:      return "Gaming & Input";
    case TWEAK_CAT_NETWORK:     return "Network & Updates";
    default:                    return tweak_category_label(cat);
    }
}

static const char *category_description(tweak_category cat) {
    switch (cat) {
    case TWEAK_CAT_PRIVACY:
        return "Telemetry, diagnostic services, advertising IDs, suggested content, and app/browser tracking controls.";
    case TWEAK_CAT_AI:
        return "Windows Copilot, Recall, Click to Do, AI Fabric service, and built-in Edge, Paint, and Notepad AI.";
    case TWEAK_CAT_UI:
        return "File Explorer layout, classic context menus, taskbar icons, Snap Assist, and visual UI tweaks.";
    case TWEAK_CAT_PERFORMANCE:
        return "Menu delays, startup and shutdown responsiveness, power plan, NTFS timestamps, security/system policies, and background services.";
    case TWEAK_CAT_GAMING:
        return "Game Mode, MMCSS GPU priority, Game DVR capture, pointer precision, HAGS, and VBS settings.";
    case TWEAK_CAT_NETWORK:
        return "Windows Update reboot & driver policies, Store auto-updates, Delivery Optimization, Remote Desktop, and SMBv1.";
    default:
        return "Windows system and registry tweaks.";
    }
}

static bool is_item_pending(const tweak_page_state *page, size_t i) {
    if (!page || !page->desired_initialized || i >= page->item_count) return false;
    bool live_on = (page->live_states[i] == TWEAK_STATE_APPLIED);
    return page->desired[i] != live_on;
}

static void reset_desired_to_live(tweak_page_state *page) {
    if (!page) return;
    for (size_t i = 0; i < page->item_count; ++i) {
        page->desired[i] = (page->live_states[i] == TWEAK_STATE_APPLIED);
    }
    page->desired_initialized = true;
}

static bool tweak_matches_query(const tweak_def *def, const char *query) {
    if (!def) return false;
    if (!query || !query[0]) return true;
    if (tweak_str_contains_ci(def->name, query) ||
        tweak_str_contains_ci(def->description, query) ||
        tweak_str_contains_ci(tweak_category_label(def->category), query) ||
        tweak_str_contains_ci(category_card_title(def->category), query)) {
        return true;
    }
    for (size_t k = 0; k < def->op_count; ++k) {
        if (tweak_str_contains_ci(def->ops[k].subkey, query) ||
            tweak_str_contains_ci(def->ops[k].value_name, query)) {
            return true;
        }
    }
    return false;
}

static void format_tweak_tooltip(const tweak_page_state *page, size_t idx,
                                 const tweak_def *def, bool pending, bool locked,
                                 char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!def) return;

    const char *prefix = "";
    if (locked) {
        prefix = "[Requires Admin] ";
    } else if (pending) {
        prefix = page->desired[idx] ? "[Will Apply] " : "[Will Revert] ";
    } else if (page->live_states[idx] == TWEAK_STATE_PARTIAL) {
        prefix = "[Partially Applied] ";
    }

    char tags[96] = { 0 };
    size_t tpos = 0;
    if (def->risk == TWEAK_RISK_ADVANCED) {
        tpos += (size_t)snprintf(tags + tpos, sizeof tags - tpos, "%sAdvanced", tpos ? " · " : "");
    }
    if (def->needs_admin && !locked) {
        tpos += (size_t)snprintf(tags + tpos, sizeof tags - tpos, "%sAdmin", tpos ? " · " : "");
    }
    if (def->needs_explorer_restart) {
        tpos += (size_t)snprintf(tags + tpos, sizeof tags - tpos, "%sExplorer restart", tpos ? " · " : "");
    }
    if (def->needs_reboot) {
        tpos += (size_t)snprintf(tags + tpos, sizeof tags - tpos, "%sReboot", tpos ? " · " : "");
    }

    if (tpos > 0) {
        snprintf(out, cap, "%s%s (%s · Right-click for keys)", prefix, def->description, tags);
    } else {
        snprintf(out, cap, "%s%s (Right-click for keys)", prefix, def->description);
    }
}

void tweak_page_trigger_export(tweak_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    if (!page || !ui) return;
    char path[1024] = { 0 };
    if (!cui_app_file_dialog(NULL, &(cui_file_dialog_opts){
            .kind = CUI_FILE_SAVE,
            .title = "Export WinKit Tweak Profile",
            .filter_name = "JSON Profile (*.json)",
            .filter = "json",
            .default_name = "winkit-tweaks.json",
        }, path, sizeof path)) {
        return;
    }

    char *json = tweak_profile_to_json(page->desired, page->item_count);
    if (!json) {
        if (chrome) app_chrome_notify(chrome, ui, "Could not format tweak profile.", CUI_TONE_DANGER);
        return;
    }
    bool ok = tweak_write_utf8_file(path, json);
    free(json);
    if (chrome) {
        app_chrome_notify(chrome, ui,
                          ok ? "Tweak profile exported." : "Could not write tweak profile file.",
                          ok ? CUI_TONE_SUCCESS : CUI_TONE_DANGER);
    }
}

static void trigger_import_profile(tweak_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    if (!page || !ui) return;
    char path[1024] = { 0 };
    if (!cui_app_file_dialog(NULL, &(cui_file_dialog_opts){
            .kind = CUI_FILE_OPEN,
            .title = "Import WinKit Tweak Profile",
            .filter_name = "JSON Profile (*.json)",
            .filter = "json",
        }, path, sizeof path)) {
        return;
    }

    char *json = tweak_read_utf8_file(path);
    if (!json) {
        if (chrome) app_chrome_notify(chrome, ui, "Could not read profile file.", CUI_TONE_DANGER);
        return;
    }

    bool staged[TWEAK_MAX_ITEMS];
    memcpy(staged, page->desired, sizeof staged);
    size_t matched = 0;
    bool ok = tweak_profile_from_json(json, staged, page->item_count, &matched);
    free(json);

    if (ok) {
        memcpy(page->desired, staged, sizeof staged);
        page->desired_initialized = true;
        if (chrome) {
            char msg[128];
            snprintf(msg, sizeof msg, "Loaded %zu tweak settings for review. Click Apply Changes to commit.",
                     matched);
            app_chrome_notify(chrome, ui, msg, CUI_TONE_INFO);
        }
    } else if (chrome) {
        app_chrome_notify(chrome, ui, "Invalid or empty tweak profile JSON.", CUI_TONE_DANGER);
    }
}

static void maybe_enqueue_bloat_restore_point(tweak_page_state *page) {
    if (!page || !page->bloat_service) return;
    if (page->create_restore_point && page->bloat_status.is_admin && !page->restore_point_created_session) {
        if (bloat_service_enqueue_restore_point(page->bloat_service, NULL)) {
            page->restore_point_created_session = true;
        }
    }
}

static void request_rescan_all(tweak_page_state *page) {
    if (!page) return;
    if (page->service) tweak_service_request_scan(page->service);
    if (page->bloat_service) bloat_service_request_apps_scan(page->bloat_service);
}

static void revert_single_tweak(tweak_page_state *page, size_t idx) {
    if (!page || !page->service || idx >= page->item_count) return;
    bool mask[TWEAK_MAX_ITEMS] = { 0 };
    bool vals[TWEAK_MAX_ITEMS] = { 0 };
    mask[idx] = true;
    vals[idx] = false;
    tweak_service_request_apply(page->service, mask, vals, page->item_count, false);
}

static size_t check_recommended_tweaks(tweak_page_state *page, const size_t *indices, size_t count) {
    if (!page) return 0;
    size_t newly_checked = 0;
    size_t n = indices ? count : page->item_count;
    for (size_t k = 0; k < n; ++k) {
        size_t idx = indices ? indices[k] : k;
        if (idx >= page->item_count) continue;
        const tweak_def *def = tweak_catalog_get(idx);
        if (!def || (def->needs_admin && !page->status.is_admin)) continue;
        if ((def->presets & TWEAK_PRESET_RECOMMENDED) != 0) {
            if (!page->desired[idx]) newly_checked++;
            page->desired[idx] = true;
            page->desired_initialized = true;
        }
    }
    return newly_checked;
}

static bool enqueue_single_app_removal(tweak_page_state *page, const bloat_app *app) {
    if (!page || !page->bloat_service || !is_app_removable(app)) return false;
    if (!is_apps_queue_busy(page)) {
        bloat_service_clear_finished(page->bloat_service);
    }
    maybe_enqueue_bloat_restore_point(page);
    return bloat_service_enqueue_remove_app(page->bloat_service, app,
                                            page->deprovision_all_users && page->bloat_status.is_admin,
                                            NULL);
}

static size_t check_all_recommended(tweak_page_state *page) {
    if (!page) return 0;
    size_t newly_checked = check_recommended_tweaks(page, NULL, 0);
    if (page->bloat_status.apps_loaded && !is_apps_queue_busy(page)) {
        newly_checked += select_preset_apps(page, BLOAT_PRESET_RECOMMENDED, true);
    }
    return newly_checked;
}

static void apply_staged_changes(tweak_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    if (!page) return;

    /* 1. Commit staged registry/system tweaks */
    if (page->service) {
        bool mask[TWEAK_MAX_ITEMS] = { 0 };
        size_t tweak_count = 0;
        for (size_t i = 0; i < page->item_count; ++i) {
            if (is_item_pending(page, i)) {
                mask[i] = true;
                tweak_count++;
            }
        }
        if (tweak_count > 0) {
            bool do_rp = page->create_restore_point && page->status.is_admin && !page->restore_point_created_session;
            if (tweak_service_request_apply(page->service, mask, page->desired, page->item_count, do_rp)) {
                if (do_rp) page->restore_point_created_session = true;
            }
        }
    }

    /* 2. Queue staged preinstalled app removals */
    if (page->bloat_service && page->bloat_sel) {
        if (!is_apps_queue_busy(page)) {
            bloat_service_clear_finished(page->bloat_service);
        }
        size_t queued = 0;
        for (size_t i = 0; i < page->bloat_apps.count && i < page->bloat_sel_cap; ++i) {
            if (!page->bloat_sel[i]) continue;
            maybe_enqueue_bloat_restore_point(page);
            if (bloat_service_enqueue_remove_app(page->bloat_service, &page->bloat_apps.items[i],
                                                 page->deprovision_all_users && page->bloat_status.is_admin,
                                                 NULL)) {
                queued++;
            }
            page->bloat_sel[i] = false;
        }
        if (queued > 0 && chrome && ui) {
            char msg[96];
            snprintf(msg, sizeof msg, "Queued %zu app%s for removal.", queued, queued == 1 ? "" : "s");
            app_chrome_notify(chrome, ui, msg, CUI_TONE_INFO);
        }
    }
}

/* ---------------- Service sync ---------------- */

static void sync_service_state(tweak_page_state *page, cui_ctx *ui, app_chrome *chrome,
                               bool start_if_needed) {
    if (!page) return;

    if (page->service) {
        if (start_if_needed && !page->initial_scan_started && !page->screenshot_mode) {
            page->initial_scan_started = true;
            tweak_service_request_scan(page->service);
        }

        tweak_service_get_status(page->service, &page->status);

        if (page->status.generation != page->synced_generation) {
            page->synced_generation = page->status.generation;
            page->item_count = tweak_service_copy_states(page->service, page->live_states, TWEAK_MAX_ITEMS);
            reset_desired_to_live(page);
        }

        char chunk[4096];
        for (int iter = 0; iter < 16; ++iter) {
            if (tweak_service_drain_output(page->service, chunk, sizeof chunk) == 0) break;
        }

        tweak_event ev;
        while (tweak_service_pop_event(page->service, &ev)) {
            if (ev.explorer_restart_needed) page->explorer_banner_dismissed = false;
            if (ev.reboot_needed) page->reboot_banner_dismissed = false;
            if (chrome && ui) {
                cui_tone tone = ev.had_errors ? CUI_TONE_WARNING : CUI_TONE_SUCCESS;
                app_chrome_notify(chrome, ui, ev.summary, tone);
            }
        }
    }

    if (page->bloat_service) {
        if (start_if_needed && !page->bloat_initial_scan_started && !page->screenshot_mode) {
            page->bloat_initial_scan_started = true;
            bloat_service_request_apps_scan(page->bloat_service);
        }

        bloat_service_get_status(page->bloat_service, &page->bloat_status);

        if (page->bloat_status.apps_generation != page->synced_apps_gen) {
            page->synced_apps_gen = page->bloat_status.apps_generation;
            bloat_app_list next;
            bloat_app_list_init(&next);
            if (bloat_service_copy_apps(page->bloat_service, &next)) {
                sync_apps_selection(&page->bloat_apps, page->bloat_sel, &next,
                                    &page->bloat_sel, &page->bloat_sel_cap);
                bloat_app_list_free(&page->bloat_apps);
                page->bloat_apps = next;
            } else {
                bloat_app_list_free(&next);
            }
        }

        if (page->bloat_status.queue_generation != page->synced_bloat_queue_gen) {
            page->synced_bloat_queue_gen = page->bloat_status.queue_generation;
            page->bloat_job_count = bloat_service_copy_jobs(page->bloat_service,
                                                            page->bloat_jobs, BLOAT_MAX_JOBS);
        }

        char chunk[4096];
        for (int iter = 0; iter < 16; ++iter) {
            if (bloat_service_drain_output(page->bloat_service, chunk, sizeof chunk) == 0) break;
        }

        bloat_job bev;
        while (bloat_service_pop_event(page->bloat_service, &bev)) {
            if (!chrome || !ui) continue;
            char msg[256];
            if (bev.kind == BLOAT_JOB_CREATE_RESTORE_POINT) {
                if (bev.status == BLOAT_JOB_SUCCEEDED) {
                    app_chrome_notify(chrome, ui, "Created Windows System Restore Point.", CUI_TONE_SUCCESS);
                } else if (bev.status == BLOAT_JOB_FAILED) {
                    snprintf(msg, sizeof msg, "Restore Point skipped: %s",
                             bev.error[0] ? bev.error : "Could not create restore point.");
                    app_chrome_notify(chrome, ui, msg, CUI_TONE_WARNING);
                }
            } else {
                if (bev.status == BLOAT_JOB_SUCCEEDED) {
                    snprintf(msg, sizeof msg, "Removed: %s.", bev.name);
                    app_chrome_notify(chrome, ui, msg, CUI_TONE_SUCCESS);
                } else if (bev.status == BLOAT_JOB_CANCELLED) {
                    snprintf(msg, sizeof msg, "Cancelled: %s.", bev.name);
                    app_chrome_notify(chrome, ui, msg, CUI_TONE_WARNING);
                } else if (bev.status == BLOAT_JOB_FAILED) {
                    snprintf(msg, sizeof msg, "Failed to remove %s: %s",
                             bev.name, bev.error[0] ? bev.error : "Uninstall failed.");
                    app_chrome_notify(chrome, ui, msg, CUI_TONE_DANGER);
                }
            }
        }
    }

    if (ui && ((page->service && tweak_service_is_busy(page->service)) ||
               (page->bloat_service && bloat_service_is_busy(page->bloat_service)))) {
        bool initial_loading = (page->status.scan_busy && !page->status.scan_loaded) ||
                               (page->bloat_status.apps_busy && !page->bloat_status.apps_loaded);
        cui_request_wakeup(ui, initial_loading ? 0.016f : 0.08f);
    }
}

/* ---------------- Lifecycle ---------------- */

void tweak_page_init(tweak_page_state *page, bool screenshot_mode, const char *backup_dir) {
    if (!page) return;
    memset(page, 0, sizeof *page);
    page->screenshot_mode = screenshot_mode;
    page->create_restore_point = true;
    page->deprovision_all_users = true;
    page->inspector_index = -1;
    page->item_count = tweak_catalog_count();
    if (page->item_count > TWEAK_MAX_ITEMS) page->item_count = TWEAK_MAX_ITEMS;

    bloat_app_list_init(&page->bloat_apps);

    page->service = tweak_service_create(backup_dir);
    if (page->service) {
        if (!screenshot_mode) {
            /* Pre-warm native registry/COM tweak scan in the background so opening Tweak is instant. */
            page->initial_scan_started = true;
            tweak_service_request_scan(page->service);
        }
        tweak_service_get_status(page->service, &page->status);
    }

    page->bloat_service = bloat_service_create();
    if (page->bloat_service) {
        if (!screenshot_mode) {
            /* Pre-warm native WinRT/Registry app scan in the background (no subprocesses). */
            page->bloat_initial_scan_started = true;
            bloat_service_request_apps_scan(page->bloat_service);
        }
        bloat_service_get_status(page->bloat_service, &page->bloat_status);
    }
}

void tweak_page_shutdown(tweak_page_state *page) {
    if (!page) return;
    if (page->service) {
        tweak_service_destroy(page->service);
        page->service = NULL;
    }
    if (page->bloat_service) {
        bloat_service_destroy(page->bloat_service);
        page->bloat_service = NULL;
    }
    bloat_app_list_free(&page->bloat_apps);
    free(page->bloat_sel);
    free(page->bloat_view_indices);
    memset(page, 0, sizeof *page);
}

void tweak_page_tick_background(tweak_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    sync_service_state(page, ui, chrome, false);
}

void tweak_page_focus_search(tweak_page_state *page) {
    if (page) page->focus_search_pending = true;
}

const char *tweak_page_sidebar_badge(tweak_page_state *page) {
    if (!page) return NULL;
    size_t pending = 0;
    if (page->desired_initialized) {
        for (size_t i = 0; i < page->item_count; ++i) {
            if (is_item_pending(page, i)) pending++;
        }
    }
    pending += count_selected_apps(page);
    if (pending == 0) return NULL;
    snprintf(page->badge_buf, sizeof page->badge_buf, "%zu", pending);
    return page->badge_buf;
}

/* ---------------- Inspector Sheet ---------------- */

static void draw_kv_row(cui_ctx *ui, const char *label, const char *val, bool mono) {
    cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
        cui_text(ui, label, .size = 12, .color = CUI_COLOR_TEXT_MUTED, .width = CUI_PX(106));
        cui_text(ui, (val && val[0]) ? val : "—",
                 .font = mono ? CUI_FONT_MONO : CUI_FONT_BODY,
                 .size = mono ? 11.0f : 12.0f, .width = CUI_FILL);
    }
}

static void draw_app_inspector_body(tweak_page_state *page, cui_ctx *ui, const bloat_app *a) {
    if (!a) {
        cui_empty_state(ui, "Package no longer installed", .icon = CUI_ICON_PACKAGE);
        return;
    }
    const bloat_job *job = find_active_bloat_job(page, a->full_name);

    cui_scroll(ui, .id = "tweak-app-insp-scroll", .width = CUI_FILL, .height = CUI_FILL, .gap = 12) {
        cui_row(ui, .width = CUI_FILL, .gap = 6, .wrap = true) {
            cui_badge(ui, bloat_tier_label(a->tier), .tone = bloat_tier_tone(a->tier), .size = CUI_SIZE_SM);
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
                      .description = "Removing this package may affect Windows Troubleshooters, Windows Security, or Xbox sign-in.",
                      .tone = CUI_TONE_WARNING);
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

        if (is_app_removable(a)) {
            if (job) {
                cui_row(ui, .gap = 8, .align = CUI_ALIGN_CENTER) {
                    if (job->status == BLOAT_JOB_RUNNING) cui_spinner(ui, 14);
                    cui_badge(ui, job->status == BLOAT_JOB_RUNNING ? "Removing…" : "Queued for removal",
                              .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
                }
            } else {
                if (cui_confirm_button(ui, "Remove App", .confirm_label = "Confirm Removal",
                                       .icon = CUI_ICON_TRASH_2, .variant = CUI_BUTTON_DANGER)) {
                    enqueue_single_app_removal(page, a);
                }
            }
        }
    }
}

static void draw_op_changes_card(cui_ctx *ui, const tweak_def *def,
                                 const char *title, bool for_apply, cui_color text_color) {
    cui_card(ui, .pad = 12, .gap = 8) {
        cui_label(ui, title);
        for (size_t k = 0; k < def->op_count; ++k) {
            char buf[320];
            tweak_format_op_summary(&def->ops[k], for_apply, buf, sizeof buf);
            cui_text(ui, buf, .font = CUI_FONT_MONO, .size = 11, .color = text_color);
        }
    }
}

static bool draw_action_banner(cui_ctx *ui, const char *id,
                               const char *icon, cui_color icon_color,
                               const char *message,
                               const char *action_label, const char *action_icon,
                               bool *dismissed) {
    bool clicked = false;
    cui_push_id(ui, id);
    cui_row(ui, .width = CUI_FILL, .pad_x = 12, .pad_y = 8, .gap = 10, .radius = 8,
            .bg = CUI_COLOR_SURFACE_MUTED, .border = 1,
            .border_color = CUI_COLOR_BORDER_SUBTLE, .align = CUI_ALIGN_CENTER, .wrap = true) {
        cui_icon(ui, icon, 15, icon_color);
        cui_text(ui, message, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY, .width = CUI_FILL);
        if (cui_button(ui, action_label, .icon = action_icon,
                       .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
            clicked = true;
        }
        if (dismissed && cui_icon_button(ui, CUI_ICON_X, .size = CUI_SIZE_SM, .tooltip = "Dismiss")) {
            *dismissed = true;
        }
    }
    cui_pop_id(ui);
    return clicked;
}

static void draw_inspector_sheet(tweak_page_state *page, cui_ctx *ui, bool narrow) {
    if (!page->inspector_open) return;

    const bloat_app *app = page->inspector_is_app
        ? find_app_by_full_name(page, page->inspector_app_full_name) : NULL;
    const tweak_def *def = (!page->inspector_is_app &&
                            page->inspector_index >= 0 &&
                            (size_t)page->inspector_index < page->item_count)
        ? tweak_catalog_get((size_t)page->inspector_index) : NULL;

    const char *title = page->inspector_is_app
        ? (app ? app->display_name : "Package Details")
        : (def ? def->name : "Tweak Details");
    float sheet_w = narrow ? 310.0f : 440.0f;

    cui_sheet(ui, title, &page->inspector_open, .side = CUI_SIDE_RIGHT, .size = sheet_w) {
        cui_id_scope(ui, "tweak-inspector") {
            if (page->inspector_is_app) {
                draw_app_inspector_body(page, ui, app);
            } else if (!def) {
                cui_empty_state(ui, "Tweak not found", .icon = CUI_ICON_SLIDERS_HORIZONTAL);
            } else {
                tweak_state st = page->live_states[page->inspector_index];
                cui_scroll(ui, .id = "tweak-insp-scroll", .width = CUI_FILL, .height = CUI_FILL, .gap = 12) {
                    cui_row(ui, .width = CUI_FILL, .gap = 6, .wrap = true) {
                        cui_badge(ui, tweak_state_label(st),
                                  .tone = st == TWEAK_STATE_APPLIED ? CUI_TONE_SUCCESS
                                        : (st == TWEAK_STATE_PARTIAL ? CUI_TONE_WARNING : CUI_TONE_NEUTRAL),
                                  .dot = (st == TWEAK_STATE_APPLIED), .size = CUI_SIZE_SM);
                        cui_badge(ui, tweak_category_label(def->category),
                                  .icon = tweak_category_icon(def->category),
                                  .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                        cui_badge(ui, tweak_risk_label(def->risk),
                                  .tone = def->risk == TWEAK_RISK_SAFE ? CUI_TONE_SUCCESS : CUI_TONE_WARNING,
                                  .size = CUI_SIZE_SM);
                        if (def->needs_admin) {
                            cui_badge(ui, "Admin", .icon = CUI_ICON_SHIELD, .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
                        }
                        if (def->needs_explorer_restart) {
                            cui_badge(ui, "Explorer Restart", .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
                        }
                        if (def->needs_reboot) {
                            cui_badge(ui, "Reboot Required", .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
                        }
                    }

                    cui_text(ui, def->description, .size = 12.5f, .color = CUI_COLOR_TEXT_SECONDARY);

                    draw_op_changes_card(ui, def, "Changes When Applied", true, CUI_COLOR_TEXT_SECONDARY);
                    draw_op_changes_card(ui, def, "Changes When Reverted", false, CUI_COLOR_TEXT_MUTED);

                    if (st == TWEAK_STATE_APPLIED || st == TWEAK_STATE_PARTIAL) {
                        bool dis = page->status.apply_busy ||
                                   (def->needs_admin && !page->status.is_admin);
                        cui_push_disabled(ui, dis);
                        if (cui_confirm_button(ui, "Revert to Windows Default", .confirm_label = "Confirm Revert",
                                               .icon = CUI_ICON_ROTATE_CCW, .variant = CUI_BUTTON_SECONDARY)) {
                            revert_single_tweak(page, (size_t)page->inspector_index);
                        }
                        cui_pop_disabled(ui);
                    }
                }
            }
        }
    }
}

/* ---------------- Category Card ---------------- */

static void draw_category_card(tweak_page_state *page, cui_ctx *ui,
                               tweak_category cat, const size_t *items, size_t count,
                               bool busy) {
    if (!page || !ui || !items || count == 0) return;

    size_t applied_in_cat = 0;
    size_t pending_in_cat = 0;
    size_t admin_in_cat = 0;
    for (size_t k = 0; k < count; ++k) {
        size_t idx = items[k];
        const tweak_def *def = tweak_catalog_get(idx);
        if (!def) continue;
        if (page->live_states[idx] == TWEAK_STATE_APPLIED) applied_in_cat++;
        if (is_item_pending(page, idx)) pending_in_cat++;
        if (def->needs_admin) admin_in_cat++;
    }

    cui_push_id_int(ui, (int)cat);
    cui_card(ui, .width = CUI_FILL, .pad_x = 12, .pad_y = 14, .gap = 8, .radius = 10,
             .border_color = pending_in_cat > 0 ? CUI_COLOR_ACCENT : CUI_TRANSPARENT) {
        /* Card header: [Icon] Title [(?)] */
        cui_row(ui, .width = CUI_FILL, .pad_x = 6, .gap = 6,
                .align = CUI_ALIGN_CENTER, .wrap = true) {
            cui_row(ui, .gap = 8, .align = CUI_ALIGN_CENTER) {
                cui_icon(ui, tweak_category_icon(cat), 17, CUI_COLOR_FOREGROUND);
                cui_row(ui, .gap = 2, .align = CUI_ALIGN_CENTER) {
                    cui_text(ui, category_card_title(cat), .font = CUI_FONT_MEDIUM, .size = 15.0f);
                    if (cui_icon_button(ui, CUI_ICON_CIRCLE_HELP, .variant = CUI_BUTTON_GHOST,
                                        .size = CUI_SIZE_SM, .color = CUI_COLOR_TEXT_MUTED,
                                        .tooltip = category_description(cat))) {
                        cui_popover_toggle(ui, "cat-help-pop");
                    }
                    cui_popover(ui, "cat-help-pop", .placement = CUI_PLACE_BOTTOM_START,
                                .width = 290, .pad = 12, .gap = 8) {
                        cui_label(ui, category_card_title(cat));
                        cui_text(ui, category_description(cat), .size = 12,
                                 .color = CUI_COLOR_TEXT_SECONDARY);
                        char summary[128];
                        if (pending_in_cat > 0) {
                            snprintf(summary, sizeof summary,
                                     "%zu / %zu applied · %zu staged · %zu require Admin",
                                     applied_in_cat, count, pending_in_cat, admin_in_cat);
                        } else {
                            snprintf(summary, sizeof summary,
                                     "%zu / %zu applied · %zu require Admin",
                                     applied_in_cat, count, admin_in_cat);
                        }
                        cui_text(ui, summary, .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED);
                        cui_separator(ui);
                        cui_row(ui, .width = CUI_FILL, .gap = 6, .wrap = true) {
                            if (cui_button(ui, "Check Recommended", .variant = CUI_BUTTON_SECONDARY,
                                           .size = CUI_SIZE_SM, .disabled = busy)) {
                                check_recommended_tweaks(page, items, count);
                                cui_popover_close(ui, "cat-help-pop");
                            }
                            if (cui_button(ui, "Uncheck All", .variant = CUI_BUTTON_GHOST,
                                           .size = CUI_SIZE_SM, .disabled = busy)) {
                                for (size_t k = 0; k < count; ++k) {
                                    size_t idx = items[k];
                                    const tweak_def *def = tweak_catalog_get(idx);
                                    if (!def) continue;
                                    if (def->needs_admin && !page->status.is_admin) continue;
                                    page->desired[idx] = false;
                                    page->desired_initialized = true;
                                }
                                cui_popover_close(ui, "cat-help-pop");
                            }
                            if (pending_in_cat > 0) {
                                if (cui_button(ui, "Discard Category", .variant = CUI_BUTTON_GHOST,
                                               .size = CUI_SIZE_SM, .disabled = busy)) {
                                    for (size_t k = 0; k < count; ++k) {
                                        size_t idx = items[k];
                                        page->desired[idx] = (page->live_states[idx] == TWEAK_STATE_APPLIED);
                                    }
                                    cui_popover_close(ui, "cat-help-pop");
                                }
                            }
                        }
                    }
                }
            }
            if (pending_in_cat > 0) {
                cui_spacer(ui);
                char pbuf[24];
                snprintf(pbuf, sizeof pbuf, "%zu staged", pending_in_cat);
                cui_badge(ui, pbuf, .tone = CUI_TONE_ACCENT, .size = CUI_SIZE_SM);
            }
        }

        /* Compact checkbox list */
        cui_column(ui, .width = CUI_FILL, .gap = 3) {
            for (size_t k = 0; k < count; ++k) {
                size_t idx = items[k];
                const tweak_def *def = tweak_catalog_get(idx);
                if (!def) continue;
                bool pending = is_item_pending(page, idx);
                bool locked = def->needs_admin && !page->status.is_admin;
                tweak_state st = page->live_states[idx];

                cui_push_id(ui, def->id);
                cui_box(ui, .width = CUI_FILL, .pad_x = 6, .pad_y = 4, .radius = 6,
                        .bg = pending ? CUI_COLOR_ACCENT_SUBTLE : CUI_TRANSPARENT) {
                    cui_checkbox(ui, def->name, &page->desired[idx], .disabled = busy || locked);
                    if (cui_last_hovered(ui)) {
                        char tip[256];
                        format_tweak_tooltip(page, idx, def, pending, locked, tip, sizeof tip);
                        cui_tooltip(ui, tip);
                    } else {
                        cui_tooltip(ui, "");
                    }
                    cui_context_menu(ui, "tweak-ctx") {
                        if (cui_menu_item(ui, "Inspect Registry Keys…", .icon = CUI_ICON_INFO)) {
                            page->inspector_is_app = false;
                            page->inspector_index = (int)idx;
                            page->inspector_open = true;
                        }
                        if (st == TWEAK_STATE_APPLIED || st == TWEAK_STATE_PARTIAL) {
                            if (cui_menu_item(ui, "Revert to Windows Default",
                                              .icon = CUI_ICON_ROTATE_CCW,
                                              .disabled = busy || locked)) {
                                revert_single_tweak(page, idx);
                            }
                        }
                    }
                }
                cui_pop_id(ui);
            }
        }
    }
    cui_pop_id(ui);
}

/* ---------------- Remove Apps Card ---------------- */

static void draw_apps_card(tweak_page_state *page, cui_ctx *ui,
                           size_t view_count, size_t total_removable, size_t selected_apps) {
    if (!page || !ui) return;

    bool apps_queue_busy = is_apps_queue_busy(page);
    const char *apps_desc =
        "Check preinstalled Windows bloatware, promotional apps, OEM utilities, or built-in Windows apps to uninstall. "
        "User-installed Store apps, core frameworks, and Windows Terminal are excluded.";

    size_t recommended_in_apps = page->cached_apps_recommended;

    cui_push_id(ui, "tweak-remove-apps-card");
    cui_card(ui, .width = CUI_FILL, .pad_x = 12, .pad_y = 14, .gap = 8, .radius = 10,
             .border_color = selected_apps > 0 ? CUI_COLOR_ACCENT : CUI_TRANSPARENT) {
        /* Card header: [Icon] Remove Apps [(?)] */
        cui_row(ui, .width = CUI_FILL, .pad_x = 6, .gap = 6,
                .align = CUI_ALIGN_CENTER, .wrap = true) {
            cui_row(ui, .gap = 8, .align = CUI_ALIGN_CENTER) {
                cui_icon(ui, CUI_ICON_PACKAGE, 17, CUI_COLOR_FOREGROUND);
                cui_row(ui, .gap = 2, .align = CUI_ALIGN_CENTER) {
                    cui_text(ui, "Remove Apps", .font = CUI_FONT_MEDIUM, .size = 15.0f);
                    if (cui_icon_button(ui, CUI_ICON_CIRCLE_HELP, .variant = CUI_BUTTON_GHOST,
                                        .size = CUI_SIZE_SM, .color = CUI_COLOR_TEXT_MUTED,
                                        .tooltip = apps_desc)) {
                        cui_popover_toggle(ui, "apps-help-pop");
                    }
                    cui_popover(ui, "apps-help-pop", .placement = CUI_PLACE_BOTTOM_START,
                                .width = 300, .pad = 12, .gap = 8) {
                        cui_label(ui, "Remove Apps");
                        cui_text(ui, apps_desc, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);

                        char summary[144];
                        if (page->bloat_status.apps_loaded) {
                            if (selected_apps > 0) {
                                snprintf(summary, sizeof summary,
                                         "%zu removable · %zu bloatware · %zu OEM · %zu Xbox · %zu staged",
                                         total_removable, page->bloat_status.default_preset_count,
                                         page->bloat_status.oem_preset_count,
                                         page->bloat_status.xbox_preset_count, selected_apps);
                            } else {
                                snprintf(summary, sizeof summary,
                                         "%zu removable · %zu bloatware · %zu OEM · %zu Xbox",
                                         total_removable, page->bloat_status.default_preset_count,
                                         page->bloat_status.oem_preset_count,
                                         page->bloat_status.xbox_preset_count);
                            }
                            cui_text(ui, summary, .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED);
                        }

                        cui_separator(ui);
                        cui_row(ui, .width = CUI_FILL, .gap = 6, .wrap = true) {
                            char lbl[48];
                            if (cui_button(ui, "Check Recommended###apps-rec-btn",
                                           .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                                           .disabled = apps_queue_busy || !page->bloat_status.apps_loaded ||
                                                       recommended_in_apps == 0)) {
                                select_preset_apps(page, BLOAT_PRESET_RECOMMENDED, false);
                                cui_popover_close(ui, "apps-help-pop");
                            }
                            if (page->bloat_status.oem_preset_count > 0) {
                                snprintf(lbl, sizeof lbl, "OEM Bloat (%zu)###apps-oem-btn",
                                         page->bloat_status.oem_preset_count);
                                if (cui_button(ui, lbl, .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                                               .disabled = apps_queue_busy)) {
                                    select_preset_apps(page, BLOAT_PRESET_OEM, true);
                                    cui_popover_close(ui, "apps-help-pop");
                                }
                            }
                            if (page->bloat_status.xbox_preset_count > 0) {
                                snprintf(lbl, sizeof lbl, "Xbox Apps (%zu)###apps-xbox-btn",
                                         page->bloat_status.xbox_preset_count);
                                if (cui_button(ui, lbl, .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                                               .disabled = apps_queue_busy)) {
                                    select_preset_apps(page, BLOAT_PRESET_XBOX, true);
                                    cui_popover_close(ui, "apps-help-pop");
                                }
                            }
                            if (selected_apps > 0) {
                                if (cui_button(ui, "Uncheck All###apps-clear-btn", .variant = CUI_BUTTON_GHOST,
                                               .size = CUI_SIZE_SM, .disabled = apps_queue_busy)) {
                                    clear_selected_apps(page);
                                    cui_popover_close(ui, "apps-help-pop");
                                }
                            }
                            if (cui_button(ui, "Rescan###apps-rescan-btn", .icon = CUI_ICON_REFRESH_CW,
                                           .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                                           .loading = page->bloat_status.apps_busy)) {
                                if (page->bloat_service) bloat_service_request_apps_scan(page->bloat_service);
                                cui_popover_close(ui, "apps-help-pop");
                            }
                        }
                    }
                }
            }

            if (page->bloat_status.apps_busy) {
                cui_spacer(ui);
                cui_spinner(ui, 13);
            } else if (selected_apps > 0) {
                cui_spacer(ui);
                char pbuf[28];
                snprintf(pbuf, sizeof pbuf, "%zu to remove", selected_apps);
                cui_badge(ui, pbuf, .tone = CUI_TONE_ACCENT, .size = CUI_SIZE_SM);
            }
        }

        /* Card body */
        if (page->bloat_status.apps_busy && !page->bloat_status.apps_loaded) {
            cui_row(ui, .width = CUI_FILL, .pad_x = 6, .pad_y = 8, .gap = 8, .align = CUI_ALIGN_CENTER) {
                cui_spinner(ui, 14);
                cui_text(ui, "Scanning preinstalled Appx & WinGet apps…",
                         .size = 12, .color = CUI_COLOR_TEXT_MUTED);
            }
        } else if (page->bloat_status.apps_error[0]) {
            cui_column(ui, .width = CUI_FILL, .pad_x = 6, .pad_y = 4, .gap = 8) {
                cui_text(ui, page->bloat_status.apps_error, .size = 12, .color = CUI_COLOR_DANGER);
                if (cui_button(ui, "Retry Scan", .icon = CUI_ICON_REFRESH_CW,
                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                    if (page->bloat_service) bloat_service_request_apps_scan(page->bloat_service);
                }
            }
        } else if (!page->bloat_status.apps_loaded) {
            cui_column(ui, .width = CUI_FILL, .pad_x = 6, .pad_y = 4, .gap = 8) {
                cui_text(ui, "Scan this PC to list removable Windows Store, OEM, and preinstalled apps.",
                         .size = 12, .color = CUI_COLOR_TEXT_MUTED);
                if (cui_button(ui, "Scan Installed Apps", .icon = CUI_ICON_REFRESH_CW,
                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                    if (page->bloat_service) {
                        page->bloat_initial_scan_started = true;
                        bloat_service_request_apps_scan(page->bloat_service);
                    }
                }
            }
        } else if (view_count == 0) {
            cui_column(ui, .width = CUI_FILL, .pad_x = 6, .pad_y = 4, .gap = 6) {
                cui_text(ui, "No preinstalled bloatware apps detected.",
                         .size = 12, .color = CUI_COLOR_TEXT_MUTED);
            }
        } else {
            cui_column(ui, .width = CUI_FILL, .gap = 3) {
                for (size_t r = 0; r < view_count; ++r) {
                    int idx = page->bloat_view_indices[r];
                    const bloat_app *a = &page->bloat_apps.items[idx];
                    const bloat_job *job = apps_queue_busy ? find_active_bloat_job(page, a->full_name) : NULL;
                    bool selected = page->bloat_sel[idx];

                    cui_push_id(ui, a->full_name);
                    cui_box(ui, .width = CUI_FILL, .pad_x = 6, .pad_y = 4, .radius = 6,
                            .bg = selected ? CUI_COLOR_ACCENT_SUBTLE : CUI_TRANSPARENT) {
                        if (job) {
                            cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
                                if (job->status == BLOAT_JOB_RUNNING) cui_spinner(ui, 13);
                                cui_text(ui, a->display_name, .size = 12.5f,
                                         .color = CUI_COLOR_TEXT_MUTED, .nowrap = true, .width = CUI_FILL);
                                cui_badge(ui, job->status == BLOAT_JOB_RUNNING ? "Removing…" : "Queued",
                                          .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
                            }
                        } else {
                            cui_checkbox(ui, a->display_name, &page->bloat_sel[idx],
                                         .disabled = apps_queue_busy);
                        }
                        if (cui_last_hovered(ui)) {
                            char tip[320];
                            format_app_tooltip(a, selected, tip, sizeof tip);
                            cui_tooltip(ui, tip);
                        } else {
                            cui_tooltip(ui, "");
                        }
                        cui_context_menu(ui, "app-ctx") {
                            if (cui_menu_item(ui, "Inspect Package Details…", .icon = CUI_ICON_INFO)) {
                                page->inspector_is_app = true;
                                snprintf(page->inspector_app_full_name,
                                         sizeof page->inspector_app_full_name, "%s", a->full_name);
                                page->inspector_open = true;
                            }
                        }
                    }
                    cui_pop_id(ui);
                }
            }
        }
    }
    cui_pop_id(ui);
}

/* ---------------- Main Entry Point ---------------- */

typedef struct {
    bool is_apps;
    tweak_category cat;
    size_t weight;
} tweak_grid_card;

void tweak_page_draw(tweak_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    if (!page || !ui) return;
    sync_service_state(page, ui, chrome, true);

    float pad_x = narrow ? 14.0f : 22.0f;
    bool tweak_busy = page->status.scan_busy || page->status.apply_busy;
    bool apps_queue_busy = is_apps_queue_busy(page);
    bool apply_busy = tweak_busy || apps_queue_busy;

    /* Prepare filtered & sorted removable apps view (cached across frames) */
    bool apps_buf_ok = ensure_bool_array(&page->bloat_sel, &page->bloat_sel_cap, page->bloat_apps.count) &&
                       ensure_int_array(&page->bloat_view_indices, &page->bloat_view_cap, page->bloat_apps.count);

    size_t pending_apps = 0;
    if (apps_buf_ok) {
        bool rebuild_apps = !page->apps_view_cache_valid ||
                            page->apps_view_cache_gen != page->synced_apps_gen ||
                            page->apps_view_cache_count != page->bloat_apps.count ||
                            strcmp(page->apps_view_cache_filter, page->filter) != 0;
        if (rebuild_apps) {
            size_t view_count = 0;
            size_t total_removable = 0;
            size_t recommended = 0;
            for (size_t i = 0; i < page->bloat_apps.count; ++i) {
                const bloat_app *a = &page->bloat_apps.items[i];
                if (!is_app_removable(a)) {
                    page->bloat_sel[i] = false;
                    continue;
                }
                total_removable++;
                if (a->presets & BLOAT_PRESET_RECOMMENDED) recommended++;
                if (page->bloat_sel[i]) pending_apps++;
                if (!app_matches_query(a, page->filter)) continue;
                page->bloat_view_indices[view_count++] = (int)i;
            }
            if (view_count > 1) {
                g_sort_apps = &page->bloat_apps;
                qsort(page->bloat_view_indices, view_count, sizeof(int), cmp_app_indices);
            }
            page->apps_view_cache_valid = true;
            page->apps_view_cache_gen = page->synced_apps_gen;
            page->apps_view_cache_count = page->bloat_apps.count;
            snprintf(page->apps_view_cache_filter, sizeof page->apps_view_cache_filter, "%s", page->filter);
            page->cached_apps_view_count = view_count;
            page->cached_apps_total_removable = total_removable;
            page->cached_apps_recommended = recommended;
        } else {
            for (size_t i = 0; i < page->bloat_apps.count; ++i) {
                if (!is_app_removable(&page->bloat_apps.items[i])) {
                    page->bloat_sel[i] = false;
                } else if (page->bloat_sel[i]) {
                    pending_apps++;
                }
            }
        }
    } else {
        page->apps_view_cache_valid = false;
        page->cached_apps_view_count = 0;
        page->cached_apps_total_removable = 0;
        page->cached_apps_recommended = 0;
    }

    size_t apps_view_count = page->cached_apps_view_count;
    size_t apps_total_removable = page->cached_apps_total_removable;

    /* Count staged changes across tweaks & apps */
    size_t pending_apply = 0;
    size_t pending_revert = 0;
    size_t pending_needs_admin = 0;
    for (size_t i = 0; i < page->item_count; ++i) {
        if (!is_item_pending(page, i)) continue;
        const tweak_def *def = tweak_catalog_get(i);
        if (page->desired[i]) pending_apply++;
        else pending_revert++;
        if (def && def->needs_admin && !page->status.is_admin) pending_needs_admin++;
    }
    size_t pending_tweaks = pending_apply + pending_revert;
    size_t pending_total = pending_tweaks + pending_apps;

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL) {
        /* Single compact toolbar: Search + Status + Options */
        cui_row(ui, .width = CUI_FILL, .pad_x = pad_x, .pad_y = 10,
                .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
            cui_box(ui, .width = CUI_FILL, .min_width = narrow ? 150.0f : 220.0f) {
                cui_search(ui, "tweak-search", page->filter, sizeof page->filter,
                           .placeholder = "Search tweaks, registry keys, or preinstalled apps…",
                           .width = CUI_FILL);
                if (page->focus_search_pending) {
                    cui_set_focus(ui, cui_last_id(ui));
                    page->focus_search_pending = false;
                }
            }

            cui_row(ui, .gap = 6, .align = CUI_ALIGN_CENTER, .wrap = true) {
                char stat_badge[48];
                snprintf(stat_badge, sizeof stat_badge, "%zu / %zu Applied",
                         page->status.applied_count, page->item_count);
                cui_badge(ui, stat_badge,
                          .tone = page->status.applied_count > 0 ? CUI_TONE_ACCENT : CUI_TONE_NEUTRAL,
                          .size = CUI_SIZE_SM);

                if (cui_icon_button(ui, CUI_ICON_SPARKLES, .size = CUI_SIZE_SM,
                                    .disabled = apply_busy,
                                    .tooltip = "Check all recommended tweaks & apps")) {
                    if (check_all_recommended(page) == 0 && chrome) {
                        app_chrome_notify(chrome, ui,
                                          "All recommended tweaks and apps are already selected.",
                                          CUI_TONE_INFO);
                    }
                }

                if (cui_icon_button(ui, CUI_ICON_SLIDERS_HORIZONTAL, .size = CUI_SIZE_SM,
                                    .tooltip = "Tweak & app removal options")) {
                    cui_popover_toggle(ui, "tweak-options-popover");
                }
                cui_popover(ui, "tweak-options-popover", .placement = CUI_PLACE_BOTTOM_END,
                            .width = 300, .pad = 14, .gap = 10) {
                    cui_label(ui, "Tweak options");
                    cui_switch(ui, "Create Restore Point first", &page->create_restore_point,
                               .description = "Create a System Restore Point before applying tweaks or removing apps (Admin)",
                               .disabled = !page->status.is_admin);
                    cui_switch(ui, "All Users & deprovision apps", &page->deprovision_all_users,
                               .description = "Uninstall apps for all accounts and prevent reinstallation for new users (Admin)",
                               .disabled = !page->bloat_status.is_admin);
                    cui_separator(ui);
                    cui_row(ui, .width = CUI_FILL, .gap = 6, .wrap = true) {
                        if (cui_button(ui, "Export…", .icon = CUI_ICON_DOWNLOAD,
                                       .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                            cui_popover_close(ui, "tweak-options-popover");
                            tweak_page_trigger_export(page, ui, chrome);
                        }
                        if (cui_button(ui, "Import…", .icon = CUI_ICON_UPLOAD,
                                       .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                            cui_popover_close(ui, "tweak-options-popover");
                            trigger_import_profile(page, ui, chrome);
                        }
                        if (cui_button(ui, "Rescan", .icon = CUI_ICON_REFRESH_CW,
                                       .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                                       .loading = page->status.scan_busy || page->bloat_status.apps_busy)) {
                            cui_popover_close(ui, "tweak-options-popover");
                            request_rescan_all(page);
                        }
                    }
                    cui_push_disabled(ui, tweak_busy || (page->status.applied_count + page->status.partial_count == 0));
                    char rf_opt_lbl[72];
                    if (page->status.partial_count > 0) {
                        snprintf(rf_opt_lbl, sizeof rf_opt_lbl,
                                 "Reinforce Active Policies (%zu partial)###twk-reinforce-opt",
                                 page->status.partial_count);
                    } else {
                        snprintf(rf_opt_lbl, sizeof rf_opt_lbl,
                                 "Reinforce Active Policies###twk-reinforce-opt");
                    }
                    if (cui_confirm_button(ui, rf_opt_lbl, .confirm_label = "Confirm Reinforce",
                                           .icon = CUI_ICON_SHIELD, .variant = CUI_BUTTON_SECONDARY,
                                           .size = CUI_SIZE_SM)) {
                        cui_popover_close(ui, "tweak-options-popover");
                        tweak_service_request_reinforce(page->service);
                    }
                    cui_pop_disabled(ui);
                    cui_push_disabled(ui, tweak_busy || !page->status.has_backup);
                    if (cui_confirm_button(ui, "Restore Backup", .confirm_label = "Confirm Restore",
                                           .icon = CUI_ICON_HISTORY, .variant = CUI_BUTTON_SECONDARY,
                                           .size = CUI_SIZE_SM)) {
                        cui_popover_close(ui, "tweak-options-popover");
                        tweak_service_request_restore_backup(page->service);
                    }
                    cui_pop_disabled(ui);
                }
            }
        }
        cui_separator(ui);

        /* Body */
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .pad_x = pad_x, .pad_top = 12, .pad_bottom = 12, .gap = 10) {
            /* Standard-user elevation banner */
            if (!page->status.is_admin && !page->admin_banner_dismissed) {
                if (draw_action_banner(ui, "tweak-admin-banner",
                                       CUI_ICON_SHIELD, CUI_COLOR_WARNING,
                                       "Running as Standard User — system-wide tweaks and all-user app deprovisioning require Admin.",
                                       "Elevate", CUI_ICON_SHIELD,
                                       &page->admin_banner_dismissed)) {
                    app_chrome_relaunch_as_admin(chrome, ui, "tweak");
                }
            }

            /* Explorer / Reboot banners */
            if (page->status.explorer_restart_recommended && !page->explorer_banner_dismissed) {
                if (draw_action_banner(ui, "tweak-explorer-banner",
                                       CUI_ICON_REFRESH_CW, CUI_COLOR_INFO,
                                       "Some Explorer / Taskbar tweaks take effect after restarting Windows Explorer.",
                                       "Restart Explorer", CUI_ICON_REFRESH_CW,
                                       &page->explorer_banner_dismissed)) {
                    tweak_service_restart_explorer(page->service);
                }
            }
            if (page->status.reboot_recommended && !page->reboot_banner_dismissed) {
                if (!cui_alert(ui, "Restart recommended",
                               .description = "One or more applied system tweaks (e.g. GPU Scheduling or Network Throttling) take full effect after a Windows restart.",
                               .tone = CUI_TONE_WARNING, .dismissible = true)) {
                    page->reboot_banner_dismissed = true;
                }
            }

            /* Active app removal progress banner */
            if (apps_queue_busy) {
                const bloat_job *running = find_running_bloat_job(page);
                size_t finished = 0;
                for (size_t i = 0; i < page->bloat_job_count; ++i) {
                    if (page->bloat_jobs[i].status != BLOAT_JOB_QUEUED &&
                        page->bloat_jobs[i].status != BLOAT_JOB_RUNNING) {
                        finished++;
                    }
                }
                cui_row(ui, .width = CUI_FILL, .pad_x = 12, .pad_y = 8, .gap = 10, .radius = 8,
                        .bg = CUI_COLOR_SURFACE, .border = 1, .border_color = CUI_COLOR_BORDER_SUBTLE,
                        .align = CUI_ALIGN_CENTER, .wrap = true) {
                    cui_spinner(ui, 14);
                    char prog[192];
                    if (running) {
                        snprintf(prog, sizeof prog, "Removing %s (%zu of %zu)…",
                                 running->name, finished + 1, page->bloat_job_count);
                    } else {
                        snprintf(prog, sizeof prog, "Removing queued apps (%zu remaining)…",
                                 page->bloat_status.queued_count);
                    }
                    cui_text(ui, prog, .font = CUI_FONT_MEDIUM, .size = 12.5f, .width = CUI_FILL);
                    if (cui_button(ui, "Cancel", .icon = CUI_ICON_X,
                                   .variant = CUI_BUTTON_DANGER, .size = CUI_SIZE_SM)) {
                        bloat_service_cancel_current(page->bloat_service);
                    }
                    if (page->bloat_status.queued_count > 0) {
                        if (cui_button(ui, "Cancel All", .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM)) {
                            bloat_service_cancel_all(page->bloat_service);
                        }
                    }
                }
            }

            /* Staged pending changes action bar (tweaks + app removals) */
            if (pending_total > 0) {
                cui_row(ui, .width = CUI_FILL, .pad_x = 12, .pad_y = 8, .gap = 10, .radius = 8,
                        .bg = CUI_COLOR_SURFACE, .border = 1, .border_color = CUI_COLOR_ACCENT,
                        .align = CUI_ALIGN_CENTER, .wrap = true) {
                    cui_icon(ui, pending_tweaks == 0 ? CUI_ICON_TRASH_2 : CUI_ICON_SLIDERS_HORIZONTAL,
                             15, CUI_COLOR_ACCENT);
                    char msg[192];
                    if (pending_apps == 0) {
                        snprintf(msg, sizeof msg,
                                 "%zu staged change%s (%zu to apply, %zu to revert)%s",
                                 pending_total, pending_total == 1 ? "" : "s",
                                 pending_apply, pending_revert,
                                 pending_needs_admin > 0 ? " · some require Admin" : "");
                    } else if (pending_tweaks == 0) {
                        snprintf(msg, sizeof msg, "%zu app%s staged for removal",
                                 pending_apps, pending_apps == 1 ? "" : "s");
                    } else {
                        snprintf(msg, sizeof msg,
                                 "%zu staged changes (%zu tweak%s, %zu app%s to remove)%s",
                                 pending_total, pending_tweaks, pending_tweaks == 1 ? "" : "s",
                                 pending_apps, pending_apps == 1 ? "" : "s",
                                 pending_needs_admin > 0 ? " · some require Admin" : "");
                    }
                    cui_text(ui, msg, .font = CUI_FONT_MEDIUM, .size = 12.5f, .width = CUI_FILL);

                    if (pending_needs_admin > 0 && !page->status.is_admin) {
                        if (cui_button(ui, "Restart as Admin", .icon = CUI_ICON_SHIELD,
                                       .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                            app_chrome_relaunch_as_admin(chrome, ui, "tweak");
                        }
                    }
                    if (cui_button(ui, "Discard", .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                                   .disabled = apply_busy)) {
                        reset_desired_to_live(page);
                        clear_selected_apps(page);
                    }

                    bool apps_only = (pending_tweaks == 0);
                    if (cui_button(ui, apps_only ? "Remove Apps" : "Apply Changes",
                                   .icon = apps_only ? CUI_ICON_TRASH_2 : CUI_ICON_CHECK,
                                   .variant = apps_only ? CUI_BUTTON_DANGER : CUI_BUTTON_PRIMARY,
                                   .size = CUI_SIZE_SM,
                                   .loading = page->status.apply_busy, .disabled = apply_busy)) {
                        cui_popover_open(ui, "tweak-confirm-apply");
                    }
                    char confirm_desc[256];
                    if (apps_only) {
                        snprintf(confirm_desc, sizeof confirm_desc,
                                 "Uninstall %zu selected app%s%s? Most Store apps can be reinstalled from the Microsoft Store.",
                                 pending_apps, pending_apps == 1 ? "" : "s",
                                 (page->deprovision_all_users && page->bloat_status.is_admin)
                                     ? " for all users & deprovision" : "");
                    } else if (pending_apps == 0) {
                        snprintf(confirm_desc, sizeof confirm_desc,
                                 "Commit %zu registry/system change%s? WinKit automatically saves a pre-change backup snapshot before modifying Windows settings.",
                                 pending_tweaks, pending_tweaks == 1 ? "" : "s");
                    } else {
                        snprintf(confirm_desc, sizeof confirm_desc,
                                 "Commit %zu tweak%s and uninstall %zu selected app%s? WinKit saves a pre-change tweak backup before modifying Windows settings.",
                                 pending_tweaks, pending_tweaks == 1 ? "" : "s",
                                 pending_apps, pending_apps == 1 ? "" : "s");
                    }
                    if (cui_confirm_popover(ui, "tweak-confirm-apply",
                                            .title = apps_only ? "Confirm App Removal" : "Apply System Tweaks",
                                            .description = confirm_desc,
                                            .confirm_label = apps_only ? "Remove Apps" : "Apply Now",
                                            .danger = apps_only)) {
                        apply_staged_changes(page, ui, chrome);
                    }
                }
            }

            /* Category & Remove Apps cards masonry grid */
            if (page->status.scan_busy && !page->status.scan_loaded) {
                cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 10,
                           .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
                    cui_spinner(ui, 24);
                    cui_secondary(ui, "Detecting live Windows registry & power settings…");
                }
            } else {
                if (!page->tweak_filter_cache_valid ||
                    page->tweak_filter_cache_count != page->item_count ||
                    strcmp(page->tweak_filter_cache_query, page->filter) != 0) {
                    memset(page->cached_cat_counts, 0, sizeof page->cached_cat_counts);
                    size_t shown = 0;
                    for (size_t i = 0; i < page->item_count; ++i) {
                        const tweak_def *def = tweak_catalog_get(i);
                        if (!def || def->category < 0 || def->category >= TWEAK_CAT_COUNT) continue;
                        if (!tweak_matches_query(def, page->filter)) continue;
                        size_t c = (size_t)def->category;
                        page->cached_cat_items[c][page->cached_cat_counts[c]++] = i;
                        shown++;
                    }
                    page->tweak_filter_cache_valid = true;
                    page->tweak_filter_cache_count = page->item_count;
                    snprintf(page->tweak_filter_cache_query, sizeof page->tweak_filter_cache_query,
                             "%s", page->filter);
                    page->cached_tweak_shown = shown;
                }

                size_t total_shown = page->cached_tweak_shown;

                bool show_apps_card = (!page->filter[0]) || (apps_view_count > 0);
                if (show_apps_card) total_shown += (apps_view_count > 0 ? apps_view_count : 1);

                /* Build ordered card list: 6 tweak categories + Remove Apps */
                static const tweak_category k_cat_order[TWEAK_CAT_COUNT] = {
                    TWEAK_CAT_PRIVACY,
                    TWEAK_CAT_UI,
                    TWEAK_CAT_PERFORMANCE,
                    TWEAK_CAT_GAMING,
                    TWEAK_CAT_NETWORK,
                    TWEAK_CAT_AI,
                };

                tweak_grid_card cards[TWEAK_CAT_COUNT + 1];
                size_t card_count = 0;

                for (int oi = 0; oi < TWEAK_CAT_COUNT; ++oi) {
                    if (oi == 2 && show_apps_card) {
                        cards[card_count++] = (tweak_grid_card){
                            .is_apps = true,
                            .weight = (apps_view_count > 0 ? apps_view_count : 4) + 3,
                        };
                    }
                    tweak_category cat = k_cat_order[oi];
                    if (page->cached_cat_counts[cat] == 0) continue;
                    cards[card_count++] = (tweak_grid_card){
                        .is_apps = false,
                        .cat = cat,
                        .weight = page->cached_cat_counts[cat] + 3,
                    };
                }

                cui_id wrap_id = cui_make_id(ui, "tweak-grid-wrap");
                float avail_w = cui_get_rect(ui, wrap_id).w;
                if (avail_w < 1.0f) {
                    avail_w = cui_viewport_size(ui).x - (narrow ? 0.0f : 220.0f) - pad_x * 2.0f;
                }
                int num_cols = 1;
                if (avail_w >= 820.0f) num_cols = 3;
                else if (avail_w >= 580.0f) num_cols = 2;
                if (card_count > 0 && (int)card_count < num_cols) {
                    num_cols = (int)card_count;
                }

                /* Balanced staggered masonry distribution across columns */
                tweak_grid_card col_cards[3][TWEAK_CAT_COUNT + 1];
                size_t col_card_counts[3] = { 0 };
                size_t col_weights[3] = { 0 };

                for (size_t ci = 0; ci < card_count; ++ci) {
                    int best_col = 0;
                    for (int col = 1; col < num_cols; ++col) {
                        if (col_weights[col] < col_weights[best_col]) {
                            best_col = col;
                        }
                    }
                    col_cards[best_col][col_card_counts[best_col]++] = cards[ci];
                    col_weights[best_col] += cards[ci].weight;
                }

                cui_box(ui, .id = "tweak-grid-wrap", .width = CUI_FILL, .height = CUI_FILL) {
                    cui_scroll(ui, .id = "tweak-list-scroll", .width = CUI_FILL, .height = CUI_FILL,
                               .gap = 12, .fade_edges = true) {
                        if (total_shown == 0) {
                            cui_column(ui, .width = CUI_FILL, .pad = 32,
                                       .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
                                if (cui_empty_state(ui, "No matching tweaks or apps",
                                                    .icon = CUI_ICON_SEARCH,
                                                    .description = "No tweaks or preinstalled apps matched your search query.",
                                                    .action = page->filter[0] ? "Clear Search" : NULL)) {
                                    page->filter[0] = '\0';
                                }
                            }
                        } else {
                            cui_row(ui, .width = CUI_FILL, .gap = 14, .align = CUI_ALIGN_START) {
                                for (int col = 0; col < num_cols; ++col) {
                                    cui_column(ui, .width = CUI_FILL, .gap = 14) {
                                        for (size_t ci = 0; ci < col_card_counts[col]; ++ci) {
                                            const tweak_grid_card *card = &col_cards[col][ci];
                                            if (card->is_apps) {
                                                draw_apps_card(page, ui, apps_view_count,
                                                               apps_total_removable, pending_apps);
                                            } else {
                                                draw_category_card(page, ui, card->cat,
                                                                   page->cached_cat_items[card->cat],
                                                                   page->cached_cat_counts[card->cat],
                                                                   tweak_busy);
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    draw_inspector_sheet(page, ui, narrow);
}

/* ---------------- Command Palette Integration ---------------- */

static void cmd_tweak_rescan(cui_ctx *ui, void *user) {
    (void)ui;
    request_rescan_all((tweak_page_state *)user);
}

static void cmd_tweak_check_all_rec(cui_ctx *ui, void *user) {
    (void)ui;
    tweak_page_state *page = user;
    if (page) check_all_recommended(page);
}

static void cmd_tweak_select_bloat(cui_ctx *ui, void *user) {
    (void)ui;
    tweak_page_state *page = user;
    if (page) select_preset_apps(page, BLOAT_PRESET_RECOMMENDED, false);
}

static void cmd_tweak_export(cui_ctx *ui, void *user) {
    tweak_page_state *page = user;
    if (page) tweak_page_trigger_export(page, ui, NULL);
}

static void cmd_tweak_import(cui_ctx *ui, void *user) {
    tweak_page_state *page = user;
    if (page) trigger_import_profile(page, ui, NULL);
}

static void cmd_tweak_reinforce(cui_ctx *ui, void *user) {
    (void)ui;
    tweak_page_state *page = user;
    if (page && page->service) {
        tweak_service_request_reinforce(page->service);
    }
}

void tweak_page_provide_palette_commands(tweak_page_state *page, app_palette_builder *builder) {
    if (!page || !builder) return;
    app_palette_add(builder, &(app_palette_command){
        .title = "Tweak: Rescan Settings & Installed Apps",
        .icon = CUI_ICON_REFRESH_CW,
        .group = "Tweak",
        .on_trigger = cmd_tweak_rescan,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Tweak: Check All Recommended",
        .icon = CUI_ICON_SPARKLES,
        .group = "Tweak",
        .on_trigger = cmd_tweak_check_all_rec,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Tweak: Check Recommended Apps to Remove",
        .icon = CUI_ICON_PACKAGE,
        .group = "Tweak",
        .on_trigger = cmd_tweak_select_bloat,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Tweak: Reinforce Active Policies",
        .icon = CUI_ICON_CHECK_CHECK,
        .group = "Tweak",
        .on_trigger = cmd_tweak_reinforce,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Tweak: Export Profile…",
        .icon = CUI_ICON_DOWNLOAD,
        .group = "Tweak",
        .on_trigger = cmd_tweak_export,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Tweak: Import Profile…",
        .icon = CUI_ICON_UPLOAD,
        .group = "Tweak",
        .on_trigger = cmd_tweak_import,
        .user = page,
    });
}
