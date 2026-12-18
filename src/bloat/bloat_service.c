#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0600
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif

#include <windows.h>
#include "bloat_service.h"
#include "app_log.h"
#include "platform.h"
#include "winkit_common.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    BLOAT_OUTPUT_RING_CAP = 128 * 1024,
    BLOAT_EVENT_CAP = 64,
    BLOAT_CAPTURE_MAX = 4 * 1024 * 1024,
};

struct bloat_service {
    CRITICAL_SECTION mu;
    bool shutdown;
    bool is_admin;

    HANDLE ev_scan;
    HANDLE ev_queue;
    HANDLE th_scan;
    HANDLE th_queue;

    bool apps_requested;
    bool apps_busy;
    bool apps_loaded;
    char apps_error[160];
    uint64_t apps_generation;
    bloat_app_list apps;

    bool features_requested;
    bool features_busy;
    bool features_loaded;
    bool features_needs_admin;
    char features_error[160];
    uint64_t features_generation;
    bloat_feature_list features;

    bool startup_loaded;
    uint64_t startup_generation;
    bloat_startup_list startup;

    HANDLE active_scan_proc;

    bloat_job jobs[BLOAT_MAX_JOBS];
    size_t job_count;
    uint64_t next_job_id;
    uint64_t queue_generation;
    bool queue_running;
    bool cancel_current_job;
    HANDLE active_job_proc;

    bloat_job events[BLOAT_EVENT_CAP];
    size_t event_head;
    size_t event_count;

    char output_buf[BLOAT_OUTPUT_RING_CAP];
    size_t output_head;
    size_t output_len;
};

static void lock_svc(bloat_service *s) { EnterCriticalSection(&s->mu); }
static void unlock_svc(bloat_service *s) { LeaveCriticalSection(&s->mu); }

static void output_push_locked(bloat_service *s, const char *data, size_t len) {
    if (!data || len == 0) return;
    if (len >= BLOAT_OUTPUT_RING_CAP) {
        data += (len - BLOAT_OUTPUT_RING_CAP);
        len = BLOAT_OUTPUT_RING_CAP;
        s->output_head = 0;
        s->output_len = 0;
    }
    if (s->output_len + len > BLOAT_OUTPUT_RING_CAP) {
        size_t drop = (s->output_len + len) - BLOAT_OUTPUT_RING_CAP;
        s->output_head = (s->output_head + drop) % BLOAT_OUTPUT_RING_CAP;
        s->output_len -= drop;
    }
    size_t write_pos = (s->output_head + s->output_len) % BLOAT_OUTPUT_RING_CAP;
    size_t first = BLOAT_OUTPUT_RING_CAP - write_pos;
    if (first > len) first = len;
    memcpy(s->output_buf + write_pos, data, first);
    if (len > first) memcpy(s->output_buf, data + first, len - first);
    s->output_len += len;
}

static void output_printf(bloat_service *s, const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    size_t len = (size_t)n;
    if (len >= sizeof buf) len = sizeof buf - 1;
    lock_svc(s);
    output_push_locked(s, buf, len);
    unlock_svc(s);
}

static void bloat_rp_output_cb(const char *text, size_t len, void *user) {
    bloat_service *s = (bloat_service *)user;
    lock_svc(s);
    output_push_locked(s, text, len);
    unlock_svc(s);
}

static bool bloat_rp_cancel_cb(void *user) {
    bloat_service *s = (bloat_service *)user;
    lock_svc(s);
    bool stop = s->cancel_current_job || s->shutdown;
    unlock_svc(s);
    return stop;
}

static void event_push_locked(bloat_service *s, const bloat_job *job) {
    if (s->event_count >= BLOAT_EVENT_CAP) {
        s->event_head = (s->event_head + 1) % BLOAT_EVENT_CAP;
        s->event_count--;
    }
    size_t idx = (s->event_head + s->event_count) % BLOAT_EVENT_CAP;
    s->events[idx] = *job;
    s->event_count++;
}

static wchar_t *utf8_to_wide_alloc(const char *s) {
    if (!s) return NULL;
    int wlen = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (wlen <= 0) return NULL;
    wchar_t *w = malloc((size_t)wlen * sizeof(wchar_t));
    if (!w) return NULL;
    if (MultiByteToWideChar(CP_UTF8, 0, s, -1, w, wlen) <= 0) {
        free(w);
        return NULL;
    }
    return w;
}

static void wide_to_utf8(const wchar_t *w, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!w || !w[0]) return;
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL);
    if (n <= 0) out[0] = '\0';
    else out[cap - 1] = '\0';
}

/* ---------------- Hidden Process Runner ---------------- */

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
    bool stream_to_output;
    bloat_service *svc;
} proc_capture;

static void proc_capture_append(proc_capture *c, const char *data, size_t n) {
    if (c->stream_to_output && c->svc) {
        lock_svc(c->svc);
        output_push_locked(c->svc, data, n);
        unlock_svc(c->svc);
    }
    if (!c->buf && c->cap == 0) {
        c->cap = 8192;
        c->buf = malloc(c->cap);
        if (!c->buf) { c->cap = 0; return; }
        c->buf[0] = '\0';
    }
    if (!c->buf || c->len >= BLOAT_CAPTURE_MAX) return;
    if (c->len + n + 1 > c->cap) {
        size_t next = c->cap * 2;
        while (next < c->len + n + 1 && next < BLOAT_CAPTURE_MAX + 1) next *= 2;
        if (next > BLOAT_CAPTURE_MAX + 1) next = BLOAT_CAPTURE_MAX + 1;
        char *grown = realloc(c->buf, next);
        if (!grown) return;
        c->buf = grown;
        c->cap = next;
    }
    size_t room = (c->cap - 1) - c->len;
    if (n > room) n = room;
    memcpy(c->buf + c->len, data, n);
    c->len += n;
    c->buf[c->len] = '\0';
}

static bool run_cmdline(bloat_service *s, const char *full_cmd, bool is_job,
                        bool stream_output, char **stdout_out,
                        DWORD *exit_code_out, bool *cancelled_out) {
    if (stdout_out) *stdout_out = NULL;
    if (exit_code_out) *exit_code_out = 1;
    if (cancelled_out) *cancelled_out = false;

    wchar_t *wcmd = utf8_to_wide_alloc(full_cmd);
    if (!wcmd) return false;

    SECURITY_ATTRIBUTES sa = { .nLength = sizeof sa, .bInheritHandle = TRUE };
    HANDLE rd = NULL, wr = NULL;
    if (!CreatePipe(&rd, &wr, &sa, 0)) {
        free(wcmd);
        return false;
    }
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = wr;
    si.hStdError = wr;

    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof pi);
    BOOL started = CreateProcessW(NULL, wcmd, NULL, NULL, TRUE,
                                  CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    free(wcmd);
    CloseHandle(wr);
    if (!started) {
        CloseHandle(rd);
        return false;
    }

    lock_svc(s);
    if (is_job) s->active_job_proc = pi.hProcess;
    else s->active_scan_proc = pi.hProcess;
    unlock_svc(s);

    proc_capture cap;
    memset(&cap, 0, sizeof cap);
    cap.stream_to_output = stream_output;
    cap.svc = s;

    bool cancelled = false;
    char chunk[4096];
    for (;;) {
        DWORD avail = 0;
        if (PeekNamedPipe(rd, NULL, 0, NULL, &avail, NULL) && avail > 0) {
            DWORD got = 0;
            if (ReadFile(rd, chunk, sizeof chunk, &got, NULL) && got > 0) {
                proc_capture_append(&cap, chunk, got);
            }
        } else {
            DWORD wait = WaitForSingleObject(pi.hProcess, 60);
            if (wait == WAIT_OBJECT_0) {
                for (;;) {
                    DWORD got = 0;
                    if (!ReadFile(rd, chunk, sizeof chunk, &got, NULL) || got == 0) break;
                    proc_capture_append(&cap, chunk, got);
                }
                break;
            }
            lock_svc(s);
            bool stop = s->shutdown || (is_job && s->cancel_current_job);
            unlock_svc(s);
            if (stop) {
                cancelled = true;
                TerminateProcess(pi.hProcess, 1);
                WaitForSingleObject(pi.hProcess, 2000);
                break;
            }
        }
    }

    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);

    lock_svc(s);
    if (is_job) s->active_job_proc = NULL;
    else s->active_scan_proc = NULL;
    unlock_svc(s);

    CloseHandle(rd);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    if (exit_code_out) *exit_code_out = code;
    if (cancelled_out) *cancelled_out = cancelled;
    if (stdout_out) *stdout_out = cap.buf;
    else free(cap.buf);

    return !cancelled && code == 0;
}

static bool run_ps_command(bloat_service *s, const char *ps_cmd, bool is_job,
                           bool stream_output, char **stdout_out,
                           DWORD *exit_code_out, bool *cancelled_out) {
    size_t cmd_cap = strlen(ps_cmd) + 128;
    char *full_cmd = malloc(cmd_cap);
    if (!full_cmd) return false;
    snprintf(full_cmd, cmd_cap,
             "powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -Command \"%s\"",
             ps_cmd);
    bool ok = run_cmdline(s, full_cmd, is_job, stream_output, stdout_out, exit_code_out, cancelled_out);
    free(full_cmd);
    return ok;
}

/* ---------------- Native Startup Enumeration & Toggle ---------------- */

static bool read_startup_approved(HKEY root, const wchar_t *subkey, const wchar_t *val_name) {
    HKEY h = NULL;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ, &h) != ERROR_SUCCESS) return true;
    uint8_t buf[32] = { 0 };
    DWORD type = 0, sz = sizeof buf;
    LONG r = RegQueryValueExW(h, val_name, NULL, &type, buf, &sz);
    RegCloseKey(h);
    if (r != ERROR_SUCCESS || type != REG_BINARY) return true;
    return bloat_startup_approved_is_enabled(buf, sz);
}

static void scan_run_key(HKEY root, const wchar_t *run_subkey,
                         const wchar_t *approved_subkey,
                         const char *location_label,
                         bool is_hklm, bool is_wow64,
                         bloat_startup_list *out) {
    HKEY h = NULL;
    if (RegOpenKeyExW(root, run_subkey, 0, KEY_READ, &h) != ERROR_SUCCESS) return;

    wchar_t val_name[256];
    BYTE data[1024];
    for (DWORD idx = 0;; ++idx) {
        DWORD name_len = (DWORD)(sizeof val_name / sizeof val_name[0]);
        DWORD data_len = sizeof data - sizeof(wchar_t);
        DWORD type = 0;
        LONG r = RegEnumValueW(h, idx, val_name, &name_len, NULL, &type, data, &data_len);
        if (r == ERROR_NO_MORE_ITEMS) break;
        if (r != ERROR_SUCCESS) continue;
        if (type != REG_SZ && type != REG_EXPAND_SZ) continue;

        data[data_len] = 0;
        data[data_len + 1] = 0;
        bloat_startup st;
        memset(&st, 0, sizeof st);
        wide_to_utf8(val_name, st.name, sizeof st.name);
        wide_to_utf8((const wchar_t *)data, st.command, sizeof st.command);
        snprintf(st.location, sizeof st.location, "%s", location_label);
        st.is_hklm = is_hklm;
        st.is_wow64 = is_wow64;
        st.is_folder = false;
        st.enabled = read_startup_approved(root, approved_subkey, val_name);
        if (st.name[0]) bloat_startup_list_push(out, &st);
    }
    RegCloseKey(h);
}

static void scan_startup_folder(bloat_startup_list *out) {
    wchar_t appdata[MAX_PATH] = { 0 };
    DWORD n = GetEnvironmentVariableW(L"APPDATA", appdata, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return;

    wchar_t dir[MAX_PATH * 2];
    swprintf(dir, sizeof dir / sizeof dir[0],
             L"%ls\\Microsoft\\Windows\\Start Menu\\Programs\\Startup", appdata);
    wchar_t pat[MAX_PATH * 2];
    swprintf(pat, sizeof pat / sizeof pat[0], L"%ls\\*", dir);

    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (_wcsicmp(fd.cFileName, L"desktop.ini") == 0) continue;

        bloat_startup st;
        memset(&st, 0, sizeof st);
        wide_to_utf8(fd.cFileName, st.name, sizeof st.name);
        wchar_t full[MAX_PATH * 2];
        swprintf(full, sizeof full / sizeof full[0], L"%ls\\%ls", dir, fd.cFileName);
        wide_to_utf8(full, st.command, sizeof st.command);
        snprintf(st.location, sizeof st.location, "User Startup Folder");
        st.is_hklm = false;
        st.is_wow64 = false;
        st.is_folder = true;
        st.enabled = read_startup_approved(
            HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\StartupFolder",
            fd.cFileName);
        if (st.name[0]) bloat_startup_list_push(out, &st);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

static void enumerate_startup_entries(bloat_startup_list *out) {
    bloat_startup_list_free(out);
    scan_run_key(HKEY_CURRENT_USER,
                 L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                 L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run",
                 "Current User (HKCU)", false, false, out);
    scan_run_key(HKEY_LOCAL_MACHINE,
                 L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Run",
                 L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run",
                 "All Users (HKLM)", true, false, out);
    scan_run_key(HKEY_LOCAL_MACHINE,
                 L"SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Run",
                 L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run32",
                 "All Users 32-bit (HKLM)", true, true, out);
    scan_startup_folder(out);
}

/* ---------------- Worker Threads ---------------- */

static DWORD WINAPI scan_worker_thread(LPVOID param) {
    bloat_service *s = param;
    for (;;) {
        WaitForSingleObject(s->ev_scan, INFINITE);

        for (;;) {
            lock_svc(s);
            if (s->shutdown) {
                unlock_svc(s);
                return 0;
            }
            bool do_apps = s->apps_requested;
            bool do_feats = s->features_requested;
            bool is_admin = s->is_admin;
            if (!do_apps && !do_feats) {
                unlock_svc(s);
                break;
            }
            if (do_apps) {
                s->apps_requested = false;
                s->apps_busy = true;
                s->apps_error[0] = '\0';
            }
            if (do_feats) {
                s->features_requested = false;
                s->features_busy = true;
                s->features_error[0] = '\0';
            }
            unlock_svc(s);

            if (do_apps) {
                char *json = NULL;
                DWORD code = 0;
                const char *appx_cmd = is_admin
                    ? "[Console]::OutputEncoding=[System.Text.Encoding]::UTF8; "
                      "@(Get-AppxPackage -AllUsers | Select-Object Name,PackageFullName,Publisher,Version,InstallLocation,IsFramework,IsResourcePackage,NonRemovable) | ConvertTo-Json -Compress"
                    : "[Console]::OutputEncoding=[System.Text.Encoding]::UTF8; "
                      "@(Get-AppxPackage | Select-Object Name,PackageFullName,Publisher,Version,InstallLocation,IsFramework,IsResourcePackage,NonRemovable) | ConvertTo-Json -Compress";
                bool ok = run_ps_command(s, appx_cmd, false, false, &json, &code, NULL);

                bloat_app_list next_apps;
                bloat_app_list_init(&next_apps);
                bool parsed = ok && json && bloat_parse_appx_json(json, &next_apps);
                free(json);

                if (parsed && is_admin) {
                    char *prov_json = NULL;
                    if (run_ps_command(
                            s,
                            "[Console]::OutputEncoding=[System.Text.Encoding]::UTF8; "
                            "@(Get-AppxProvisionedPackage -Online | Select-Object DisplayName,PackageName) | ConvertTo-Json -Compress",
                            false, false, &prov_json, NULL, NULL) && prov_json) {
                        bloat_merge_provisioned_json(prov_json, &next_apps);
                    }
                    free(prov_json);
                }

                /* Also check WinGet for OneDrive / Copilot / Edge (Win11Debloat hybrid model) */
                if (parsed) {
                    char *wg_out = NULL;
                    if (run_cmdline(s, "winget.exe list --accept-source-agreements --disable-interactivity",
                                    false, false, &wg_out, NULL, NULL) && wg_out) {
                        bloat_merge_winget_list(wg_out, &next_apps);
                    }
                    free(wg_out);
                }

                bloat_startup_list next_startup;
                bloat_startup_list_init(&next_startup);
                enumerate_startup_entries(&next_startup);

                lock_svc(s);
                if (parsed) {
                    bloat_app_list_free(&s->apps);
                    s->apps = next_apps;
                    s->apps_loaded = true;
                    s->apps_generation++;
                    app_log_info("Bloat: scanned %zu packages", s->apps.count);
                } else {
                    bloat_app_list_free(&next_apps);
                    snprintf(s->apps_error, sizeof s->apps_error,
                             "Could not enumerate Windows apps (PowerShell exit %lu).", (unsigned long)code);
                }
                bloat_startup_list_free(&s->startup);
                s->startup = next_startup;
                s->startup_loaded = true;
                s->startup_generation++;
                s->apps_busy = false;
                unlock_svc(s);
            }

            if (do_feats) {
                if (!is_admin) {
                    lock_svc(s);
                    s->features_needs_admin = true;
                    s->features_busy = false;
                    s->features_generation++;
                    unlock_svc(s);
                } else {
                    char *json = NULL;
                    DWORD code = 0;
                    bool ok = run_ps_command(
                        s,
                        "[Console]::OutputEncoding=[System.Text.Encoding]::UTF8; "
                        "@(Get-WindowsCapability -Online | Where-Object {$_.State -eq 'Installed'} | Select-Object Name,@{N='State';E={$_.State.ToString()}}) | ConvertTo-Json -Compress",
                        false, false, &json, &code, NULL);

                    bloat_feature_list next_feats;
                    bloat_feature_list_init(&next_feats);
                    bool parsed = ok && json && bloat_parse_capabilities_json(json, &next_feats);
                    free(json);

                    lock_svc(s);
                    s->features_needs_admin = false;
                    if (parsed) {
                        bloat_feature_list_free(&s->features);
                        s->features = next_feats;
                        s->features_loaded = true;
                        s->features_generation++;
                        app_log_info("Bloat: scanned %zu optional capabilities", s->features.count);
                    } else {
                        bloat_feature_list_free(&next_feats);
                        snprintf(s->features_error, sizeof s->features_error,
                                 "Could not query Windows capabilities (exit %lu).", (unsigned long)code);
                    }
                    s->features_busy = false;
                    unlock_svc(s);
                }
            }
        }
    }
}

static DWORD WINAPI queue_worker_thread(LPVOID param) {
    bloat_service *s = param;
    for (;;) {
        WaitForSingleObject(s->ev_queue, INFINITE);

        for (;;) {
            lock_svc(s);
            if (s->shutdown) {
                s->queue_running = false;
                unlock_svc(s);
                return 0;
            }
            int next_idx = -1;
            for (size_t i = 0; i < s->job_count; ++i) {
                if (s->jobs[i].status == BLOAT_JOB_QUEUED) {
                    next_idx = (int)i;
                    break;
                }
            }
            if (next_idx < 0) {
                s->queue_running = false;
                unlock_svc(s);
                break;
            }
            s->queue_running = true;
            s->cancel_current_job = false;
            s->jobs[next_idx].status = BLOAT_JOB_RUNNING;
            s->jobs[next_idx].error[0] = '\0';
            s->jobs[next_idx].exit_code = 0;
            s->queue_generation++;
            bloat_job job = s->jobs[next_idx];
            bool is_admin = s->is_admin;
            unlock_svc(s);

            bool ok = false;
            bool cancelled = false;
            DWORD code = 0;
            char err[200] = { 0 };
            char cmd[1280];

            if (job.kind == BLOAT_JOB_CREATE_RESTORE_POINT) {
                output_printf(s, "\x1b[36m==> Creating Windows System Restore Point…\x1b[0m\n");
                int rp_code = -1;
                ok = winkit_create_restore_point("WinKit Remove Bloat",
                                                 bloat_rp_output_cb, bloat_rp_cancel_cb, s,
                                                 &cancelled, &rp_code, err, sizeof err);
                code = (DWORD)rp_code;
            } else if (job.kind == BLOAT_JOB_REMOVE_APP) {
                if (!bloat_is_safe_identifier(job.target_id)) {
                    snprintf(err, sizeof err, "Rejected unsafe package identifier.");
                } else if (job.method == BLOAT_METHOD_WINGET) {
                    output_printf(s, "\x1b[36m==> Uninstalling via WinGet: %s (%s)\x1b[0m\n",
                                  job.name, job.target_id);
                    snprintf(cmd, sizeof cmd,
                             "winget.exe uninstall --accept-source-agreements --disable-interactivity --id \"%s\"",
                             job.target_id);
                    char *wg_out = NULL;
                    ok = run_cmdline(s, cmd, true, true, &wg_out, &code, &cancelled);
                    if (!ok && !cancelled) {
                        /* Win11Debloat check: APPINSTALLER_CLI_ERROR_ADMIN_CONTEXT_ACTION_PROHIBITED (0x8A15007D) */
                        if (code == 0x8A15007Du ||
                            (wg_out && bloat_str_contains_ci(wg_out, "user scope cannot be uninstalled"))) {
                            snprintf(err, sizeof err,
                                     "User-scope package cannot be removed while elevated; run WinKit without Admin to uninstall it.");
                        } else {
                            snprintf(err, sizeof err, "WinGet uninstall exited with code 0x%08lX.", (unsigned long)code);
                        }
                    }
                    free(wg_out);
                } else {
                    output_printf(s, "\x1b[36m==> Removing app: %s (%s)\x1b[0m\n", job.name, job.target_id);
                    /* Win11Debloat technique: AllUsers scope when elevated + verify absence on Win10 0x80070002 */
                    const char *scope = (job.deprovision && is_admin) ? "-AllUsers " : "";
                    snprintf(cmd, sizeof cmd,
                             "try { Remove-AppxPackage %s-Package '%s' -ErrorAction Stop } "
                             "catch { "
                             "if ($_.Exception.HResult -eq -2147024894 -or $_.ToString() -match '0x80070002') { "
                             "$rem = @(Get-AppxPackage %s| Where-Object { $_.PackageFullName -eq '%s' }); "
                             "if ($rem.Count -eq 0) { Write-Output 'Removed (verified after Win10 0x80070002)'; exit 0 } "
                             "} throw }",
                             scope, job.target_id, scope, job.target_id);
                    ok = run_ps_command(s, cmd, true, true, NULL, &code, &cancelled);
                    if (ok && job.deprovision && job.extra_id[0] && is_admin &&
                        bloat_is_safe_identifier(job.extra_id)) {
                        output_printf(s, "Deprovisioning %s for all new users…\n", job.extra_id);
                        snprintf(cmd, sizeof cmd,
                                 "Remove-AppxProvisionedPackage -Online -AllUsers -PackageName '%s' -ErrorAction Stop | Out-Null",
                                 job.extra_id);
                        if (!run_ps_command(s, cmd, true, true, NULL, &code, &cancelled)) {
                            output_printf(s, "\x1b[33mWarning: removed installed package, but deprovisioning failed.\x1b[0m\n");
                        }
                    }
                    if (!ok && !cancelled) {
                        snprintf(err, sizeof err, "Remove-AppxPackage exited with code %lu.", (unsigned long)code);
                    }
                }
            } else if (job.kind == BLOAT_JOB_REMOVE_FEATURE) {
                if (!is_admin) {
                    snprintf(err, sizeof err, "Administrator privileges required to remove Windows capabilities.");
                } else if (!bloat_is_safe_identifier(job.target_id)) {
                    snprintf(err, sizeof err, "Rejected unsafe capability identifier.");
                } else {
                    output_printf(s, "\x1b[36m==> Removing optional feature: %s\x1b[0m\n", job.name);
                    snprintf(cmd, sizeof cmd,
                             "Remove-WindowsCapability -Online -Name '%s' -ErrorAction Stop | Out-Null",
                             job.target_id);
                    ok = run_ps_command(s, cmd, true, true, NULL, &code, &cancelled);
                    if (!ok && !cancelled) {
                        snprintf(err, sizeof err, "Remove-WindowsCapability exited with code %lu.", (unsigned long)code);
                    }
                }
            }

            if (ok) {
                output_printf(s, "\x1b[32mCompleted: %s.\x1b[0m\n\n", job.name);
            } else if (!cancelled) {
                output_printf(s, "\x1b[31mFailed: %s — %s\x1b[0m\n\n", job.name, err);
            }

            bool trigger_scan = false;

            lock_svc(s);
            for (size_t i = 0; i < s->job_count; ++i) {
                if (s->jobs[i].job_id == job.job_id) {
                    s->jobs[i].exit_code = (int)code;
                    if (cancelled) {
                        s->jobs[i].status = BLOAT_JOB_CANCELLED;
                        snprintf(s->jobs[i].error, sizeof s->jobs[i].error, "Cancelled");
                    } else if (ok) {
                        s->jobs[i].status = BLOAT_JOB_SUCCEEDED;
                    } else {
                        s->jobs[i].status = BLOAT_JOB_FAILED;
                        snprintf(s->jobs[i].error, sizeof s->jobs[i].error, "%s",
                                 err[0] ? err : "Operation failed");
                    }
                    event_push_locked(s, &s->jobs[i]);
                    s->queue_generation++;
                    break;
                }
            }
            if (ok && job.kind == BLOAT_JOB_REMOVE_APP) {
                s->apps_requested = true;
                trigger_scan = true;
            } else if (ok && job.kind == BLOAT_JOB_REMOVE_FEATURE) {
                s->features_requested = true;
                trigger_scan = true;
            }
            unlock_svc(s);

            if (trigger_scan) SetEvent(s->ev_scan);
        }
    }
}

/* ---------------- Public API ---------------- */

bloat_service *bloat_service_create(void) {
    bloat_service *s = calloc(1, sizeof *s);
    if (!s) return NULL;

    InitializeCriticalSection(&s->mu);
    s->is_admin = app_is_process_elevated();
    s->next_job_id = 1;
    bloat_app_list_init(&s->apps);
    bloat_feature_list_init(&s->features);
    bloat_startup_list_init(&s->startup);

    s->ev_scan = CreateEventW(NULL, FALSE, FALSE, NULL);
    s->ev_queue = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!s->ev_scan || !s->ev_queue) {
        if (s->ev_scan) CloseHandle(s->ev_scan);
        if (s->ev_queue) CloseHandle(s->ev_queue);
        DeleteCriticalSection(&s->mu);
        free(s);
        return NULL;
    }

    s->th_scan = CreateThread(NULL, 0, scan_worker_thread, s, 0, NULL);
    s->th_queue = CreateThread(NULL, 0, queue_worker_thread, s, 0, NULL);
    if (!s->th_scan || !s->th_queue) {
        bloat_service_destroy(s);
        return NULL;
    }
    return s;
}

void bloat_service_destroy(bloat_service *svc) {
    if (!svc) return;
    lock_svc(svc);
    svc->shutdown = true;
    svc->cancel_current_job = true;
    HANDLE p1 = svc->active_scan_proc;
    HANDLE p2 = svc->active_job_proc;
    unlock_svc(svc);

    if (p1) TerminateProcess(p1, 1);
    if (p2) TerminateProcess(p2, 1);
    if (svc->ev_scan) SetEvent(svc->ev_scan);
    if (svc->ev_queue) SetEvent(svc->ev_queue);
    if (svc->th_scan) {
        WaitForSingleObject(svc->th_scan, 5000);
        CloseHandle(svc->th_scan);
    }
    if (svc->th_queue) {
        WaitForSingleObject(svc->th_queue, 5000);
        CloseHandle(svc->th_queue);
    }
    if (svc->ev_scan) CloseHandle(svc->ev_scan);
    if (svc->ev_queue) CloseHandle(svc->ev_queue);
    bloat_app_list_free(&svc->apps);
    bloat_feature_list_free(&svc->features);
    bloat_startup_list_free(&svc->startup);
    DeleteCriticalSection(&svc->mu);
    free(svc);
}

void bloat_service_request_apps_scan(bloat_service *svc) {
    if (!svc) return;
    lock_svc(svc);
    svc->apps_requested = true;
    unlock_svc(svc);
    SetEvent(svc->ev_scan);
}

void bloat_service_request_features_scan(bloat_service *svc) {
    if (!svc) return;
    lock_svc(svc);
    svc->features_requested = true;
    unlock_svc(svc);
    SetEvent(svc->ev_scan);
}

void bloat_service_refresh_startup(bloat_service *svc) {
    if (!svc) return;
    bloat_startup_list next;
    bloat_startup_list_init(&next);
    enumerate_startup_entries(&next);
    lock_svc(svc);
    bloat_startup_list_free(&svc->startup);
    svc->startup = next;
    svc->startup_loaded = true;
    svc->startup_generation++;
    unlock_svc(svc);
}

bool bloat_service_set_startup_enabled(bloat_service *svc, const bloat_startup *item,
                                       bool enabled, char *err_out, size_t err_cap) {
    if (!svc || !item || !item->name[0]) return false;
    if (item->is_hklm && !svc->is_admin) {
        if (err_out && err_cap > 0) {
            snprintf(err_out, err_cap, "Administrator rights required to change system-wide startup apps.");
        }
        return false;
    }

    HKEY root = item->is_hklm ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER;
    const wchar_t *subkey = item->is_folder
        ? L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\StartupFolder"
        : (item->is_wow64
            ? L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run32"
            : L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run");

    wchar_t *wname = utf8_to_wide_alloc(item->name);
    if (!wname) return false;

    HKEY h = NULL;
    LONG r = RegCreateKeyExW(root, subkey, 0, NULL, 0, KEY_SET_VALUE, NULL, &h, NULL);
    if (r != ERROR_SUCCESS) {
        free(wname);
        if (err_out && err_cap > 0) {
            snprintf(err_out, err_cap, "Could not open StartupApproved registry key (error %ld).", r);
        }
        return false;
    }

    uint8_t blob[12];
    bloat_startup_approved_make(enabled, blob);
    r = RegSetValueExW(h, wname, 0, REG_BINARY, blob, sizeof blob);
    RegCloseKey(h);
    free(wname);

    if (r != ERROR_SUCCESS) {
        if (err_out && err_cap > 0) {
            snprintf(err_out, err_cap, "Could not update startup state (error %ld).", r);
        }
        return false;
    }

    bloat_service_refresh_startup(svc);
    return true;
}

static bool enqueue_job_common(bloat_service *svc, bloat_job_kind kind,
                               bloat_removal_method method,
                               const char *target_id, const char *extra_id,
                               const char *name, bool deprovision,
                               uint64_t *job_id_out) {
    if (!svc) return false;
    lock_svc(svc);
    if (svc->job_count >= BLOAT_MAX_JOBS) {
        unlock_svc(svc);
        return false;
    }
    if (target_id && target_id[0]) {
        for (size_t i = 0; i < svc->job_count; ++i) {
            if ((svc->jobs[i].status == BLOAT_JOB_QUEUED || svc->jobs[i].status == BLOAT_JOB_RUNNING) &&
                svc->jobs[i].kind == kind &&
                bloat_str_eq_ci(svc->jobs[i].target_id, target_id)) {
                unlock_svc(svc);
                return false;
            }
        }
    }
    bloat_job *j = &svc->jobs[svc->job_count++];
    memset(j, 0, sizeof *j);
    j->job_id = svc->next_job_id++;
    j->kind = kind;
    j->status = BLOAT_JOB_QUEUED;
    j->method = method;
    if (target_id) snprintf(j->target_id, sizeof j->target_id, "%s", target_id);
    if (extra_id) snprintf(j->extra_id, sizeof j->extra_id, "%s", extra_id);
    snprintf(j->name, sizeof j->name, "%s", (name && name[0]) ? name : "Task");
    j->deprovision = deprovision;
    svc->queue_generation++;
    if (job_id_out) *job_id_out = j->job_id;
    unlock_svc(svc);

    SetEvent(svc->ev_queue);
    return true;
}

bool bloat_service_enqueue_remove_app(bloat_service *svc, const bloat_app *app,
                                      bool deprovision, uint64_t *job_id_out) {
    if (!svc || !app || app->tier == BLOAT_TIER_PROTECTED || app->non_removable) return false;
    return enqueue_job_common(svc, BLOAT_JOB_REMOVE_APP, app->method, app->full_name,
                              app->is_provisioned ? app->provisioned_name : "",
                              app->display_name[0] ? app->display_name : app->name,
                              deprovision, job_id_out);
}

bool bloat_service_enqueue_remove_feature(bloat_service *svc, const bloat_feature *feat,
                                          uint64_t *job_id_out) {
    if (!svc || !feat || !feat->name[0]) return false;
    return enqueue_job_common(svc, BLOAT_JOB_REMOVE_FEATURE, BLOAT_METHOD_APPX, feat->name, "",
                              feat->display_name[0] ? feat->display_name : feat->name,
                              false, job_id_out);
}

bool bloat_service_enqueue_restore_point(bloat_service *svc, uint64_t *job_id_out) {
    return enqueue_job_common(svc, BLOAT_JOB_CREATE_RESTORE_POINT, BLOAT_METHOD_APPX,
                              "restore-point", "", "Create System Restore Point",
                              false, job_id_out);
}

bool bloat_service_cancel_current(bloat_service *svc) {
    if (!svc) return false;
    lock_svc(svc);
    svc->cancel_current_job = true;
    HANDLE p = svc->active_job_proc;
    unlock_svc(svc);
    if (p) TerminateProcess(p, 1);
    return true;
}

void bloat_service_cancel_all(bloat_service *svc) {
    if (!svc) return;
    lock_svc(svc);
    svc->cancel_current_job = true;
    for (size_t i = 0; i < svc->job_count; ++i) {
        if (svc->jobs[i].status == BLOAT_JOB_QUEUED) {
            svc->jobs[i].status = BLOAT_JOB_CANCELLED;
            snprintf(svc->jobs[i].error, sizeof svc->jobs[i].error, "Cancelled");
        }
    }
    svc->queue_generation++;
    HANDLE p = svc->active_job_proc;
    unlock_svc(svc);
    if (p) TerminateProcess(p, 1);
}

bool bloat_service_remove_job(bloat_service *svc, uint64_t job_id) {
    if (!svc) return false;
    lock_svc(svc);
    for (size_t i = 0; i < svc->job_count; ++i) {
        if (svc->jobs[i].job_id == job_id && svc->jobs[i].status == BLOAT_JOB_QUEUED) {
            memmove(&svc->jobs[i], &svc->jobs[i + 1], (svc->job_count - i - 1) * sizeof(bloat_job));
            svc->job_count--;
            svc->queue_generation++;
            unlock_svc(svc);
            return true;
        }
    }
    unlock_svc(svc);
    return false;
}

bool bloat_service_retry_job(bloat_service *svc, uint64_t job_id) {
    if (!svc) return false;
    lock_svc(svc);
    for (size_t i = 0; i < svc->job_count; ++i) {
        if (svc->jobs[i].job_id == job_id &&
            (svc->jobs[i].status == BLOAT_JOB_FAILED || svc->jobs[i].status == BLOAT_JOB_CANCELLED)) {
            svc->jobs[i].status = BLOAT_JOB_QUEUED;
            svc->jobs[i].error[0] = '\0';
            svc->queue_generation++;
            unlock_svc(svc);
            SetEvent(svc->ev_queue);
            return true;
        }
    }
    unlock_svc(svc);
    return false;
}

void bloat_service_clear_finished(bloat_service *svc) {
    if (!svc) return;
    lock_svc(svc);
    size_t write = 0;
    for (size_t i = 0; i < svc->job_count; ++i) {
        if (svc->jobs[i].status == BLOAT_JOB_QUEUED || svc->jobs[i].status == BLOAT_JOB_RUNNING) {
            if (write != i) svc->jobs[write] = svc->jobs[i];
            write++;
        }
    }
    svc->job_count = write;
    svc->queue_generation++;
    unlock_svc(svc);
}

void bloat_service_get_status(bloat_service *svc, bloat_service_status *out) {
    if (!svc || !out) return;
    memset(out, 0, sizeof *out);
    lock_svc(svc);
    out->is_admin = svc->is_admin;
    out->apps_busy = svc->apps_busy || svc->apps_requested;
    out->apps_loaded = svc->apps_loaded;
    snprintf(out->apps_error, sizeof out->apps_error, "%s", svc->apps_error);
    out->apps_generation = svc->apps_generation;
    out->app_count = svc->apps.count;
    for (size_t i = 0; i < svc->apps.count; ++i) {
        const bloat_app *a = &svc->apps.items[i];
        if (a->tier == BLOAT_TIER_RECOMMENDED) out->recommended_count++;
        if (a->presets & BLOAT_PRESET_DEFAULT) out->default_preset_count++;
        if (a->presets & BLOAT_PRESET_OEM) out->oem_preset_count++;
        if (a->presets & BLOAT_PRESET_XBOX) out->xbox_preset_count++;
        if (a->is_provisioned) out->provisioned_count++;
    }

    out->features_busy = svc->features_busy || svc->features_requested;
    out->features_loaded = svc->features_loaded;
    out->features_needs_admin = svc->features_needs_admin;
    snprintf(out->features_error, sizeof out->features_error, "%s", svc->features_error);
    out->features_generation = svc->features_generation;
    out->feature_count = svc->features.count;

    out->startup_loaded = svc->startup_loaded;
    out->startup_generation = svc->startup_generation;
    out->startup_count = svc->startup.count;
    for (size_t i = 0; i < svc->startup.count; ++i) {
        if (svc->startup.items[i].enabled) out->startup_enabled_count++;
    }

    out->queue_running = svc->queue_running;
    out->queue_generation = svc->queue_generation;
    out->job_count = svc->job_count;
    for (size_t i = 0; i < svc->job_count; ++i) {
        if (svc->jobs[i].status == BLOAT_JOB_QUEUED) out->queued_count++;
        else if (svc->jobs[i].status == BLOAT_JOB_SUCCEEDED) out->succeeded_count++;
        else if (svc->jobs[i].status == BLOAT_JOB_FAILED) out->failed_count++;
    }
    out->has_pending_output = svc->output_len > 0;
    unlock_svc(svc);
}

bool bloat_service_is_busy(bloat_service *svc) {
    if (!svc) return false;
    lock_svc(svc);
    bool busy = svc->apps_busy || svc->apps_requested ||
                svc->features_busy || svc->features_requested ||
                svc->queue_running || svc->output_len > 0 || svc->event_count > 0;
    unlock_svc(svc);
    return busy;
}

bool bloat_service_copy_apps(bloat_service *svc, bloat_app_list *dst) {
    if (!svc || !dst) return false;
    lock_svc(svc);
    bool ok = bloat_app_list_copy(dst, &svc->apps);
    unlock_svc(svc);
    return ok;
}

bool bloat_service_copy_features(bloat_service *svc, bloat_feature_list *dst) {
    if (!svc || !dst) return false;
    lock_svc(svc);
    bool ok = bloat_feature_list_copy(dst, &svc->features);
    unlock_svc(svc);
    return ok;
}

bool bloat_service_copy_startup(bloat_service *svc, bloat_startup_list *dst) {
    if (!svc || !dst) return false;
    lock_svc(svc);
    bool ok = bloat_startup_list_copy(dst, &svc->startup);
    unlock_svc(svc);
    return ok;
}

size_t bloat_service_copy_jobs(bloat_service *svc, bloat_job *out, size_t cap) {
    if (!svc || !out || cap == 0) return 0;
    lock_svc(svc);
    size_t n = svc->job_count < cap ? svc->job_count : cap;
    memcpy(out, svc->jobs, n * sizeof(bloat_job));
    unlock_svc(svc);
    return n;
}

size_t bloat_service_drain_output(bloat_service *svc, char *out, size_t cap) {
    if (!svc || !out || cap == 0) return 0;
    lock_svc(svc);
    size_t n = svc->output_len < cap ? svc->output_len : cap;
    if (n > 0) {
        size_t first = BLOAT_OUTPUT_RING_CAP - svc->output_head;
        if (first > n) first = n;
        memcpy(out, svc->output_buf + svc->output_head, first);
        if (n > first) memcpy(out + first, svc->output_buf, n - first);
        svc->output_head = (svc->output_head + n) % BLOAT_OUTPUT_RING_CAP;
        svc->output_len -= n;
    }
    unlock_svc(svc);
    return n;
}

bool bloat_service_pop_event(bloat_service *svc, bloat_job *out) {
    if (!svc || !out) return false;
    lock_svc(svc);
    if (svc->event_count == 0) {
        unlock_svc(svc);
        return false;
    }
    *out = svc->events[svc->event_head];
    svc->event_head = (svc->event_head + 1) % BLOAT_EVENT_CAP;
    svc->event_count--;
    unlock_svc(svc);
    return true;
}
