#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0600
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif

#include <windows.h>
#include <shellapi.h>
#include "fresh_service.h"
#include "app_log.h"
#include "platform.h"
#include "winkit_common.h"
#include "winkit_history.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    FRESH_OUTPUT_RING_CAP = 256 * 1024,
    FRESH_EVENT_CAP = 8,
};

struct fresh_service {
    CRITICAL_SECTION mu;
    bool shutdown;
    bool is_admin;
    char backup_dir[1024];

    HANDLE ev_work;
    HANDLE th_worker;

    /* Owned lazily on the worker thread so only the worker calls them. */
    tweak_service *tweak_svc;
    bloat_service *bloat_svc;
    winget_service *winget_svc;
    winget_service *shared_winget; /* Non-owning inventory source shared with Apps page */
    uint64_t synced_shared_wg_gen;

    /* Requests */
    bool scan_requested;
    bool run_requested;
    bool cancel_requested;
    fresh_plan pending_plan;

    /* Readiness snapshot */
    bool scan_busy;
    bool scan_loaded;
    bool tweak_scan_busy;
    bool tweak_scan_loaded;
    tweak_state tweak_states[TWEAK_MAX_ITEMS];
    size_t tweak_total;
    size_t tweak_applied;

    bool bloat_scan_busy;
    bool bloat_scan_loaded;
    bloat_app_list bloat_apps;
    size_t bloat_default_count;
    size_t bloat_oem_count;
    size_t bloat_xbox_count;
    char bloat_error[160];

    bool winget_scan_busy;
    bool winget_scan_loaded;
    winget_availability winget_avail;
    char winget_version[64];
    winget_package_list winget_installed;
    winget_package_list winget_updates;
    char winget_error[160];
    uint64_t readiness_generation;

    /* Pipeline run snapshot */
    bool run_active;
    bool run_cancelling;
    bool run_completed;
    bool run_cancelled;
    int active_step_index;
    fresh_step_progress steps[FRESH_STEP_COUNT];
    bool explorer_restart_recommended;
    bool reboot_recommended;
    uint64_t run_generation;

    /* Completion events */
    fresh_run_event events[FRESH_EVENT_CAP];
    size_t event_head;
    size_t event_count;

    /* Live output ring buffer */
    char output_buf[FRESH_OUTPUT_RING_CAP];
    size_t output_head;
    size_t output_len;
};

static void lock_svc(fresh_service *s) { EnterCriticalSection(&s->mu); }
static void unlock_svc(fresh_service *s) { LeaveCriticalSection(&s->mu); }

static void output_push_locked(fresh_service *s, const char *data, size_t len) {
    if (!data || len == 0) return;
    if (len >= FRESH_OUTPUT_RING_CAP) {
        data += (len - FRESH_OUTPUT_RING_CAP);
        len = FRESH_OUTPUT_RING_CAP;
        s->output_head = 0;
        s->output_len = 0;
    }
    if (s->output_len + len > FRESH_OUTPUT_RING_CAP) {
        size_t drop = (s->output_len + len) - FRESH_OUTPUT_RING_CAP;
        s->output_head = (s->output_head + drop) % FRESH_OUTPUT_RING_CAP;
        s->output_len -= drop;
    }
    size_t write_pos = (s->output_head + s->output_len) % FRESH_OUTPUT_RING_CAP;
    size_t first = FRESH_OUTPUT_RING_CAP - write_pos;
    if (first > len) first = len;
    memcpy(s->output_buf + write_pos, data, first);
    if (len > first) memcpy(s->output_buf, data + first, len - first);
    s->output_len += len;
}

static void output_push(fresh_service *s, const char *data, size_t len) {
    if (!s || !data || len == 0) return;
    lock_svc(s);
    output_push_locked(s, data, len);
    unlock_svc(s);
}

static void output_printf(fresh_service *s, const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    size_t len = (size_t)n;
    if (len >= sizeof buf) len = sizeof buf - 1;
    output_push(s, buf, len);
}

static void event_push_locked(fresh_service *s, const fresh_run_event *ev) {
    if (s->event_count >= FRESH_EVENT_CAP) {
        s->event_head = (s->event_head + 1) % FRESH_EVENT_CAP;
        s->event_count--;
    }
    size_t idx = (s->event_head + s->event_count) % FRESH_EVENT_CAP;
    s->events[idx] = *ev;
    s->event_count++;
}

static bool is_cancelled_or_shutdown(fresh_service *s) {
    lock_svc(s);
    bool stop = s->cancel_requested || s->shutdown;
    unlock_svc(s);
    return stop;
}

static bool is_shutdown(fresh_service *s) {
    lock_svc(s);
    bool stop = s->shutdown;
    unlock_svc(s);
    return stop;
}

static void rp_output_cb(const char *text, size_t len, void *user) {
    output_push((fresh_service *)user, text, len);
}

static bool rp_cancel_cb(void *user) {
    return is_cancelled_or_shutdown((fresh_service *)user);
}

/* ---------------- Labels ---------------- */

const char *fresh_step_label(fresh_step_id id) {
    switch (id) {
    case FRESH_STEP_RESTORE_POINT: return "System Restore Point";
    case FRESH_STEP_BLOAT:         return "Remove Preinstalled Bloat";
    case FRESH_STEP_TWEAKS:        return "Apply Windows Tweaks";
    case FRESH_STEP_RUNTIMES:      return "Install Essential Runtimes";
    case FRESH_STEP_APPS:          return "Install Selected Apps";
    case FRESH_STEP_UPGRADES:      return "Upgrade Outdated Apps";
    default:                       return "Setup Step";
    }
}

const char *fresh_step_status_label(fresh_step_status st) {
    switch (st) {
    case FRESH_STEP_PENDING:   return "Pending";
    case FRESH_STEP_RUNNING:   return "Running";
    case FRESH_STEP_SUCCEEDED: return "Done";
    case FRESH_STEP_PARTIAL:   return "Partial";
    case FRESH_STEP_FAILED:    return "Failed";
    case FRESH_STEP_SKIPPED:   return "Skipped";
    case FRESH_STEP_CANCELLED: return "Cancelled";
    default:                   return "Idle";
    }
}

/* ---------------- Sub-service Helpers (Worker Thread Only) ---------------- */

static winget_service *get_shared_winget(fresh_service *s) {
    lock_svc(s);
    winget_service *shared = s->shared_winget;
    unlock_svc(s);
    return shared;
}

static winget_service *get_inventory_winget(fresh_service *s) {
    winget_service *shared = get_shared_winget(s);
    return shared ? shared : s->winget_svc;
}

static void ensure_winget_job_service(fresh_service *s) {
    if (!s->winget_svc) {
        s->winget_svc = winget_service_create();
    }
}

static void ensure_subservices(fresh_service *s) {
    if (!s->tweak_svc) {
        s->tweak_svc = tweak_service_create(s->backup_dir);
    }
    if (!s->bloat_svc) {
        s->bloat_svc = bloat_service_create();
    }
    if (!get_shared_winget(s) && !s->winget_svc) {
        s->winget_svc = winget_service_create();
    }
}

static void forward_tweak_output(fresh_service *s) {
    if (!s->tweak_svc) return;
    char buf[4096];
    for (int i = 0; i < 16; ++i) {
        size_t got = tweak_service_drain_output(s->tweak_svc, buf, sizeof buf);
        if (got == 0) break;
        output_push(s, buf, got);
    }
}

static void forward_bloat_output(fresh_service *s) {
    if (!s->bloat_svc) return;
    char buf[4096];
    for (int i = 0; i < 16; ++i) {
        size_t got = bloat_service_drain_output(s->bloat_svc, buf, sizeof buf);
        if (got == 0) break;
        output_push(s, buf, got);
    }
}

static void forward_winget_output(fresh_service *s) {
    if (!s->winget_svc) return;
    char buf[4096];
    for (int i = 0; i < 16; ++i) {
        size_t got = winget_service_drain_output(s->winget_svc, buf, sizeof buf);
        if (got == 0) break;
        output_push(s, buf, got);
    }
}

static void sync_tweak_snapshot(fresh_service *s) {
    if (!s->tweak_svc) return;
    tweak_service_status st;
    tweak_service_get_status(s->tweak_svc, &st);
    tweak_state states[TWEAK_MAX_ITEMS];
    memset(states, 0, sizeof states);
    size_t count = tweak_service_copy_states(s->tweak_svc, states, TWEAK_MAX_ITEMS);

    lock_svc(s);
    s->tweak_scan_busy = st.scan_busy;
    s->tweak_scan_loaded = st.scan_loaded;
    s->tweak_total = count;
    s->tweak_applied = st.applied_count;
    memcpy(s->tweak_states, states, sizeof states);
    s->readiness_generation++;
    unlock_svc(s);
}

static void sync_bloat_snapshot(fresh_service *s) {
    if (!s->bloat_svc) return;
    bloat_service_status st;
    bloat_service_get_status(s->bloat_svc, &st);
    bloat_app_list copy;
    bloat_app_list_init(&copy);
    bloat_service_copy_apps(s->bloat_svc, &copy);

    lock_svc(s);
    s->bloat_scan_busy = st.apps_busy;
    s->bloat_scan_loaded = st.apps_loaded;
    s->bloat_default_count = st.default_preset_count;
    s->bloat_oem_count = st.oem_preset_count;
    s->bloat_xbox_count = st.xbox_preset_count;
    snprintf(s->bloat_error, sizeof s->bloat_error, "%s", st.apps_error);
    bloat_app_list_free(&s->bloat_apps);
    s->bloat_apps = copy;
    s->readiness_generation++;
    unlock_svc(s);
}

static void sync_winget_snapshot(fresh_service *s) {
    winget_service *wg = get_inventory_winget(s);
    if (!wg) return;
    winget_service_status st;
    winget_service_get_status(wg, &st);
    winget_package_list inst, upd;
    winget_package_list_init(&inst);
    winget_package_list_init(&upd);
    winget_service_copy_installed(wg, &inst);
    winget_service_copy_updates(wg, &upd);

    lock_svc(s);
    if (wg == s->shared_winget) {
        s->synced_shared_wg_gen = st.inventory_generation;
    }
    s->winget_scan_busy = st.inventory_busy || (st.availability == WINGET_AVAIL_CHECKING);
    s->winget_scan_loaded = st.inventory_loaded || (st.availability == WINGET_AVAIL_UNAVAILABLE);
    s->winget_avail = st.availability;
    snprintf(s->winget_version, sizeof s->winget_version, "%s", st.winget_version);
    snprintf(s->winget_error, sizeof s->winget_error, "%s", st.inventory_error);
    winget_package_list_free(&s->winget_installed);
    winget_package_list_free(&s->winget_updates);
    s->winget_installed = inst;
    s->winget_updates = upd;
    s->readiness_generation++;
    unlock_svc(s);
}

/* ---------------- Readiness Scan ---------------- */

static void run_readiness_scan(fresh_service *s) {
    ensure_subservices(s);
    winget_service *inv_wg = get_inventory_winget(s);
    bool using_shared_wg = (inv_wg != NULL && inv_wg == get_shared_winget(s));

    uint64_t twk_gen0 = 0, blt_gen0 = 0, wg_gen0 = 0;
    bool wg_done = (inv_wg == NULL);

    if (s->tweak_svc) {
        tweak_service_status st;
        tweak_service_get_status(s->tweak_svc, &st);
        twk_gen0 = st.generation;
        tweak_service_request_scan(s->tweak_svc);
    }
    if (s->bloat_svc) {
        bloat_service_status st;
        bloat_service_get_status(s->bloat_svc, &st);
        blt_gen0 = st.apps_generation;
        bloat_service_request_apps_scan(s->bloat_svc);
    }
    if (inv_wg) {
        winget_service_status st;
        winget_service_get_status(inv_wg, &st);
        wg_gen0 = st.inventory_generation;

        if (using_shared_wg) {
            lock_svc(s);
            uint64_t prev_synced = s->synced_shared_wg_gen;
            unlock_svc(s);

            if (!st.inventory_busy && st.availability != WINGET_AVAIL_CHECKING &&
                ((st.inventory_loaded && !st.inventory_from_cache) ||
                 st.availability == WINGET_AVAIL_UNAVAILABLE) &&
                st.inventory_generation != prev_synced) {
                /* Apps page already completed a fresh live WinGet scan: reuse immediately. */
                sync_winget_snapshot(s);
                wg_done = true;
            } else if (st.inventory_busy || st.availability == WINGET_AVAIL_CHECKING) {
                /* Live refresh is already in flight on Apps page; show cached snapshot now
                 * and wait for it to finish instead of starting a competing winget process. */
                if (st.inventory_loaded) {
                    sync_winget_snapshot(s);
                }
            } else {
                winget_service_request_refresh(inv_wg);
            }
        } else {
            winget_service_request_refresh(inv_wg);
        }
    }

    lock_svc(s);
    s->scan_busy = true;
    s->tweak_scan_busy = (s->tweak_svc != NULL);
    s->bloat_scan_busy = (s->bloat_svc != NULL);
    s->winget_scan_busy = !wg_done && (inv_wg != NULL);
    s->readiness_generation++;
    unlock_svc(s);

    bool twk_done = (s->tweak_svc == NULL);
    bool blt_done = (s->bloat_svc == NULL);

    while (!(twk_done && blt_done && wg_done)) {
        if (is_shutdown(s)) break;

        /* Allow a user-triggered setup run to proceed immediately; individual
         * steps wait for whichever sub-scan they actually depend on. */
        lock_svc(s);
        bool run_waiting = s->run_requested;
        unlock_svc(s);
        if (run_waiting) break;

        if (!twk_done) {
            tweak_service_status st;
            tweak_service_get_status(s->tweak_svc, &st);
            if (!st.scan_busy && (st.generation != twk_gen0 || st.scan_loaded)) {
                sync_tweak_snapshot(s);
                twk_done = true;
            }
        }
        if (!blt_done) {
            bloat_service_status st;
            bloat_service_get_status(s->bloat_svc, &st);
            if (!st.apps_busy && (st.apps_generation != blt_gen0 || st.apps_loaded)) {
                sync_bloat_snapshot(s);
                blt_done = true;
            }
        }
        if (!wg_done) {
            winget_service_status st;
            winget_service_get_status(inv_wg, &st);
            if (!st.inventory_busy &&
                st.availability != WINGET_AVAIL_CHECKING &&
                (st.inventory_generation != wg_gen0 ||
                 (st.inventory_loaded && !st.inventory_preliminary) ||
                 st.availability == WINGET_AVAIL_UNAVAILABLE)) {
                sync_winget_snapshot(s);
                wg_done = true;
            }
        }

        if (!(twk_done && blt_done && wg_done)) {
            Sleep(50);
        }
    }

    lock_svc(s);
    s->scan_busy = false;
    if (twk_done && blt_done && wg_done) {
        s->scan_loaded = true;
    }
    s->tweak_scan_busy = !twk_done && s->tweak_svc != NULL;
    s->bloat_scan_busy = !blt_done && s->bloat_svc != NULL;
    s->winget_scan_busy = !wg_done && inv_wg != NULL;
    s->readiness_generation++;
    unlock_svc(s);
}

static bool wait_for_bloat_scan(fresh_service *s) {
    ensure_subservices(s);
    if (!s->bloat_svc) return false;
    bloat_service_status st;
    bloat_service_get_status(s->bloat_svc, &st);
    if (!st.apps_loaded && !st.apps_busy) {
        bloat_service_request_apps_scan(s->bloat_svc);
    }
    while (!is_cancelled_or_shutdown(s)) {
        bloat_service_get_status(s->bloat_svc, &st);
        if (!st.apps_busy && st.apps_loaded) {
            sync_bloat_snapshot(s);
            return true;
        }
        if (!st.apps_busy && st.apps_error[0]) {
            sync_bloat_snapshot(s);
            return false;
        }
        Sleep(50);
    }
    return false;
}

static bool wait_for_tweak_scan(fresh_service *s) {
    ensure_subservices(s);
    if (!s->tweak_svc) return false;
    tweak_service_status st;
    tweak_service_get_status(s->tweak_svc, &st);
    if (!st.scan_loaded && !st.scan_busy) {
        tweak_service_request_scan(s->tweak_svc);
    }
    while (!is_cancelled_or_shutdown(s)) {
        tweak_service_get_status(s->tweak_svc, &st);
        if (!st.scan_busy && st.scan_loaded) {
            sync_tweak_snapshot(s);
            return true;
        }
        Sleep(40);
    }
    return false;
}

static bool wait_for_winget_scan(fresh_service *s) {
    ensure_subservices(s);
    winget_service *wg = get_inventory_winget(s);
    if (!wg) return false;
    winget_service_status st;
    winget_service_get_status(wg, &st);
    if ((!st.inventory_loaded || st.inventory_preliminary) && !st.inventory_busy &&
        st.availability != WINGET_AVAIL_UNAVAILABLE &&
        st.availability != WINGET_AVAIL_CHECKING) {
        winget_service_request_refresh(wg);
    }
    while (!is_cancelled_or_shutdown(s)) {
        winget_service_get_status(wg, &st);
        if (!st.inventory_busy && st.availability != WINGET_AVAIL_CHECKING &&
            ((st.inventory_loaded && !st.inventory_preliminary) ||
             st.availability == WINGET_AVAIL_UNAVAILABLE)) {
            sync_winget_snapshot(s);
            return st.availability == WINGET_AVAIL_READY;
        }
        Sleep(50);
    }
    return false;
}

/* ---------------- Step Runners ---------------- */

static void update_step(fresh_service *s, fresh_step_id id, fresh_step_status status,
                        size_t total, size_t completed, size_t succeeded, size_t failed,
                        const char *detail) {
    lock_svc(s);
    fresh_step_progress *sp = &s->steps[id];
    sp->status = status;
    sp->total_items = total;
    sp->completed_items = completed;
    sp->succeeded_items = succeeded;
    sp->failed_items = failed;
    if (detail) {
        snprintf(sp->detail, sizeof sp->detail, "%s", detail);
    }
    if (status == FRESH_STEP_RUNNING) {
        s->active_step_index = (int)id;
    }
    s->run_generation++;
    unlock_svc(s);
}

static void run_step_restore_point(fresh_service *s) {
    output_printf(s, "\x1b[1;36m==> Step: Create System Restore Point\x1b[0m\n");
    if (!s->is_admin) {
        output_printf(s, "\x1b[33mSkipped: Administrator privileges are required to create a System Restore Point.\x1b[0m\n\n");
        update_step(s, FRESH_STEP_RESTORE_POINT, FRESH_STEP_SKIPPED, 1, 1, 0, 0,
                    "Skipped (requires Administrator)");
        return;
    }

    update_step(s, FRESH_STEP_RESTORE_POINT, FRESH_STEP_RUNNING, 1, 0, 0, 0,
                "Creating Windows System Restore Point…");

    bool cancelled = false;
    int exit_code = 0;
    char err[200] = { 0 };
    bool ok = winkit_create_restore_point("WinKit Fresh Install Setup",
                                          rp_output_cb, rp_cancel_cb, s,
                                          &cancelled, &exit_code,
                                          err, sizeof err);
    if (cancelled || is_cancelled_or_shutdown(s)) {
        output_printf(s, "\x1b[33mRestore point creation cancelled.\x1b[0m\n\n");
        update_step(s, FRESH_STEP_RESTORE_POINT, FRESH_STEP_CANCELLED, 1, 0, 0, 0,
                    "Cancelled by user");
    } else if (ok) {
        output_printf(s, "\x1b[32m✓ System Restore Point created.\x1b[0m\n\n");
        update_step(s, FRESH_STEP_RESTORE_POINT, FRESH_STEP_SUCCEEDED, 1, 1, 1, 0,
                    "Restore point created");
    } else {
        output_printf(s, "\x1b[33m! Restore point not created: %s\x1b[0m\n\n",
                      err[0] ? err : "System Protection may be disabled or throttled.");
        update_step(s, FRESH_STEP_RESTORE_POINT, FRESH_STEP_FAILED, 1, 1, 0, 1,
                    err[0] ? err : "Could not create restore point");
    }
}

static bool run_step_bloat(fresh_service *s, const fresh_plan *plan) {
    output_printf(s, "\x1b[1;36m==> Step: Remove Preinstalled Bloatware\x1b[0m\n");
    update_step(s, FRESH_STEP_BLOAT, FRESH_STEP_RUNNING, 0, 0, 0, 0,
                "Scanning installed preinstalled apps…");

    if (!wait_for_bloat_scan(s)) {
        if (is_cancelled_or_shutdown(s)) {
            update_step(s, FRESH_STEP_BLOAT, FRESH_STEP_CANCELLED, 0, 0, 0, 0, "Cancelled");
            return false;
        }
        output_printf(s, "\x1b[31mFailed to scan installed bloatware.\x1b[0m\n\n");
        update_step(s, FRESH_STEP_BLOAT, FRESH_STEP_FAILED, 0, 0, 0, 1,
                    "Could not scan installed packages");
        return false;
    }

    bloat_app_list apps;
    bloat_app_list_init(&apps);
    lock_svc(s);
    bloat_app_list_copy(&apps, &s->bloat_apps);
    unlock_svc(s);

    /* Clear any leftover finished jobs in our internal bloat service before queuing. */
    bloat_service_clear_finished(s->bloat_svc);
    /* Drain stale events & output. */
    bloat_job stale;
    while (bloat_service_pop_event(s->bloat_svc, &stale)) {}
    forward_bloat_output(s);

    size_t queued = 0;
    bool deprov = plan->deprovision_bloat && s->is_admin;
    for (size_t i = 0; i < apps.count; ++i) {
        const bloat_app *a = &apps.items[i];
        if (a->tier == BLOAT_TIER_PROTECTED) continue;
        if ((a->presets & plan->bloat_presets) == 0) continue;
        if (bloat_service_enqueue_remove_app(s->bloat_svc, a, deprov, NULL)) {
            queued++;
        }
    }
    bloat_app_list_free(&apps);

    if (queued == 0) {
        output_printf(s, "\x1b[32m✓ Already clean — 0 matching bloat apps installed.\x1b[0m\n\n");
        update_step(s, FRESH_STEP_BLOAT, FRESH_STEP_SKIPPED, 0, 0, 0, 0,
                    "Already clean (0 matching apps)");
        return false;
    }

    char detail[200];
    snprintf(detail, sizeof detail, "Removing %zu bloat %s…",
             queued, queued == 1 ? "app" : "apps");
    update_step(s, FRESH_STEP_BLOAT, FRESH_STEP_RUNNING, queued, 0, 0, 0, detail);

    bool cancel_sent = false;
    size_t ok_count = 0, fail_count = 0, done_count = 0;
    bloat_job jobs_buf[BLOAT_MAX_JOBS];

    for (;;) {
        forward_bloat_output(s);
        while (bloat_service_pop_event(s->bloat_svc, &stale)) {}

        if (is_cancelled_or_shutdown(s) && !cancel_sent) {
            cancel_sent = true;
            bloat_service_cancel_all(s->bloat_svc);
        }

        bloat_service_status st;
        bloat_service_get_status(s->bloat_svc, &st);
        size_t jn = bloat_service_copy_jobs(s->bloat_svc, jobs_buf, BLOAT_MAX_JOBS);

        ok_count = 0;
        fail_count = 0;
        done_count = 0;
        const char *running_name = NULL;
        for (size_t i = 0; i < jn; ++i) {
            if (jobs_buf[i].status == BLOAT_JOB_RUNNING) {
                running_name = jobs_buf[i].name;
            } else if (jobs_buf[i].status == BLOAT_JOB_SUCCEEDED) {
                ok_count++;
                done_count++;
            } else if (jobs_buf[i].status == BLOAT_JOB_FAILED) {
                fail_count++;
                done_count++;
            } else if (jobs_buf[i].status == BLOAT_JOB_CANCELLED) {
                done_count++;
            }
        }

        if (running_name && running_name[0]) {
            snprintf(detail, sizeof detail, "Removing %s (%zu/%zu)…",
                     running_name, done_count + 1 <= queued ? done_count + 1 : queued, queued);
        } else {
            snprintf(detail, sizeof detail, "Removed %zu/%zu…", done_count, queued);
        }
        update_step(s, FRESH_STEP_BLOAT, FRESH_STEP_RUNNING,
                    queued, done_count, ok_count, fail_count, detail);

        if (!st.queue_running && st.queued_count == 0) {
            break;
        }
        Sleep(50);
    }

    forward_bloat_output(s);
    bloat_service_clear_finished(s->bloat_svc);

    if (cancel_sent || is_cancelled_or_shutdown(s)) {
        snprintf(detail, sizeof detail, "Cancelled (%zu/%zu removed)", ok_count, queued);
        update_step(s, FRESH_STEP_BLOAT, FRESH_STEP_CANCELLED, queued, done_count, ok_count, fail_count, detail);
    } else if (fail_count == 0) {
        snprintf(detail, sizeof detail, "Removed %zu bloat %s", ok_count, ok_count == 1 ? "app" : "apps");
        update_step(s, FRESH_STEP_BLOAT, FRESH_STEP_SUCCEEDED, queued, queued, ok_count, 0, detail);
    } else if (ok_count > 0) {
        snprintf(detail, sizeof detail, "Removed %zu/%zu (%zu failed)", ok_count, queued, fail_count);
        update_step(s, FRESH_STEP_BLOAT, FRESH_STEP_PARTIAL, queued, queued, ok_count, fail_count, detail);
    } else {
        snprintf(detail, sizeof detail, "Failed to remove %zu %s", fail_count, fail_count == 1 ? "app" : "apps");
        update_step(s, FRESH_STEP_BLOAT, FRESH_STEP_FAILED, queued, queued, 0, fail_count, detail);
    }

    return ok_count > 0;
}

static bool run_step_tweaks(fresh_service *s, const fresh_plan *plan,
                            bool *explorer_out, bool *reboot_out) {
    output_printf(s, "\x1b[1;36m==> Step: Apply Windows Tweaks\x1b[0m\n");
    update_step(s, FRESH_STEP_TWEAKS, FRESH_STEP_RUNNING, 0, 0, 0, 0,
                "Evaluating current Windows tweak states…");

    if (!wait_for_tweak_scan(s)) {
        if (is_cancelled_or_shutdown(s)) {
            update_step(s, FRESH_STEP_TWEAKS, FRESH_STEP_CANCELLED, 0, 0, 0, 0, "Cancelled");
            return false;
        }
        update_step(s, FRESH_STEP_TWEAKS, FRESH_STEP_FAILED, 0, 0, 0, 1,
                    "Could not inspect current tweak state");
        return false;
    }

    tweak_state live[TWEAK_MAX_ITEMS];
    memset(live, 0, sizeof live);
    size_t count = tweak_service_copy_states(s->tweak_svc, live, TWEAK_MAX_ITEMS);

    bool mask[TWEAK_MAX_ITEMS] = { 0 };
    bool desired[TWEAK_MAX_ITEMS] = { 0 };
    size_t to_apply = 0;
    size_t already_applied = 0;
    size_t admin_skipped = 0;

    for (size_t i = 0; i < count; ++i) {
        const tweak_def *def = tweak_catalog_get(i);
        desired[i] = (live[i] == TWEAK_STATE_APPLIED);
        if (!def || (def->presets & plan->tweak_presets) == 0) continue;
        if (live[i] == TWEAK_STATE_APPLIED) {
            already_applied++;
            continue;
        }
        if (def->needs_admin && !s->is_admin) {
            admin_skipped++;
            continue;
        }
        mask[i] = true;
        desired[i] = true;
        to_apply++;
    }

    if (admin_skipped > 0) {
        output_printf(s, "\x1b[33mNote: %zu system-wide %s skipped (requires Administrator).\x1b[0m\n",
                      admin_skipped, admin_skipped == 1 ? "tweak" : "tweaks");
    }

    if (to_apply == 0) {
        char detail[200];
        if (already_applied > 0 && admin_skipped == 0) {
            snprintf(detail, sizeof detail, "Already applied (%zu %s)",
                     already_applied, already_applied == 1 ? "tweak" : "tweaks");
        } else if (admin_skipped > 0) {
            snprintf(detail, sizeof detail, "Skipped (%zu require Administrator)", admin_skipped);
        } else {
            snprintf(detail, sizeof detail, "No tweaks selected");
        }
        output_printf(s, "\x1b[32m✓ %s.\x1b[0m\n\n", detail);
        update_step(s, FRESH_STEP_TWEAKS, FRESH_STEP_SKIPPED, 0, 0, 0, 0, detail);
        return false;
    }

    /* Drain stale tweak events/output before applying. */
    tweak_event ev;
    while (tweak_service_pop_event(s->tweak_svc, &ev)) {}
    forward_tweak_output(s);

    char detail[200];
    snprintf(detail, sizeof detail, "Applying %zu Windows %s (saving backup)…",
             to_apply, to_apply == 1 ? "tweak" : "tweaks");
    update_step(s, FRESH_STEP_TWEAKS, FRESH_STEP_RUNNING, to_apply, 0, 0, 0, detail);

    /* Restore point is handled once by Phase 1. */
    if (!tweak_service_request_apply(s->tweak_svc, mask, desired, count, false)) {
        output_printf(s, "\x1b[31mCould not start tweak apply.\x1b[0m\n\n");
        update_step(s, FRESH_STEP_TWEAKS, FRESH_STEP_FAILED, to_apply, 0, 0, to_apply,
                    "Tweak service busy");
        return false;
    }

    bool got_event = false;
    tweak_event final_ev;
    memset(&final_ev, 0, sizeof final_ev);

    for (;;) {
        forward_tweak_output(s);
        while (tweak_service_pop_event(s->tweak_svc, &ev)) {
            final_ev = ev;
            got_event = true;
        }
        tweak_service_status st;
        tweak_service_get_status(s->tweak_svc, &st);
        if (!st.apply_busy && (got_event || is_shutdown(s))) {
            break;
        }
        Sleep(50);
    }
    forward_tweak_output(s);
    sync_tweak_snapshot(s);

    if (got_event) {
        if (final_ev.explorer_restart_needed && explorer_out) *explorer_out = true;
        if (final_ev.reboot_needed && reboot_out) *reboot_out = true;
        if (final_ev.failed_count == 0) {
            snprintf(detail, sizeof detail, "Applied %zu %s (backup saved)",
                     final_ev.applied_ok, final_ev.applied_ok == 1 ? "tweak" : "tweaks");
            update_step(s, FRESH_STEP_TWEAKS, FRESH_STEP_SUCCEEDED,
                        to_apply, to_apply, final_ev.applied_ok, 0, detail);
        } else if (final_ev.applied_ok > 0) {
            snprintf(detail, sizeof detail, "Applied %zu, %zu failed",
                     final_ev.applied_ok, final_ev.failed_count);
            update_step(s, FRESH_STEP_TWEAKS, FRESH_STEP_PARTIAL,
                        to_apply, to_apply, final_ev.applied_ok, final_ev.failed_count, detail);
        } else {
            snprintf(detail, sizeof detail, "%zu %s failed",
                     final_ev.failed_count, final_ev.failed_count == 1 ? "tweak" : "tweaks");
            update_step(s, FRESH_STEP_TWEAKS, FRESH_STEP_FAILED,
                        to_apply, to_apply, 0, final_ev.failed_count, detail);
        }
        return final_ev.applied_ok > 0;
    }

    update_step(s, FRESH_STEP_TWEAKS, FRESH_STEP_FAILED, to_apply, 0, 0, to_apply,
                "Interrupted before completion");
    return false;
}

typedef struct {
    const char *id;
    const char *name;
    const char *source;
} fresh_pkg_req;

static bool run_winget_batch_step(fresh_service *s,
                                  fresh_step_id step_id,
                                  const char *step_banner,
                                  winget_job_kind kind,
                                  const fresh_pkg_req *reqs,
                                  size_t req_count,
                                  size_t already_installed_count,
                                  bool silent,
                                  bool *reboot_out) {
    output_printf(s, "\x1b[1;36m==> Step: %s\x1b[0m\n", step_banner);
    update_step(s, step_id, FRESH_STEP_RUNNING, req_count, 0, 0, 0,
                "Checking WinGet availability…");

    if (!wait_for_winget_scan(s)) {
        if (is_cancelled_or_shutdown(s)) {
            update_step(s, step_id, FRESH_STEP_CANCELLED, req_count, 0, 0, 0, "Cancelled");
            return false;
        }
        output_printf(s, "\x1b[31mWinGet (App Installer) is not available on this PC.\x1b[0m\n\n");
        update_step(s, step_id, FRESH_STEP_FAILED, req_count, 0, 0, req_count > 0 ? req_count : 1,
                    "WinGet is not available");
        return false;
    }

    if (req_count == 0) {
        char detail[200];
        if (already_installed_count > 0) {
            snprintf(detail, sizeof detail, "All %zu selected already installed", already_installed_count);
        } else if (kind == WINGET_JOB_UPGRADE) {
            snprintf(detail, sizeof detail, "All installed apps are up to date");
        } else {
            snprintf(detail, sizeof detail, "Nothing selected to install");
        }
        output_printf(s, "\x1b[32m✓ %s.\x1b[0m\n\n", detail);
        update_step(s, step_id, FRESH_STEP_SKIPPED, 0, 0, 0, 0, detail);
        return false;
    }

    ensure_winget_job_service(s);
    if (!s->winget_svc) {
        update_step(s, step_id, FRESH_STEP_FAILED, req_count, 0, 0, req_count,
                    "Could not initialize WinGet runner");
        return false;
    }

    winget_service_clear_finished(s->winget_svc);
    winget_job stale;
    while (winget_service_pop_event(s->winget_svc, &stale)) {}
    forward_winget_output(s);

    size_t queued = 0;
    for (size_t i = 0; i < req_count; ++i) {
        if (winget_service_enqueue(s->winget_svc, kind,
                                   reqs[i].id, reqs[i].name,
                                   reqs[i].source, silent, NULL)) {
            queued++;
        }
    }

    if (queued == 0) {
        update_step(s, step_id, FRESH_STEP_SKIPPED, 0, 0, 0, 0, "No packages queued");
        return false;
    }

    const char *verb = (kind == WINGET_JOB_UPGRADE) ? "Upgrading" : "Installing";
    const char *past = (kind == WINGET_JOB_UPGRADE) ? "Upgraded" : "Installed";

    char detail[200];
    snprintf(detail, sizeof detail, "%s %zu %s…", verb, queued, queued == 1 ? "package" : "packages");
    update_step(s, step_id, FRESH_STEP_RUNNING, queued, 0, 0, 0, detail);

    bool cancel_sent = false;
    size_t ok_count = 0, fail_count = 0, done_count = 0;
    winget_job jobs_buf[WINGET_MAX_JOBS];

    for (;;) {
        forward_winget_output(s);
        while (winget_service_pop_event(s->winget_svc, &stale)) {
            if (stale.status == WINGET_JOB_SUCCEEDED &&
                (DWORD)stale.exit_code == ERROR_SUCCESS_REBOOT_REQUIRED && reboot_out) {
                *reboot_out = true;
            }
        }

        if (is_cancelled_or_shutdown(s) && !cancel_sent) {
            cancel_sent = true;
            winget_service_cancel_all(s->winget_svc);
        }

        winget_service_status st;
        winget_service_get_status(s->winget_svc, &st);
        size_t jn = winget_service_copy_jobs(s->winget_svc, jobs_buf, WINGET_MAX_JOBS);

        ok_count = 0;
        fail_count = 0;
        done_count = 0;
        const char *running_name = NULL;
        for (size_t i = 0; i < jn; ++i) {
            if (jobs_buf[i].status == WINGET_JOB_RUNNING) {
                running_name = jobs_buf[i].name;
            } else if (jobs_buf[i].status == WINGET_JOB_SUCCEEDED) {
                ok_count++;
                done_count++;
            } else if (jobs_buf[i].status == WINGET_JOB_FAILED) {
                /* 0x8A150019 = Package is already installed: treat cleanly as ok in Fresh Install. */
                if ((uint32_t)jobs_buf[i].exit_code == 0x8A150019u) {
                    ok_count++;
                } else {
                    fail_count++;
                }
                done_count++;
            } else if (jobs_buf[i].status == WINGET_JOB_CANCELLED) {
                done_count++;
            }
        }

        if (running_name && running_name[0]) {
            snprintf(detail, sizeof detail, "%s %s (%zu/%zu)…",
                     verb, running_name,
                     done_count + 1 <= queued ? done_count + 1 : queued, queued);
        } else {
            snprintf(detail, sizeof detail, "%s %zu/%zu…", past, done_count, queued);
        }
        update_step(s, step_id, FRESH_STEP_RUNNING, queued, done_count, ok_count, fail_count, detail);

        if (!st.queue_running && st.queued_count == 0) {
            break;
        }
        Sleep(50);
    }

    forward_winget_output(s);
    ensure_winget_job_service(s);
    if (!s->winget_svc) {
        update_step(s, step_id, FRESH_STEP_FAILED, req_count, 0, 0, req_count,
                    "Could not initialize WinGet runner");
        return false;
    }

    winget_service_clear_finished(s->winget_svc);

    if (cancel_sent || is_cancelled_or_shutdown(s)) {
        snprintf(detail, sizeof detail, "Cancelled (%zu/%zu completed)", ok_count, queued);
        update_step(s, step_id, FRESH_STEP_CANCELLED, queued, done_count, ok_count, fail_count, detail);
    } else if (fail_count == 0) {
        if (already_installed_count > 0) {
            snprintf(detail, sizeof detail, "%s %zu (%zu already present)",
                     past, ok_count, already_installed_count);
        } else {
            snprintf(detail, sizeof detail, "%s %zu %s",
                     past, ok_count, ok_count == 1 ? "package" : "packages");
        }
        update_step(s, step_id, FRESH_STEP_SUCCEEDED, queued, queued, ok_count, 0, detail);
    } else if (ok_count > 0) {
        snprintf(detail, sizeof detail, "%s %zu/%zu (%zu failed)", past, ok_count, queued, fail_count);
        update_step(s, step_id, FRESH_STEP_PARTIAL, queued, queued, ok_count, fail_count, detail);
    } else {
        snprintf(detail, sizeof detail, "Failed (%zu %s)", fail_count, fail_count == 1 ? "error" : "errors");
        update_step(s, step_id, FRESH_STEP_FAILED, queued, queued, 0, fail_count, detail);
    }

    return ok_count > 0;
}

static void execute_fresh_plan(fresh_service *s, const fresh_plan *plan) {
    ensure_subservices(s);

    bool planned[FRESH_STEP_COUNT] = {
        [FRESH_STEP_RESTORE_POINT] = plan->create_restore_point,
        [FRESH_STEP_BLOAT]         = plan->remove_bloat && plan->bloat_presets != 0,
        [FRESH_STEP_TWEAKS]        = plan->apply_tweaks && plan->tweak_presets != 0,
        [FRESH_STEP_RUNTIMES]      = plan->install_runtimes && fresh_plan_count_selected_runtimes(plan) > 0,
        [FRESH_STEP_APPS]          = plan->install_apps && fresh_plan_count_selected_apps(plan) > 0,
        [FRESH_STEP_UPGRADES]      = plan->upgrade_existing_apps,
    };

    lock_svc(s);
    s->run_active = true;
    s->run_cancelling = false;
    s->run_completed = false;
    s->run_cancelled = false;
    s->cancel_requested = false;
    s->active_step_index = -1;
    for (int i = 0; i < FRESH_STEP_COUNT; ++i) {
        memset(&s->steps[i], 0, sizeof s->steps[i]);
        s->steps[i].id = (fresh_step_id)i;
        s->steps[i].planned = planned[i];
        s->steps[i].status = planned[i] ? FRESH_STEP_PENDING : FRESH_STEP_IDLE;
        if (planned[i]) {
            snprintf(s->steps[i].detail, sizeof s->steps[i].detail, "Queued");
        }
    }
    s->run_generation++;
    unlock_svc(s);

    const fresh_profile_info *pinfo = fresh_profile_meta(fresh_plan_detect_profile(plan));
    output_printf(s, "\x1b[1;35m=== Starting Fresh Install Setup (%s) ===\x1b[0m\n\n",
                  pinfo ? pinfo->title : "Custom");
    app_log_info("Fresh Install setup started (profile=%s)", pinfo ? pinfo->id : "custom");

    bool changed_bloat = false;
    bool changed_tweaks = false;
    bool changed_apps = false;
    bool explorer_needed = false;
    bool reboot_needed = false;

    /* 1. Restore Point */
    if (planned[FRESH_STEP_RESTORE_POINT] && !is_cancelled_or_shutdown(s)) {
        run_step_restore_point(s);
    }

    /* 2. Remove Bloatware */
    if (planned[FRESH_STEP_BLOAT] && !is_cancelled_or_shutdown(s)) {
        changed_bloat = run_step_bloat(s, plan);
    }

    /* 3. Apply Windows Tweaks */
    if (planned[FRESH_STEP_TWEAKS] && !is_cancelled_or_shutdown(s)) {
        changed_tweaks = run_step_tweaks(s, plan, &explorer_needed, &reboot_needed);
    }

    /* 4. Essential Runtimes (needs WinGet list so already-installed runtimes are skipped) */
    if (planned[FRESH_STEP_RUNTIMES] && !is_cancelled_or_shutdown(s)) {
        bool wg_ok = wait_for_winget_scan(s);
        fresh_pkg_req reqs[FRESH_MAX_RUNTIMES];
        size_t req_count = 0;
        size_t already_inst = 0;
        if (wg_ok) {
            winget_package_list installed;
            winget_package_list_init(&installed);
            lock_svc(s);
            for (size_t i = 0; i < s->winget_installed.count; ++i) {
                winget_package_list_push(&installed, &s->winget_installed.items[i]);
            }
            unlock_svc(s);

            size_t rt_n = fresh_runtime_count();
            if (rt_n > FRESH_MAX_RUNTIMES) rt_n = FRESH_MAX_RUNTIMES;
            for (size_t i = 0; i < rt_n; ++i) {
                if (!plan->selected_runtimes[i]) continue;
                const fresh_runtime_entry *rt = fresh_runtime_get(i);
                if (!rt) continue;
                if (fresh_package_is_installed(rt->id, &installed)) {
                    already_inst++;
                    output_printf(s, "\x1b[2mSkipping %s (%s) — already installed.\x1b[0m\n",
                                  rt->name, rt->id);
                } else {
                    reqs[req_count++] = (fresh_pkg_req){ rt->id, rt->name, rt->source };
                }
            }
            winget_package_list_free(&installed);
        }
        if (run_winget_batch_step(s, FRESH_STEP_RUNTIMES, "Install Essential Runtimes",
                                  WINGET_JOB_INSTALL, reqs, req_count, already_inst,
                                  plan->silent_winget, &reboot_needed)) {
            changed_apps = true;
        }
    }

    /* 5. Essential Apps (curated popular apps + custom extra WinGet package IDs) */
    if (planned[FRESH_STEP_APPS] && !is_cancelled_or_shutdown(s)) {
        bool wg_ok = wait_for_winget_scan(s);
        fresh_pkg_req reqs[FRESH_MAX_APPS + FRESH_MAX_EXTRA_APPS];
        size_t req_count = 0;
        size_t already_inst = 0;
        if (wg_ok) {
            winget_package_list installed;
            winget_package_list_init(&installed);
            lock_svc(s);
            for (size_t i = 0; i < s->winget_installed.count; ++i) {
                winget_package_list_push(&installed, &s->winget_installed.items[i]);
            }
            unlock_svc(s);

            size_t app_n = apps_popular_count();
            if (app_n > FRESH_MAX_APPS) app_n = FRESH_MAX_APPS;
            for (size_t i = 0; i < app_n; ++i) {
                if (!plan->selected_apps[i]) continue;
                const apps_popular_entry *entry = apps_popular_get(i);
                if (!entry) continue;
                if (fresh_package_is_installed(entry->id, &installed)) {
                    already_inst++;
                    output_printf(s, "\x1b[2mSkipping %s (%s) — already installed.\x1b[0m\n",
                                  entry->name, entry->id);
                } else if (req_count < (FRESH_MAX_APPS + FRESH_MAX_EXTRA_APPS)) {
                    reqs[req_count++] = (fresh_pkg_req){ entry->id, entry->name, entry->source };
                }
            }

            size_t extra_n = plan->extra_app_count;
            if (extra_n > FRESH_MAX_EXTRA_APPS) extra_n = FRESH_MAX_EXTRA_APPS;
            for (size_t i = 0; i < extra_n; ++i) {
                const char *eid = plan->extra_app_ids[i];
                if (!eid[0] || !winget_is_valid_package_id(eid)) continue;
                bool dup = false;
                for (size_t k = 0; k < req_count; ++k) {
                    if (winkit_str_eq_ci(reqs[k].id, eid)) {
                        dup = true;
                        break;
                    }
                }
                if (dup) continue;
                if (fresh_package_is_installed(eid, &installed)) {
                    already_inst++;
                    output_printf(s, "\x1b[2mSkipping %s — already installed.\x1b[0m\n", eid);
                } else if (req_count < (FRESH_MAX_APPS + FRESH_MAX_EXTRA_APPS)) {
                    reqs[req_count++] = (fresh_pkg_req){ eid, eid, "" };
                }
            }
            winget_package_list_free(&installed);
        }
        if (run_winget_batch_step(s, FRESH_STEP_APPS, "Install Selected Apps",
                                  WINGET_JOB_INSTALL, reqs, req_count, already_inst,
                                  plan->silent_winget, &reboot_needed)) {
            changed_apps = true;
        }
    }

    /* 6. Upgrade Outdated Apps (skipping pinned packages) */
    if (planned[FRESH_STEP_UPGRADES] && !is_cancelled_or_shutdown(s)) {
        bool wg_ok = wait_for_winget_scan(s);
        winget_package_list updates;
        winget_package_list_init(&updates);
        fresh_pkg_req *reqs = NULL;
        size_t req_count = 0;
        if (wg_ok) {
            winget_service *inv_wg = get_inventory_winget(s);
            if (inv_wg) winget_service_copy_updates(inv_wg, &updates);
            if (updates.count > 0) {
                size_t cap = updates.count > WINGET_MAX_JOBS ? WINGET_MAX_JOBS : updates.count;
                reqs = malloc(cap * sizeof *reqs);
                if (reqs) {
                    for (size_t i = 0; i < updates.count && req_count < cap; ++i) {
                        if (updates.items[i].is_pinned) continue;
                        reqs[req_count++] = (fresh_pkg_req){
                            updates.items[i].id,
                            updates.items[i].name[0] ? updates.items[i].name : updates.items[i].id,
                            updates.items[i].source,
                        };
                    }
                }
            }
        }
        if (run_winget_batch_step(s, FRESH_STEP_UPGRADES, "Upgrade Outdated Apps",
                                  WINGET_JOB_UPGRADE, reqs, req_count, 0,
                                  plan->silent_winget, &reboot_needed)) {
            changed_apps = true;
        }
        free(reqs);
        winget_package_list_free(&updates);
    }

    /* Mark any remaining pending steps cancelled if run was cancelled. */
    bool was_cancelled = is_cancelled_or_shutdown(s);
    size_t ok_steps = 0, warn_steps = 0, fail_steps = 0;

    lock_svc(s);
    for (int i = 0; i < FRESH_STEP_COUNT; ++i) {
        if (!s->steps[i].planned) continue;
        if (was_cancelled && s->steps[i].status == FRESH_STEP_PENDING) {
            s->steps[i].status = FRESH_STEP_CANCELLED;
            snprintf(s->steps[i].detail, sizeof s->steps[i].detail, "Cancelled");
        }
        if (s->steps[i].status == FRESH_STEP_SUCCEEDED || s->steps[i].status == FRESH_STEP_SKIPPED) {
            ok_steps++;
        } else if (s->steps[i].status == FRESH_STEP_PARTIAL) {
            warn_steps++;
        } else if (s->steps[i].status == FRESH_STEP_FAILED) {
            fail_steps++;
        }
    }

    s->run_active = false;
    s->run_cancelling = false;
    s->run_completed = true;
    s->run_cancelled = was_cancelled;
    s->active_step_index = -1;
    if (explorer_needed) s->explorer_restart_recommended = true;
    if (reboot_needed) s->reboot_recommended = true;
    s->run_generation++;

    fresh_run_event ev;
    memset(&ev, 0, sizeof ev);
    ev.cancelled = was_cancelled;
    ev.had_errors = (fail_steps > 0 || warn_steps > 0);
    ev.changed_bloat = changed_bloat;
    ev.changed_tweaks = changed_tweaks;
    ev.changed_apps = changed_apps;
    ev.explorer_restart_needed = explorer_needed;
    ev.reboot_needed = reboot_needed;

    if (was_cancelled) {
        snprintf(ev.summary, sizeof ev.summary, "Fresh Install setup cancelled.");
    } else if (fail_steps == 0 && warn_steps == 0) {
        snprintf(ev.summary, sizeof ev.summary, "Fresh Install setup finished (%zu %s complete).",
                 ok_steps, ok_steps == 1 ? "step" : "steps");
    } else {
        snprintf(ev.summary, sizeof ev.summary,
                 "Fresh Install finished with issues (%zu ok, %zu warning/failed). See log.",
                 ok_steps, warn_steps + fail_steps);
    }
    event_push_locked(s, &ev);
    unlock_svc(s);

    output_printf(s, "\x1b[1;%sm=== %s ===\x1b[0m\n\n",
                  was_cancelled ? "33" : (ev.had_errors ? "33" : "32"), ev.summary);
    app_log_info("Fresh Install setup ended: %s", ev.summary);

    char hist_action[96];
    snprintf(hist_action, sizeof hist_action, "Fresh Install setup (%s)",
             pinfo ? pinfo->title : "Custom");
    winkit_history_record("Fresh Install", "fresh-install",
                          hist_action, ev.summary,
                          "Revert tweaks from Tweak backup or System Restore Point",
                          !was_cancelled && !ev.had_errors);

    /* Refresh readiness snapshots in background if anything changed (and not shutting down). */
    if (!is_shutdown(s) && (changed_bloat || changed_apps || changed_tweaks)) {
        run_readiness_scan(s);
    }
}

/* ---------------- Worker Thread ---------------- */

static DWORD WINAPI worker_thread_main(LPVOID param) {
    fresh_service *s = (fresh_service *)param;

    for (;;) {
        WaitForSingleObject(s->ev_work, 250);

        bool do_scan = false;
        bool do_run = false;
        fresh_plan plan;
        memset(&plan, 0, sizeof plan);

        lock_svc(s);
        if (s->shutdown) {
            unlock_svc(s);
            break;
        }
        if (s->run_requested) {
            s->run_requested = false;
            plan = s->pending_plan;
            do_run = true;
        } else if (s->scan_requested) {
            s->scan_requested = false;
            do_scan = true;
        }
        unlock_svc(s);

        if (do_run) {
            execute_fresh_plan(s, &plan);
        } else if (do_scan) {
            run_readiness_scan(s);
        }
    }

    if (s->winget_svc) {
        winget_service_destroy(s->winget_svc);
        s->winget_svc = NULL;
    }
    if (s->bloat_svc) {
        bloat_service_destroy(s->bloat_svc);
        s->bloat_svc = NULL;
    }
    if (s->tweak_svc) {
        tweak_service_destroy(s->tweak_svc);
        s->tweak_svc = NULL;
    }
    return 0;
}

/* ---------------- Public API ---------------- */

fresh_service *fresh_service_create(const char *backup_dir) {
    fresh_service *s = calloc(1, sizeof *s);
    if (!s) return NULL;

    InitializeCriticalSection(&s->mu);
    s->is_admin = app_is_process_elevated();
    s->active_step_index = -1;
    if (backup_dir && backup_dir[0]) {
        snprintf(s->backup_dir, sizeof s->backup_dir, "%s", backup_dir);
    }

    bloat_app_list_init(&s->bloat_apps);
    winget_package_list_init(&s->winget_installed);
    winget_package_list_init(&s->winget_updates);

    for (int i = 0; i < FRESH_STEP_COUNT; ++i) {
        s->steps[i].id = (fresh_step_id)i;
    }

    s->ev_work = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!s->ev_work) {
        DeleteCriticalSection(&s->mu);
        free(s);
        return NULL;
    }

    s->th_worker = CreateThread(NULL, 0, worker_thread_main, s, 0, NULL);
    if (!s->th_worker) {
        CloseHandle(s->ev_work);
        DeleteCriticalSection(&s->mu);
        free(s);
        return NULL;
    }
    return s;
}

void fresh_service_destroy(fresh_service *svc) {
    if (!svc) return;

    lock_svc(svc);
    svc->shutdown = true;
    svc->cancel_requested = true;
    unlock_svc(svc);

    if (svc->ev_work) SetEvent(svc->ev_work);
    if (svc->th_worker) {
        WaitForSingleObject(svc->th_worker, 8000);
        CloseHandle(svc->th_worker);
        svc->th_worker = NULL;
    }
    if (svc->ev_work) {
        CloseHandle(svc->ev_work);
        svc->ev_work = NULL;
    }

    bloat_app_list_free(&svc->bloat_apps);
    winget_package_list_free(&svc->winget_installed);
    winget_package_list_free(&svc->winget_updates);
    DeleteCriticalSection(&svc->mu);
    free(svc);
}

void fresh_service_set_shared_winget(fresh_service *svc, winget_service *shared_winget) {
    if (!svc) return;
    lock_svc(svc);
    svc->shared_winget = shared_winget;
    svc->synced_shared_wg_gen = 0;
    unlock_svc(svc);
}

void fresh_service_request_scan(fresh_service *svc) {
    if (!svc) return;
    lock_svc(svc);
    if (!svc->shutdown && !svc->run_active) {
        svc->scan_requested = true;
        svc->scan_busy = true;
        svc->readiness_generation++;
    }
    unlock_svc(svc);
    SetEvent(svc->ev_work);
}

bool fresh_service_start_run(fresh_service *svc, const fresh_plan *plan) {
    if (!svc || !plan) return false;
    if (fresh_plan_total_enabled_steps(plan) == 0) return false;

    lock_svc(svc);
    if (svc->shutdown || svc->run_active || svc->run_requested) {
        unlock_svc(svc);
        return false;
    }
    svc->pending_plan = *plan;
    svc->run_requested = true;
    svc->cancel_requested = false;
    svc->run_cancelling = false;
    svc->run_completed = false;
    svc->run_cancelled = false;
    svc->run_generation++;
    unlock_svc(svc);

    SetEvent(svc->ev_work);
    return true;
}

void fresh_service_cancel_run(fresh_service *svc) {
    if (!svc) return;
    lock_svc(svc);
    if (svc->run_active || svc->run_requested) {
        svc->cancel_requested = true;
        svc->run_cancelling = true;
        svc->run_generation++;
    }
    unlock_svc(svc);
    SetEvent(svc->ev_work);
}

void fresh_service_reset_run_state(fresh_service *svc) {
    if (!svc) return;
    lock_svc(svc);
    if (!svc->run_active && !svc->run_requested) {
        svc->run_completed = false;
        svc->run_cancelled = false;
        svc->active_step_index = -1;
        for (int i = 0; i < FRESH_STEP_COUNT; ++i) {
            memset(&svc->steps[i], 0, sizeof svc->steps[i]);
            svc->steps[i].id = (fresh_step_id)i;
        }
        svc->run_generation++;
    }
    unlock_svc(svc);
}

bool fresh_service_restart_explorer(fresh_service *svc) {
    if (!svc) return false;
    output_printf(svc, "\x1b[36m==> Restarting Windows Explorer…\x1b[0m\n");

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    memset(&pi, 0, sizeof pi);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    wchar_t cmd[] = L"taskkill.exe /F /IM explorer.exe";
    if (CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        WaitForSingleObject(pi.hProcess, 4000);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }

    HINSTANCE res = ShellExecuteW(NULL, L"open", L"explorer.exe", NULL, NULL, SW_SHOWNORMAL);
    bool ok = (INT_PTR)res > 32;
    if (ok) {
        lock_svc(svc);
        svc->explorer_restart_recommended = false;
        svc->run_generation++;
        unlock_svc(svc);
        output_printf(svc, "\x1b[32m✓ Explorer restarted.\x1b[0m\n\n");
    } else {
        output_printf(svc, "\x1b[31mCould not relaunch explorer.exe.\x1b[0m\n\n");
    }
    return ok;
}

bool fresh_service_open_windows_update(void) {
    HINSTANCE res = ShellExecuteW(NULL, L"open", L"ms-settings:windowsupdate",
                                  NULL, NULL, SW_SHOWNORMAL);
    return (INT_PTR)res > 32;
}

void fresh_service_get_status(fresh_service *svc, fresh_service_status *out) {
    if (!svc || !out) return;
    memset(out, 0, sizeof *out);
    lock_svc(svc);
    out->is_admin = svc->is_admin;
    out->scan_busy = svc->scan_busy || svc->scan_requested;
    out->scan_loaded = svc->scan_loaded;
    out->tweak_scan_busy = svc->tweak_scan_busy;
    out->tweak_scan_loaded = svc->tweak_scan_loaded;
    out->tweak_total = svc->tweak_total;
    out->tweak_applied = svc->tweak_applied;

    out->bloat_scan_busy = svc->bloat_scan_busy;
    out->bloat_scan_loaded = svc->bloat_scan_loaded;
    out->bloat_default_count = svc->bloat_default_count;
    out->bloat_oem_count = svc->bloat_oem_count;
    out->bloat_xbox_count = svc->bloat_xbox_count;
    snprintf(out->bloat_error, sizeof out->bloat_error, "%s", svc->bloat_error);

    out->winget_scan_busy = svc->winget_scan_busy;
    out->winget_scan_loaded = svc->winget_scan_loaded;
    out->winget_avail = svc->winget_avail;
    snprintf(out->winget_version, sizeof out->winget_version, "%s", svc->winget_version);
    out->winget_installed_count = svc->winget_installed.count;
    out->winget_updates_count = svc->winget_updates.count;
    snprintf(out->winget_error, sizeof out->winget_error, "%s", svc->winget_error);
    out->readiness_generation = svc->readiness_generation;

    out->run_active = svc->run_active || svc->run_requested;
    out->run_cancelling = svc->run_cancelling;
    out->run_completed = svc->run_completed;
    out->run_cancelled = svc->run_cancelled;
    out->active_step_index = svc->active_step_index;
    out->explorer_restart_recommended = svc->explorer_restart_recommended;
    out->reboot_recommended = svc->reboot_recommended;
    out->run_generation = svc->run_generation;
    out->has_pending_output = svc->output_len > 0;

    float accum = 0.0f;
    for (int i = 0; i < FRESH_STEP_COUNT; ++i) {
        const fresh_step_progress *sp = &svc->steps[i];
        if (!sp->planned) continue;
        out->steps_planned++;
        if (sp->status == FRESH_STEP_SUCCEEDED || sp->status == FRESH_STEP_SKIPPED ||
            sp->status == FRESH_STEP_PARTIAL || sp->status == FRESH_STEP_FAILED ||
            sp->status == FRESH_STEP_CANCELLED) {
            out->steps_done++;
            accum += 1.0f;
            if (sp->status == FRESH_STEP_FAILED || sp->status == FRESH_STEP_PARTIAL) {
                out->steps_failed++;
            }
        } else if (sp->status == FRESH_STEP_RUNNING) {
            if (sp->total_items > 0) {
                float frac = (float)sp->completed_items / (float)sp->total_items;
                if (frac > 0.95f) frac = 0.95f;
                accum += frac;
            } else {
                accum += 0.15f;
            }
        }
    }
    out->progress = (out->steps_planned > 0) ? (accum / (float)out->steps_planned) : 0.0f;
    if (out->progress > 1.0f) out->progress = 1.0f;
    unlock_svc(svc);
}

bool fresh_service_is_busy(fresh_service *svc) {
    if (!svc) return false;
    lock_svc(svc);
    bool busy = svc->scan_busy || svc->scan_requested ||
                svc->run_active || svc->run_requested ||
                svc->output_len > 0 || svc->event_count > 0;
    unlock_svc(svc);
    return busy;
}

size_t fresh_service_copy_steps(fresh_service *svc, fresh_step_progress *out, size_t cap) {
    if (!svc || !out || cap == 0) return 0;
    size_t n = FRESH_STEP_COUNT < cap ? FRESH_STEP_COUNT : cap;
    lock_svc(svc);
    memcpy(out, svc->steps, n * sizeof *out);
    unlock_svc(svc);
    return n;
}

size_t fresh_service_copy_tweak_states(fresh_service *svc, tweak_state *out, size_t cap) {
    if (!svc || !out || cap == 0) return 0;
    lock_svc(svc);
    size_t n = svc->tweak_total < cap ? svc->tweak_total : cap;
    memcpy(out, svc->tweak_states, n * sizeof *out);
    unlock_svc(svc);
    return n;
}

bool fresh_service_copy_bloat_apps(fresh_service *svc, bloat_app_list *dst) {
    if (!svc || !dst) return false;
    lock_svc(svc);
    bool ok = bloat_app_list_copy(dst, &svc->bloat_apps);
    unlock_svc(svc);
    return ok;
}

bool fresh_service_copy_installed_apps(fresh_service *svc, winget_package_list *dst) {
    if (!svc || !dst) return false;
    winget_package_list_clear(dst);
    lock_svc(svc);
    bool ok = true;
    for (size_t i = 0; i < svc->winget_installed.count; ++i) {
        if (!winget_package_list_push(dst, &svc->winget_installed.items[i])) {
            ok = false;
            break;
        }
    }
    unlock_svc(svc);
    return ok;
}

bool fresh_service_copy_updates(fresh_service *svc, winget_package_list *dst) {
    if (!svc || !dst) return false;
    winget_package_list_clear(dst);
    lock_svc(svc);
    bool ok = true;
    for (size_t i = 0; i < svc->winget_updates.count; ++i) {
        if (!winget_package_list_push(dst, &svc->winget_updates.items[i])) {
            ok = false;
            break;
        }
    }
    unlock_svc(svc);
    return ok;
}

size_t fresh_service_drain_output(fresh_service *svc, char *out, size_t cap) {
    if (!svc || !out || cap == 0) return 0;
    lock_svc(svc);
    size_t to_copy = svc->output_len < cap ? svc->output_len : cap;
    if (to_copy > 0) {
        size_t first = FRESH_OUTPUT_RING_CAP - svc->output_head;
        if (first > to_copy) first = to_copy;
        memcpy(out, svc->output_buf + svc->output_head, first);
        if (to_copy > first) {
            memcpy(out + first, svc->output_buf, to_copy - first);
        }
        svc->output_head = (svc->output_head + to_copy) % FRESH_OUTPUT_RING_CAP;
        svc->output_len -= to_copy;
    }
    unlock_svc(svc);
    return to_copy;
}

bool fresh_service_pop_event(fresh_service *svc, fresh_run_event *out) {
    if (!svc || !out) return false;
    lock_svc(svc);
    if (svc->event_count == 0) {
        unlock_svc(svc);
        return false;
    }
    *out = svc->events[svc->event_head];
    svc->event_head = (svc->event_head + 1) % FRESH_EVENT_CAP;
    svc->event_count--;
    unlock_svc(svc);
    return true;
}

/* ---------------- Blocking / Headless Plan Runner ---------------- */

static void strip_ansi_into_line(const char *src, size_t len, char *dst, size_t cap) {
    if (!dst || cap == 0) return;
    size_t out = 0;
    size_t i = 0;
    while (i < len && out + 1 < cap) {
        unsigned char c = (unsigned char)src[i];
        if (c == 0x1Bu) {
            ++i;
            if (i < len && src[i] == '[') {
                ++i;
                while (i < len && !((unsigned char)src[i] >= 0x40u && (unsigned char)src[i] <= 0x7Eu)) {
                    ++i;
                }
                if (i < len) ++i;
            } else if (i < len) {
                ++i;
            }
            continue;
        }
        if (c == '\r') {
            ++i;
            continue;
        }
        dst[out++] = src[i++];
    }
    dst[out] = '\0';
}

static void drain_sync_lines(fresh_service *svc, char *line_buf, size_t *line_len,
                             size_t line_cap, fresh_log_fn on_log, void *user) {
    char chunk[4096];
    for (;;) {
        size_t got = fresh_service_drain_output(svc, chunk, sizeof chunk);
        if (got == 0) break;
        if (!on_log) continue;

        for (size_t i = 0; i < got; ++i) {
            char c = chunk[i];
            if (c == '\n') {
                char clean[1024];
                strip_ansi_into_line(line_buf, *line_len, clean, sizeof clean);
                on_log(clean, user);
                *line_len = 0;
            } else if (*line_len + 1 < line_cap) {
                line_buf[(*line_len)++] = c;
            }
        }
    }
}

bool fresh_service_run_plan_sync(const fresh_plan *plan,
                                 const char *settings_dir,
                                 fresh_log_fn on_log, void *user,
                                 char *err, size_t err_cap) {
    if (err && err_cap > 0) err[0] = '\0';
    if (!plan) {
        if (err && err_cap > 0) snprintf(err, err_cap, "No Fresh Install plan provided.");
        return false;
    }
    if (fresh_plan_total_enabled_steps(plan) == 0) {
        if (err && err_cap > 0) snprintf(err, err_cap, "Fresh Install plan has no enabled steps.");
        return false;
    }

    fresh_service *svc = fresh_service_create(settings_dir);
    if (!svc) {
        if (err && err_cap > 0) snprintf(err, err_cap, "Could not initialize Fresh Install service.");
        return false;
    }

    if (!fresh_service_start_run(svc, plan)) {
        fresh_service_destroy(svc);
        if (err && err_cap > 0) snprintf(err, err_cap, "Could not start Fresh Install setup.");
        return false;
    }

    char line_buf[1024];
    size_t line_len = 0;
    fresh_run_event final_ev;
    memset(&final_ev, 0, sizeof final_ev);
    bool got_event = false;

    for (;;) {
        drain_sync_lines(svc, line_buf, &line_len, sizeof line_buf, on_log, user);

        fresh_run_event ev;
        while (fresh_service_pop_event(svc, &ev)) {
            final_ev = ev;
            got_event = true;
        }

        fresh_service_status st;
        fresh_service_get_status(svc, &st);
        if (!st.run_active && (st.run_completed || got_event)) {
            break;
        }
        Sleep(50);
    }

    drain_sync_lines(svc, line_buf, &line_len, sizeof line_buf, on_log, user);
    if (on_log && line_len > 0) {
        char clean[1024];
        strip_ansi_into_line(line_buf, line_len, clean, sizeof clean);
        if (clean[0]) on_log(clean, user);
    }

    fresh_service_destroy(svc);

    if (got_event && (final_ev.cancelled || final_ev.had_errors)) {
        if (err && err_cap > 0) {
            snprintf(err, err_cap, "%s",
                     final_ev.summary[0] ? final_ev.summary : "Fresh Install finished with errors.");
        }
        return false;
    }
    return true;
}
