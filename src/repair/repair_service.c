#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0600
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif

#include <windows.h>
#include <shellapi.h>
#include "repair_service.h"
#include "app_log.h"
#include "platform.h"
#include "winkit_common.h"
#include "winkit_history.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    RPR_OUTPUT_RING_CAP = 192 * 1024,
    RPR_EVENT_CAP = 32,
};

struct repair_service {
    CRITICAL_SECTION mu;
    bool shutdown;
    bool is_admin;

    HANDLE ev_rp_scan;
    HANDLE th_rp_scan;
    HANDLE ev_jobs;
    HANDLE th_jobs;

    /* Restore point scan state */
    bool rp_scan_requested;
    bool rp_busy;
    bool rp_loaded;
    bool rp_needs_admin;
    char rp_error[160];
    uint64_t rp_generation;
    repair_restore_point_list restore_points;
    repair_protection_info protection;
    HANDLE active_rp_proc;

    /* Repair job queue */
    repair_job jobs[REPAIR_MAX_JOBS];
    size_t job_count;
    uint64_t next_job_id;
    bool queue_running;
    uint64_t queue_generation;
    bool cancel_current;
    HANDLE active_job_proc;
    bool reboot_recommended;

    /* Per-task status summary */
    repair_run_state task_states[REPAIR_TASK_COUNT];
    char task_notes[REPAIR_TASK_COUNT][128];

    /* Events */
    repair_job events[RPR_EVENT_CAP];
    size_t event_head;
    size_t event_count;

    /* Live output ring buffer */
    char output_buf[RPR_OUTPUT_RING_CAP];
    size_t output_head;
    size_t output_len;
};

static void lock_svc(repair_service *s) { EnterCriticalSection(&s->mu); }
static void unlock_svc(repair_service *s) { LeaveCriticalSection(&s->mu); }

static void output_push_locked(repair_service *s, const char *data, size_t len) {
    if (!data || len == 0) return;
    if (len >= RPR_OUTPUT_RING_CAP) {
        data += (len - RPR_OUTPUT_RING_CAP);
        len = RPR_OUTPUT_RING_CAP;
        s->output_head = 0;
        s->output_len = 0;
    }
    if (s->output_len + len > RPR_OUTPUT_RING_CAP) {
        size_t drop = (s->output_len + len) - RPR_OUTPUT_RING_CAP;
        s->output_head = (s->output_head + drop) % RPR_OUTPUT_RING_CAP;
        s->output_len -= drop;
    }
    size_t write_pos = (s->output_head + s->output_len) % RPR_OUTPUT_RING_CAP;
    size_t first = RPR_OUTPUT_RING_CAP - write_pos;
    if (first > len) first = len;
    memcpy(s->output_buf + write_pos, data, first);
    if (len > first) {
        memcpy(s->output_buf, data + first, len - first);
    }
    s->output_len += len;
}

static void output_write(repair_service *s, const char *data, size_t len) {
    if (!s || !data || len == 0) return;
    lock_svc(s);
    output_push_locked(s, data, len);
    unlock_svc(s);
}

static void output_printf(repair_service *s, const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    size_t len = (size_t)n;
    if (len >= sizeof buf) len = sizeof buf - 1;
    output_write(s, buf, len);
}

static void event_push_locked(repair_service *s, const repair_job *ev) {
    if (s->event_count >= RPR_EVENT_CAP) {
        s->event_head = (s->event_head + 1) % RPR_EVENT_CAP;
        s->event_count--;
    }
    size_t idx = (s->event_head + s->event_count) % RPR_EVENT_CAP;
    s->events[idx] = *ev;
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

static bool is_job_cancelled(repair_service *s) {
    lock_svc(s);
    bool c = s->cancel_current || s->shutdown;
    unlock_svc(s);
    return c;
}

/* ---------------- Process execution helpers ---------------- */

static bool run_capture_command(repair_service *s, const char *cmd_utf8,
                                HANDLE *proc_slot, char **out_text, DWORD *exit_code_out) {
    if (out_text) *out_text = NULL;
    if (exit_code_out) *exit_code_out = 1;

    wchar_t *wcmd = utf8_to_wide_alloc(cmd_utf8);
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

    if (proc_slot) {
        lock_svc(s);
        *proc_slot = pi.hProcess;
        unlock_svc(s);
    }

    size_t cap = 8192;
    size_t len = 0;
    char *acc = malloc(cap);
    if (!acc) {
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(rd);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return false;
    }

    uint8_t buf[2048];
    for (;;) {
        DWORD avail = 0;
        if (PeekNamedPipe(rd, NULL, 0, NULL, &avail, NULL) && avail > 0) {
            DWORD got = 0;
            if (ReadFile(rd, buf, sizeof buf, &got, NULL) && got > 0) {
                char dec[4096];
                size_t dlen = repair_decode_process_output(buf, got, dec, sizeof dec);
                if (dlen > 0) {
                    if (len + dlen + 1 > cap) {
                        size_t ncap = cap * 2;
                        while (ncap < len + dlen + 1) ncap *= 2;
                        if (ncap <= 4 * 1024 * 1024) {
                            char *next = realloc(acc, ncap);
                            if (next) {
                                acc = next;
                                cap = ncap;
                            }
                        }
                    }
                    if (len + dlen + 1 <= cap) {
                        memcpy(acc + len, dec, dlen);
                        len += dlen;
                    }
                }
            }
        } else {
            DWORD wait = WaitForSingleObject(pi.hProcess, 50);
            if (wait == WAIT_OBJECT_0) {
                for (;;) {
                    DWORD got = 0;
                    if (!ReadFile(rd, buf, sizeof buf, &got, NULL) || got == 0) break;
                    char dec[4096];
                    size_t dlen = repair_decode_process_output(buf, got, dec, sizeof dec);
                    if (dlen > 0 && len + dlen + 1 <= cap) {
                        memcpy(acc + len, dec, dlen);
                        len += dlen;
                    }
                }
                break;
            }
            lock_svc(s);
            bool stop = s->shutdown;
            unlock_svc(s);
            if (stop) {
                TerminateProcess(pi.hProcess, 1);
                WaitForSingleObject(pi.hProcess, 1500);
                break;
            }
        }
    }

    acc[len] = '\0';
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    if (exit_code_out) *exit_code_out = code;

    if (proc_slot) {
        lock_svc(s);
        *proc_slot = NULL;
        unlock_svc(s);
    }

    CloseHandle(rd);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    if (out_text) *out_text = acc;
    else free(acc);
    return true;
}

static bool run_stream_command_ex(repair_service *s, const char *cmd_utf8,
                                  DWORD timeout_ms, bool *timed_out_out,
                                  DWORD *exit_code_out) {
    if (timed_out_out) *timed_out_out = false;
    if (exit_code_out) *exit_code_out = 1;
    output_printf(s, "\x1b[2m$ %s\x1b[0m\n", cmd_utf8);

    wchar_t *wcmd = utf8_to_wide_alloc(cmd_utf8);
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
        output_printf(s, "\x1b[31mFailed to launch command.\x1b[0m\n");
        return false;
    }

    lock_svc(s);
    s->active_job_proc = pi.hProcess;
    unlock_svc(s);

    ULONGLONG start_ms = GetTickCount64();
    uint8_t buf[2048];
    uint8_t carry = 0;
    bool has_carry = false;
    bool utf16_mode = false;
    bool timed_out = false;

    for (;;) {
        if (timeout_ms > 0 && (GetTickCount64() - start_ms) >= (ULONGLONG)timeout_ms) {
            timed_out = true;
            TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, 1500);
            break;
        }
        DWORD avail = 0;
        if (PeekNamedPipe(rd, NULL, 0, NULL, &avail, NULL) && avail > 0) {
            DWORD offset = has_carry ? 1 : 0;
            if (has_carry) buf[0] = carry;
            has_carry = false;

            DWORD got = 0;
            if (ReadFile(rd, buf + offset, (DWORD)(sizeof buf - offset), &got, NULL) && got > 0) {
                size_t total = (size_t)got + (size_t)offset;
                if (!utf16_mode && total >= 4 &&
                    ((buf[0] == 0xFF && buf[1] == 0xFE) || (buf[1] == 0x00 && buf[3] == 0x00))) {
                    utf16_mode = true;
                }
                if (utf16_mode && (total & 1u) != 0) {
                    carry = buf[total - 1];
                    has_carry = true;
                    total--;
                }
                if (total > 0) {
                    char dec[4096];
                    size_t dlen = repair_decode_process_output(buf, total, dec, sizeof dec);
                    if (dlen > 0) output_write(s, dec, dlen);
                }
            }
        } else {
            DWORD wait = WaitForSingleObject(pi.hProcess, 60);
            if (wait == WAIT_OBJECT_0) {
                for (;;) {
                    DWORD offset = has_carry ? 1 : 0;
                    if (has_carry) buf[0] = carry;
                    has_carry = false;
                    DWORD got = 0;
                    if (!ReadFile(rd, buf + offset, (DWORD)(sizeof buf - offset), &got, NULL) || got == 0) {
                        break;
                    }
                    size_t total = (size_t)got + (size_t)offset;
                    if (utf16_mode && (total & 1u) != 0) {
                        carry = buf[total - 1];
                        has_carry = true;
                        total--;
                    }
                    if (total > 0) {
                        char dec[4096];
                        size_t dlen = repair_decode_process_output(buf, total, dec, sizeof dec);
                        if (dlen > 0) output_write(s, dec, dlen);
                    }
                }
                break;
            }
            if (is_job_cancelled(s)) {
                TerminateProcess(pi.hProcess, 1);
                WaitForSingleObject(pi.hProcess, 2000);
                break;
            }
        }
    }

    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    if (exit_code_out) *exit_code_out = code;
    if (timed_out_out) *timed_out_out = timed_out;

    lock_svc(s);
    s->active_job_proc = NULL;
    unlock_svc(s);

    CloseHandle(rd);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return !timed_out && code == 0;
}

static bool run_stream_command(repair_service *s, const char *cmd_utf8, DWORD *exit_code_out) {
    return run_stream_command_ex(s, cmd_utf8, 0, NULL, exit_code_out);
}

/* ---------------- Windows Update Service & Cache Reset ---------------- */

static bool scm_stop_service(repair_service *s, SC_HANDLE scm, const wchar_t *svc_name,
                             const char *label) {
    SC_HANDLE h = OpenServiceW(scm, svc_name, SERVICE_STOP | SERVICE_QUERY_STATUS);
    if (!h) {
        DWORD err = GetLastError();
        if (err == ERROR_SERVICE_DOES_NOT_EXIST) {
            output_printf(s, "  [skip] %s service not present.\n", label);
            return true;
        }
        output_printf(s, "\x1b[33m  [warn] Could not open %s (error %lu).\x1b[0m\n",
                      label, (unsigned long)err);
        return false;
    }

    SERVICE_STATUS_PROCESS ssp;
    DWORD needed = 0;
    if (QueryServiceStatusEx(h, SC_STATUS_PROCESS_INFO, (LPBYTE)&ssp, sizeof ssp, &needed) &&
        ssp.dwCurrentState == SERVICE_STOPPED) {
        output_printf(s, "  [ok] %s already stopped.\n", label);
        CloseServiceHandle(h);
        return true;
    }

    SERVICE_STATUS st;
    if (!ControlService(h, SERVICE_CONTROL_STOP, &st)) {
        DWORD err = GetLastError();
        if (err == ERROR_SERVICE_NOT_ACTIVE) {
            output_printf(s, "  [ok] %s already stopped.\n", label);
            CloseServiceHandle(h);
            return true;
        }
        output_printf(s, "\x1b[33m  [warn] Stop request for %s returned error %lu.\x1b[0m\n",
                      label, (unsigned long)err);
        CloseServiceHandle(h);
        return false;
    }

    ULONGLONG deadline = GetTickCount64() + 15000ULL;
    bool stopped = false;
    while (GetTickCount64() < deadline) {
        if (is_job_cancelled(s)) break;
        if (!QueryServiceStatusEx(h, SC_STATUS_PROCESS_INFO, (LPBYTE)&ssp, sizeof ssp, &needed)) {
            break;
        }
        if (ssp.dwCurrentState == SERVICE_STOPPED) {
            stopped = true;
            break;
        }
        Sleep(200);
    }

    output_printf(s, stopped ? "  [ok] Stopped %s.\n" : "\x1b[33m  [warn] Timed out stopping %s.\x1b[0m\n",
                  label);
    CloseServiceHandle(h);
    return stopped;
}

static bool scm_start_service(repair_service *s, SC_HANDLE scm, const wchar_t *svc_name,
                              const char *label) {
    SC_HANDLE h = OpenServiceW(scm, svc_name, SERVICE_START | SERVICE_QUERY_STATUS);
    if (!h) {
        DWORD err = GetLastError();
        if (err == ERROR_SERVICE_DOES_NOT_EXIST) return true;
        output_printf(s, "\x1b[33m  [warn] Could not open %s to restart (error %lu).\x1b[0m\n",
                      label, (unsigned long)err);
        return false;
    }

    if (!StartServiceW(h, 0, NULL)) {
        DWORD err = GetLastError();
        if (err == ERROR_SERVICE_ALREADY_RUNNING) {
            output_printf(s, "  [ok] %s is running.\n", label);
            CloseServiceHandle(h);
            return true;
        }
        if (err == ERROR_SERVICE_DISABLED) {
            output_printf(s, "  [info] %s is disabled (left disabled).\n", label);
            CloseServiceHandle(h);
            return true;
        }
        output_printf(s, "\x1b[33m  [warn] Could not start %s (error %lu).\x1b[0m\n",
                      label, (unsigned long)err);
        CloseServiceHandle(h);
        return false;
    }

    output_printf(s, "  [ok] Started %s.\n", label);
    CloseServiceHandle(h);
    return true;
}

static bool rename_cache_folder(repair_service *s, const wchar_t *src_w, const char *display) {
    DWORD attrs = GetFileAttributesW(src_w);
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        output_printf(s, "  [skip] %s does not exist.\n", display);
        return true;
    }

    wchar_t bak_w[MAX_PATH + 64];
    swprintf(bak_w, sizeof bak_w / sizeof bak_w[0], L"%ls.winkit_bak_%llu",
             src_w, (unsigned long long)GetTickCount64());

    if (MoveFileW(src_w, bak_w)) {
        output_printf(s, "\x1b[32m  [ok] Reset %s (previous folder backed up as .winkit_bak).\x1b[0m\n",
                      display);
        return true;
    }
    DWORD err = GetLastError();
    output_printf(s, "\x1b[33m  [warn] Could not rename %s (error %lu; folder may be locked by Windows).\x1b[0m\n",
                  display, (unsigned long)err);
    return false;
}

static bool execute_wu_reset(repair_service *s, char *err_out, size_t err_cap) {
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (!scm) {
        snprintf(err_out, err_cap, "Could not open Service Control Manager (Administrator required).");
        output_printf(s, "\x1b[31m%s\x1b[0m\n", err_out);
        return false;
    }

    output_printf(s, "Step 1/3: Stopping Windows Update services…\n");
    scm_stop_service(s, scm, L"wuauserv", "Windows Update (wuauserv)");
    scm_stop_service(s, scm, L"bits", "BITS (bits)");
    scm_stop_service(s, scm, L"cryptsvc", "Cryptographic Services (cryptsvc)");
    scm_stop_service(s, scm, L"msiserver", "Windows Installer (msiserver)");

    bool renamed_any = false;
    if (!is_job_cancelled(s)) {
        output_printf(s, "Step 2/3: Resetting SoftwareDistribution and catroot2 caches…\n");
        wchar_t win_dir[MAX_PATH] = { 0 };
        if (GetWindowsDirectoryW(win_dir, MAX_PATH) > 0) {
            wchar_t sd_path[MAX_PATH + 64];
            wchar_t cat_path[MAX_PATH + 64];
            swprintf(sd_path, sizeof sd_path / sizeof sd_path[0],
                     L"%ls\\SoftwareDistribution", win_dir);
            swprintf(cat_path, sizeof cat_path / sizeof cat_path[0],
                     L"%ls\\System32\\catroot2", win_dir);

            bool ok1 = rename_cache_folder(s, sd_path, "Windows\\SoftwareDistribution");
            bool ok2 = rename_cache_folder(s, cat_path, "Windows\\System32\\catroot2");
            renamed_any = ok1 || ok2;
        }
    }

    output_printf(s, "Step 3/3: Restarting Windows Update services…\n");
    scm_start_service(s, scm, L"cryptsvc", "Cryptographic Services (cryptsvc)");
    scm_start_service(s, scm, L"bits", "BITS (bits)");
    scm_start_service(s, scm, L"wuauserv", "Windows Update (wuauserv)");
    scm_start_service(s, scm, L"msiserver", "Windows Installer (msiserver)");

    CloseServiceHandle(scm);

    if (is_job_cancelled(s)) {
        snprintf(err_out, err_cap, "Windows Update reset cancelled (services restored).");
        return false;
    }
    if (!renamed_any) {
        snprintf(err_out, err_cap, "Caches were locked; restart Windows and retry Windows Update reset.");
        return false;
    }
    return true;
}

/* ---------------- Everyday System & Shell Repair Tasks ---------------- */

static bool delete_single_file_w(const wchar_t *path_w) {
    DWORD attrs = GetFileAttributesW(path_w);
    if (attrs == INVALID_FILE_ATTRIBUTES) return false;
    if (attrs & FILE_ATTRIBUTE_DIRECTORY) return false;
    if (attrs & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) {
        SetFileAttributesW(path_w, FILE_ATTRIBUTE_NORMAL);
    }
    return DeleteFileW(path_w) != 0;
}

static void delete_files_matching_w(repair_service *s, const wchar_t *dir_w,
                                    const wchar_t *pattern_w,
                                    size_t *deleted_out, size_t *locked_out) {
    wchar_t query[MAX_PATH + 128];
    swprintf(query, sizeof query / sizeof query[0], L"%ls\\%ls", dir_w, pattern_w);

    WIN32_FIND_DATAW fd;
    HANDLE hfind = FindFirstFileW(query, &fd);
    if (hfind == INVALID_HANDLE_VALUE) return;

    do {
        if (is_job_cancelled(s)) break;
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;

        wchar_t full[MAX_PATH + 128];
        swprintf(full, sizeof full / sizeof full[0], L"%ls\\%ls", dir_w, fd.cFileName);
        if (delete_single_file_w(full)) {
            if (deleted_out) (*deleted_out)++;
        } else {
            if (locked_out) (*locked_out)++;
        }
    } while (FindNextFileW(hfind, &fd));

    FindClose(hfind);
}

static void clear_dir_contents_recursive_w(repair_service *s, const wchar_t *dir_w,
                                           int max_depth,
                                           size_t *deleted_out, size_t *locked_out) {
    if (max_depth < 0 || is_job_cancelled(s)) return;
    DWORD root_attrs = GetFileAttributesW(dir_w);
    if (root_attrs == INVALID_FILE_ATTRIBUTES ||
        !(root_attrs & FILE_ATTRIBUTE_DIRECTORY) ||
        (root_attrs & FILE_ATTRIBUTE_REPARSE_POINT)) {
        return;
    }

    wchar_t query[MAX_PATH * 2];
    int qn = swprintf(query, sizeof query / sizeof query[0], L"%ls\\*", dir_w);
    if (qn <= 0 || (size_t)qn >= (sizeof query / sizeof query[0])) return;

    WIN32_FIND_DATAW fd;
    HANDLE hfind = FindFirstFileW(query, &fd);
    if (hfind == INVALID_HANDLE_VALUE) return;

    do {
        if (is_job_cancelled(s)) break;
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;

        wchar_t child[MAX_PATH * 2];
        int cn = swprintf(child, sizeof child / sizeof child[0], L"%ls\\%ls", dir_w, fd.cFileName);
        if (cn <= 0 || (size_t)cn >= (sizeof child / sizeof child[0])) continue;

        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            clear_dir_contents_recursive_w(s, child, max_depth - 1, deleted_out, locked_out);
            RemoveDirectoryW(child);
        } else {
            if (delete_single_file_w(child)) {
                if (deleted_out) (*deleted_out)++;
            } else {
                if (locked_out) (*locked_out)++;
            }
        }
    } while (FindNextFileW(hfind, &fd));

    FindClose(hfind);
}

static bool launch_explorer_shell(void) {
    wchar_t win_dir[MAX_PATH] = { 0 };
    wchar_t exe_path[MAX_PATH + 32] = L"explorer.exe";
    if (GetWindowsDirectoryW(win_dir, MAX_PATH) > 0) {
        swprintf(exe_path, sizeof exe_path / sizeof exe_path[0], L"%ls\\explorer.exe", win_dir);
    }

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    memset(&pi, 0, sizeof pi);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_SHOWNORMAL;

    if (CreateProcessW(exe_path, NULL, NULL, NULL, FALSE,
                       CREATE_NEW_PROCESS_GROUP, NULL, NULL, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return true;
    }
    HINSTANCE r = ShellExecuteW(NULL, L"open", exe_path, NULL, NULL, SW_SHOWNORMAL);
    return (INT_PTR)r > 32;
}

static bool execute_icon_thumb_cache(repair_service *s, char *err_out, size_t err_cap) {
    wchar_t local_app[MAX_PATH] = { 0 };
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", local_app, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
        snprintf(err_out, err_cap, "Could not resolve %%LOCALAPPDATA%% folder.");
        output_printf(s, "\x1b[31m%s\x1b[0m\n", err_out);
        return false;
    }

    output_printf(s, "Step 1/3: Stopping Windows Explorer (explorer.exe)…\n");
    DWORD tk_code = 0;
    (void)run_stream_command_ex(s, "taskkill.exe /F /IM explorer.exe", 8000, NULL, &tk_code);
    for (int i = 0; i < 6 && !is_job_cancelled(s); ++i) {
        Sleep(100);
    }

    size_t deleted = 0;
    size_t locked = 0;
    if (!is_job_cancelled(s)) {
        output_printf(s, "Step 2/3: Removing icon and thumbnail cache database files…\n");

        wchar_t legacy_db[MAX_PATH + 64];
        swprintf(legacy_db, sizeof legacy_db / sizeof legacy_db[0],
                 L"%ls\\IconCache.db", local_app);
        if (GetFileAttributesW(legacy_db) != INVALID_FILE_ATTRIBUTES) {
            if (delete_single_file_w(legacy_db)) deleted++;
            else locked++;
        }

        wchar_t exp_dir[MAX_PATH + 64];
        swprintf(exp_dir, sizeof exp_dir / sizeof exp_dir[0],
                 L"%ls\\Microsoft\\Windows\\Explorer", local_app);
        delete_files_matching_w(s, exp_dir, L"iconcache_*.db", &deleted, &locked);
        delete_files_matching_w(s, exp_dir, L"thumbcache_*.db", &deleted, &locked);

        output_printf(s, "  [ok] Deleted %zu cache file(s)%s",
                      deleted, locked > 0 ? "" : ".\n");
        if (locked > 0) {
            output_printf(s, " (%zu file(s) still locked by another process).\n", locked);
        }
    }

    /* Always restart Explorer so the desktop and taskbar come back cleanly. */
    output_printf(s, "Step 3/3: Restarting Windows Explorer…\n");
    bool restarted = launch_explorer_shell();
    if (restarted) {
        output_printf(s, "\x1b[32m  [ok] Started explorer.exe.\x1b[0m\n");
    } else {
        output_printf(s, "\x1b[31m  [err] Could not restart explorer.exe automatically.\x1b[0m\n");
    }

    if (is_job_cancelled(s)) {
        snprintf(err_out, err_cap, "Icon & thumbnail cache rebuild cancelled (Explorer restarted).");
        return false;
    }
    if (!restarted) {
        snprintf(err_out, err_cap, "Could not restart explorer.exe.");
        return false;
    }
    return true;
}

static bool execute_print_spooler_reset(repair_service *s, char *err_out, size_t err_cap) {
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (!scm) {
        snprintf(err_out, err_cap, "Could not open Service Control Manager (Administrator required).");
        output_printf(s, "\x1b[31m%s\x1b[0m\n", err_out);
        return false;
    }

    output_printf(s, "Step 1/3: Stopping Print Spooler service…\n");
    bool stopped = scm_stop_service(s, scm, L"Spooler", "Print Spooler (Spooler)");

    size_t deleted = 0;
    size_t locked = 0;
    if (!is_job_cancelled(s)) {
        output_printf(s, "Step 2/3: Clearing stuck print job files in System32\\spool\\PRINTERS…\n");
        wchar_t sys_dir[MAX_PATH] = { 0 };
        if (GetSystemDirectoryW(sys_dir, MAX_PATH) > 0) {
            wchar_t printers_dir[MAX_PATH + 64];
            swprintf(printers_dir, sizeof printers_dir / sizeof printers_dir[0],
                     L"%ls\\spool\\PRINTERS", sys_dir);
            DWORD attrs = GetFileAttributesW(printers_dir);
            if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY)) {
                delete_files_matching_w(s, printers_dir, L"*", &deleted, &locked);
                output_printf(s, "  [ok] Removed %zu spool file(s)%s",
                              deleted, locked > 0 ? "" : ".\n");
                if (locked > 0) {
                    output_printf(s, " (%zu file(s) could not be removed).\n", locked);
                }
            } else {
                output_printf(s, "  [skip] Spool PRINTERS directory not found.\n");
            }
        }
    }

    output_printf(s, "Step 3/3: Restarting Print Spooler service…\n");
    bool started = scm_start_service(s, scm, L"Spooler", "Print Spooler (Spooler)");
    CloseServiceHandle(scm);

    if (is_job_cancelled(s)) {
        snprintf(err_out, err_cap, "Print Spooler reset cancelled (service restored).");
        return false;
    }
    if (!stopped && locked > 0) {
        snprintf(err_out, err_cap, "Print Spooler could not be stopped and some queue files remain locked.");
        return false;
    }
    if (!started) {
        snprintf(err_out, err_cap, "Cleared spooler queue, but Print Spooler service failed to restart.");
        return false;
    }
    return true;
}

static bool scm_wait_service_running(repair_service *s, SC_HANDLE scm, const wchar_t *svc_name,
                                     DWORD timeout_ms) {
    SC_HANDLE h = OpenServiceW(scm, svc_name, SERVICE_QUERY_STATUS);
    if (!h) return false;
    ULONGLONG deadline = GetTickCount64() + (ULONGLONG)timeout_ms;
    bool running = false;
    while (GetTickCount64() < deadline) {
        if (is_job_cancelled(s)) break;
        SERVICE_STATUS_PROCESS ssp;
        DWORD needed = 0;
        if (!QueryServiceStatusEx(h, SC_STATUS_PROCESS_INFO, (LPBYTE)&ssp, sizeof ssp, &needed)) {
            break;
        }
        if (ssp.dwCurrentState == SERVICE_RUNNING) {
            running = true;
            break;
        }
        if (ssp.dwCurrentState != SERVICE_START_PENDING) break;
        Sleep(150);
    }
    CloseServiceHandle(h);
    return running;
}

static bool execute_store_cache_reset(repair_service *s, char *err_out, size_t err_cap) {
    bool any_action_ok = false;

    output_printf(s, "Step 1/3: Clearing Microsoft Store LocalCache folder…\n");
    wchar_t local_app[MAX_PATH] = { 0 };
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", local_app, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        wchar_t store_cache[MAX_PATH + 96];
        swprintf(store_cache, sizeof store_cache / sizeof store_cache[0],
                 L"%ls\\Packages\\Microsoft.WindowsStore_8wekyb3d8bbwe\\LocalCache", local_app);
        DWORD attrs = GetFileAttributesW(store_cache);
        if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY)) {
            size_t deleted = 0, locked = 0;
            clear_dir_contents_recursive_w(s, store_cache, 6, &deleted, &locked);
            output_printf(s, "  [ok] Cleared %zu Microsoft Store cache file(s)%s",
                          deleted, locked > 0 ? "" : ".\n");
            if (locked > 0) {
                output_printf(s, " (%zu in use).\n", locked);
            }
            any_action_ok = true;
        } else {
            output_printf(s, "  [skip] Microsoft Store LocalCache folder not present.\n");
        }
    }

    if (!is_job_cancelled(s)) {
        output_printf(s, "Step 2/3: Running wsreset.exe (bounded 15s wait)…\n");
        wchar_t wsreset_path[MAX_PATH] = { 0 };
        if (SearchPathW(NULL, L"wsreset.exe", NULL, MAX_PATH, wsreset_path, NULL) > 0) {
            bool timed_out = false;
            DWORD ws_code = 0;
            bool ws_ok = run_stream_command_ex(s, "wsreset.exe", 15000, &timed_out, &ws_code);
            if (timed_out) {
                output_printf(s, "  [ok] wsreset.exe cache flush wait limit reached; continuing.\n");
                any_action_ok = true;
            } else if (ws_ok) {
                output_printf(s, "  [ok] wsreset.exe completed.\n");
                any_action_ok = true;
            } else if (!is_job_cancelled(s)) {
                output_printf(s, "\x1b[33m  [warn] wsreset.exe exited with code %lu.\x1b[0m\n",
                              (unsigned long)ws_code);
            }
        } else {
            output_printf(s, "  [skip] wsreset.exe not installed on this Windows edition.\n");
        }
    }

    if (!is_job_cancelled(s)) {
        output_printf(s, "Step 3/3: Refreshing WinGet package sources…\n");
        wchar_t winget_path[MAX_PATH] = { 0 };
        bool has_winget = SearchPathW(NULL, L"winget.exe", NULL, MAX_PATH, winget_path, NULL) > 0;
        if (!has_winget && n > 0 && n < MAX_PATH) {
            swprintf(winget_path, sizeof winget_path / sizeof winget_path[0],
                     L"%ls\\Microsoft\\WindowsApps\\winget.exe", local_app);
            has_winget = GetFileAttributesW(winget_path) != INVALID_FILE_ATTRIBUTES;
        }
        if (has_winget) {
            bool timed_out = false;
            DWORD wg_code = 0;
            bool wg_ok = run_stream_command_ex(s, "winget.exe source update", 45000,
                                               &timed_out, &wg_code);
            if (wg_ok) {
                any_action_ok = true;
            } else if (timed_out) {
                output_printf(s, "\x1b[33m  [warn] winget source update timed out.\x1b[0m\n");
            } else if (!is_job_cancelled(s)) {
                output_printf(s, "\x1b[33m  [warn] winget source update exited with code %lu.\x1b[0m\n",
                              (unsigned long)wg_code);
            }
        } else {
            output_printf(s, "  [skip] winget.exe not detected.\n");
        }
    }

    if (is_job_cancelled(s)) {
        snprintf(err_out, err_cap, "Microsoft Store & WinGet cache reset cancelled.");
        return false;
    }
    if (!any_action_ok) {
        snprintf(err_out, err_cap, "Neither Microsoft Store cache nor WinGet could be refreshed.");
        return false;
    }
    return true;
}

static bool execute_time_sync(repair_service *s, char *err_out, size_t err_cap) {
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (!scm) {
        snprintf(err_out, err_cap, "Could not open Service Control Manager (Administrator required).");
        output_printf(s, "\x1b[31m%s\x1b[0m\n", err_out);
        return false;
    }

    output_printf(s, "Step 1/2: Ensuring Windows Time service (w32time) is running…\n");
    bool started = scm_start_service(s, scm, L"w32time", "Windows Time (w32time)");
    if (started && !is_job_cancelled(s)) {
        (void)scm_wait_service_running(s, scm, L"w32time", 6000);
    }
    CloseServiceHandle(scm);

    if (is_job_cancelled(s)) {
        snprintf(err_out, err_cap, "Windows Time sync cancelled.");
        return false;
    }

    output_printf(s, "Step 2/2: Forcing NTP clock resynchronization…\n");
    DWORD code = 1;
    bool ok = run_stream_command_ex(s, "w32tm.exe /resync /force", 30000, NULL, &code);
    if (!ok && !is_job_cancelled(s)) {
        snprintf(err_out, err_cap,
                 "w32tm /resync /force exited with code %lu (check internet access or w32time config).",
                 (unsigned long)code);
    }
    return ok;
}

static bool execute_chkdsk_check(repair_service *s, char *err_out, size_t err_cap) {
    wchar_t wwin[MAX_PATH] = { 0 };
    char drive[4] = "C:";
    if (GetWindowsDirectoryW(wwin, MAX_PATH) >= 2 && wwin[1] == L':') {
        drive[0] = (char)wwin[0];
        drive[1] = ':';
        drive[2] = '\0';
    }

    char cmd[128];
    DWORD code = 1;

    output_printf(s, "Step 1/2: Querying NTFS dirty bit on %s…\n", drive);
    snprintf(cmd, sizeof cmd, "fsutil.exe dirty query %s", drive);
    bool dirty_ok = run_stream_command(s, cmd, &code);
    if (is_job_cancelled(s)) {
        snprintf(err_out, err_cap, "System drive integrity check cancelled.");
        return false;
    }

    output_printf(s, "\nStep 2/2: Running read-only CHKDSK verification on %s (no /f reboot forced)…\n", drive);
    snprintf(cmd, sizeof cmd, "chkdsk.exe %s", drive);
    bool chkdsk_ok = run_stream_command(s, cmd, &code);
    if (is_job_cancelled(s)) {
        snprintf(err_out, err_cap, "System drive integrity check cancelled.");
        return false;
    }
    if (!chkdsk_ok) {
        snprintf(err_out, err_cap,
                 "chkdsk %s reported filesystem issues or exited with code %lu (see log).",
                 drive, (unsigned long)code);
        return false;
    }
    if (!dirty_ok) {
        output_printf(s, "\x1b[33m  [warn] fsutil dirty query returned non-zero, but chkdsk completed cleanly.\x1b[0m\n");
    }
    return true;
}

/* ---------------- Restore point scan & SRRemoveRestorePoint ---------------- */

static void execute_rp_scan(repair_service *s) {
    lock_svc(s);
    bool is_admin = s->is_admin;
    unlock_svc(s);

    wchar_t wwin[MAX_PATH] = { 0 };
    char drive[8] = "C:";
    if (GetWindowsDirectoryW(wwin, MAX_PATH) >= 2 && wwin[1] == L':') {
        drive[0] = (char)wwin[0];
        drive[1] = ':';
        drive[2] = '\0';
    }

    if (!is_admin) {
        lock_svc(s);
        s->rp_needs_admin = true;
        s->rp_loaded = true;
        s->rp_error[0] = '\0';
        s->restore_points.count = 0;
        memset(&s->protection, 0, sizeof s->protection);
        snprintf(s->protection.drive_label, sizeof s->protection.drive_label, "%s", drive);
        s->rp_generation++;
        unlock_svc(s);
        return;
    }

    const char *ps_cmd =
        "powershell.exe -NoProfile -NonInteractive -Command "
        "\"$ErrorActionPreference='SilentlyContinue'; "
        "$rps = @(Get-CimInstance -Namespace root/default -ClassName SystemRestore | "
        "Select-Object SequenceNumber, Description, CreationTime, RestorePointType, EventType); "
        "if ($rps.Count -eq 0) { '[]' } else { $rps | ConvertTo-Json -Compress }\"";

    char *json_out = NULL;
    DWORD ps_code = 1;
    bool launched = run_capture_command(s, ps_cmd, &s->active_rp_proc, &json_out, &ps_code);

    repair_restore_point_list parsed;
    repair_rp_list_init(&parsed);
    bool parse_ok = false;
    char err_msg[160] = { 0 };

    if (!launched) {
        snprintf(err_msg, sizeof err_msg, "Could not start PowerShell to query System Restore points.");
    } else if (json_out) {
        parse_ok = repair_parse_restore_points_json(json_out, &parsed);
        if (!parse_ok) {
            snprintf(err_msg, sizeof err_msg,
                     "Could not parse System Restore points (System Protection may be disabled).");
        }
    }
    free(json_out);

    /* Query VSS shadow storage quota for system drive */
    repair_protection_info prot;
    memset(&prot, 0, sizeof prot);
    snprintf(prot.drive_label, sizeof prot.drive_label, "%s", drive);
    char vss_cmd[128];
    snprintf(vss_cmd, sizeof vss_cmd, "vssadmin.exe list shadowstorage /for=%s", drive);
    char *vss_out = NULL;
    DWORD vss_code = 1;
    if (run_capture_command(s, vss_cmd, &s->active_rp_proc, &vss_out, &vss_code) && vss_out) {
        repair_parse_shadow_storage(vss_out, &prot);
    }
    free(vss_out);
    prot.queried = true;

    lock_svc(s);
    s->rp_needs_admin = false;
    s->rp_loaded = true;
    if (parse_ok) {
        repair_rp_list_copy(&s->restore_points, &parsed);
        s->rp_error[0] = '\0';
    } else {
        snprintf(s->rp_error, sizeof s->rp_error, "%s", err_msg);
    }
    s->protection = prot;
    s->rp_generation++;
    unlock_svc(s);

    repair_rp_list_free(&parsed);
}

static void rp_stream_cb(const char *text, size_t len, void *user) {
    repair_service *s = user;
    output_write(s, text, len);
}

static bool rp_cancel_cb(void *user) {
    repair_service *s = user;
    return is_job_cancelled(s);
}

static bool execute_delete_rp(repair_service *s, uint32_t seq_num, char *err_out, size_t err_cap) {
    typedef DWORD (WINAPI *sr_remove_rp_fn)(DWORD dwRPNum);

    HMODULE mod = LoadLibraryW(L"srclient.dll");
    if (!mod) {
        snprintf(err_out, err_cap, "srclient.dll is unavailable on this Windows installation.");
        output_printf(s, "\x1b[31m%s\x1b[0m\n", err_out);
        return false;
    }

    sr_remove_rp_fn remove_fn = (sr_remove_rp_fn)(void *)GetProcAddress(mod, "SRRemoveRestorePoint");
    if (!remove_fn) {
        FreeLibrary(mod);
        snprintf(err_out, err_cap, "SRRemoveRestorePoint API not found in srclient.dll.");
        output_printf(s, "\x1b[31m%s\x1b[0m\n", err_out);
        return false;
    }

    output_printf(s, "Calling SRRemoveRestorePoint(%u)…\n", (unsigned)seq_num);
    DWORD rc = remove_fn((DWORD)seq_num);
    FreeLibrary(mod);

    if (rc == ERROR_SUCCESS) {
        output_printf(s, "\x1b[32mDeleted restore point #%u.\x1b[0m\n", (unsigned)seq_num);
        return true;
    }
    if (rc == ERROR_INVALID_DATA) {
        snprintf(err_out, err_cap, "Restore point #%u no longer exists.", (unsigned)seq_num);
    } else if (rc == ERROR_ACCESS_DENIED) {
        snprintf(err_out, err_cap, "Administrator privileges required to delete restore points.");
    } else {
        snprintf(err_out, err_cap, "SRRemoveRestorePoint failed (Win32 error %lu).", (unsigned long)rc);
    }
    output_printf(s, "\x1b[31m%s\x1b[0m\n", err_out);
    return false;
}

/* ---------------- Repair task dispatcher ---------------- */

static void execute_single_job(repair_service *s, repair_job *job) {
    lock_svc(s);
    bool is_admin = s->is_admin;
    unlock_svc(s);

    bool ok = false;
    DWORD exit_code = 0;
    char err_msg[200] = { 0 };

    output_printf(s, "\x1b[36m==> %s\x1b[0m\n", job->name);

    if (job->kind == REPAIR_JOB_CREATE_RP) {
        bool cancelled = false;
        int rp_code = 0;
        ok = winkit_create_restore_point(job->description, rp_stream_cb, rp_cancel_cb, s,
                                         &cancelled, &rp_code, err_msg, sizeof err_msg);
        exit_code = (DWORD)rp_code;
        if (ok) {
            output_printf(s, "\x1b[32m[OK] Restore point \"%s\" created.\x1b[0m\n\n", job->description);
            repair_service_request_rp_scan(s);
        } else {
            output_printf(s, "\x1b[31m[ERR] %s\x1b[0m\n\n", err_msg);
        }
    } else if (job->kind == REPAIR_JOB_DELETE_RP) {
        if (!is_admin) {
            snprintf(err_msg, sizeof err_msg, "Administrator privileges required.");
            output_printf(s, "\x1b[31m%s\x1b[0m\n\n", err_msg);
        } else {
            ok = execute_delete_rp(s, job->rp_sequence, err_msg, sizeof err_msg);
            output_printf(s, "\n");
            if (ok) repair_service_request_rp_scan(s);
        }
    } else {
        const repair_task_def *def = repair_task_get((size_t)job->task_id);
        if (!def) {
            snprintf(err_msg, sizeof err_msg, "Unknown repair task.");
        } else if (def->needs_admin && !is_admin) {
            snprintf(err_msg, sizeof err_msg, "Administrator privileges required.");
            output_printf(s, "\x1b[33m[SKIP] %s requires Administrator privileges.\x1b[0m\n\n", def->name);
        } else {
            switch (job->task_id) {
            case REPAIR_TASK_DISM_CHECK:
                ok = run_stream_command(s, "dism.exe /Online /Cleanup-Image /CheckHealth", &exit_code);
                if (!ok) snprintf(err_msg, sizeof err_msg, "DISM CheckHealth exited with code %lu.", (unsigned long)exit_code);
                break;
            case REPAIR_TASK_DISM_SCAN:
                ok = run_stream_command(s, "dism.exe /Online /Cleanup-Image /ScanHealth", &exit_code);
                if (!ok) snprintf(err_msg, sizeof err_msg, "DISM ScanHealth exited with code %lu.", (unsigned long)exit_code);
                break;
            case REPAIR_TASK_DISM_RESTORE:
                ok = run_stream_command(s, "dism.exe /Online /Cleanup-Image /RestoreHealth", &exit_code);
                if (!ok) snprintf(err_msg, sizeof err_msg, "DISM RestoreHealth exited with code %lu.", (unsigned long)exit_code);
                break;
            case REPAIR_TASK_SFC_SCANNOW:
                ok = run_stream_command(s, "sfc.exe /scannow", &exit_code);
                if (!ok) snprintf(err_msg, sizeof err_msg, "sfc /scannow exited with code %lu.", (unsigned long)exit_code);
                break;
            case REPAIR_TASK_FULL_INTEGRITY:
                output_printf(s, "Phase 1/2: DISM /RestoreHealth…\n");
                ok = run_stream_command(s, "dism.exe /Online /Cleanup-Image /RestoreHealth", &exit_code);
                if (ok && !is_job_cancelled(s)) {
                    output_printf(s, "\nPhase 2/2: sfc /scannow…\n");
                    ok = run_stream_command(s, "sfc.exe /scannow", &exit_code);
                    if (!ok) snprintf(err_msg, sizeof err_msg, "sfc /scannow exited with code %lu.", (unsigned long)exit_code);
                } else if (!ok) {
                    snprintf(err_msg, sizeof err_msg, "DISM /RestoreHealth exited with code %lu.", (unsigned long)exit_code);
                }
                break;
            case REPAIR_TASK_WU_RESET:
                ok = execute_wu_reset(s, err_msg, sizeof err_msg);
                break;
            case REPAIR_TASK_NET_FLUSH_DNS:
                ok = run_stream_command(s, "ipconfig.exe /flushdns", &exit_code);
                if (!ok) snprintf(err_msg, sizeof err_msg, "ipconfig /flushdns exited with code %lu.", (unsigned long)exit_code);
                break;
            case REPAIR_TASK_NET_RENEW_IP:
                ok = run_stream_command(s, "ipconfig.exe /release", &exit_code);
                if (!is_job_cancelled(s)) {
                    ok = run_stream_command(s, "ipconfig.exe /renew", &exit_code) && ok;
                }
                if (!ok) snprintf(err_msg, sizeof err_msg, "IP release/renew exited with code %lu.", (unsigned long)exit_code);
                break;
            case REPAIR_TASK_NET_STACK_RESET: {
                bool o1 = run_stream_command(s, "ipconfig.exe /flushdns", &exit_code);
                bool o2 = !is_job_cancelled(s) && run_stream_command(s, "netsh.exe winsock reset", &exit_code);
                bool o3 = !is_job_cancelled(s) && run_stream_command(s, "netsh.exe int ip reset", &exit_code);
                ok = o1 && o2 && o3;
                if (!ok) snprintf(err_msg, sizeof err_msg, "One or more network reset commands returned errors.");
                break;
            }
            case REPAIR_TASK_ICON_THUMB_CACHE:
                ok = execute_icon_thumb_cache(s, err_msg, sizeof err_msg);
                break;
            case REPAIR_TASK_PRINT_SPOOLER:
                ok = execute_print_spooler_reset(s, err_msg, sizeof err_msg);
                break;
            case REPAIR_TASK_STORE_CACHE:
                ok = execute_store_cache_reset(s, err_msg, sizeof err_msg);
                break;
            case REPAIR_TASK_TIME_SYNC:
                ok = execute_time_sync(s, err_msg, sizeof err_msg);
                break;
            case REPAIR_TASK_CHKDSK_CHECK:
                ok = execute_chkdsk_check(s, err_msg, sizeof err_msg);
                break;
            default:
                snprintf(err_msg, sizeof err_msg, "Unsupported repair task.");
                break;
            }

            if (is_job_cancelled(s)) {
                output_printf(s, "\x1b[33m[CANCELLED] %s stopped by user.\x1b[0m\n\n", def->name);
            } else if (ok) {
                output_printf(s, "\x1b[32m[OK] %s completed successfully.\x1b[0m\n\n", def->name);
            } else {
                output_printf(s, "\x1b[31m[ERR] %s failed: %s\x1b[0m\n\n", def->name, err_msg);
            }
        }
    }

    bool cancelled = is_job_cancelled(s);
    job->exit_code = (int)exit_code;
    if (cancelled) {
        job->status = REPAIR_JOB_CANCELLED;
        snprintf(job->error, sizeof job->error, "Cancelled by user.");
    } else if (ok) {
        job->status = REPAIR_JOB_SUCCEEDED;
        job->error[0] = '\0';
    } else {
        job->status = REPAIR_JOB_FAILED;
        snprintf(job->error, sizeof job->error, "%s", err_msg[0] ? err_msg : "Operation failed.");
    }

    app_log_info("Repair: %s -> %s", job->name,
                 job->status == REPAIR_JOB_SUCCEEDED ? "OK"
                 : (job->status == REPAIR_JOB_CANCELLED ? "Cancelled" : job->error));

    if (!cancelled) {
        const char *detail = ok ? job->description : (job->error[0] ? job->error : job->description);
        const char *undo_hint = "";
        if (job->kind == REPAIR_JOB_CREATE_RP) {
            undo_hint = ok ? "Delete from Repair -> Restore Points if no longer needed" : "";
        } else if (job->kind == REPAIR_JOB_TASK && ok && job->recommends_reboot) {
            undo_hint = "Restart Windows to finalize repair";
        }
        winkit_history_record("Repair", "repair", job->name, detail, undo_hint, ok);
    }
}

/* ---------------- Worker Threads ---------------- */

static DWORD WINAPI rp_scan_thread(LPVOID param) {
    repair_service *s = param;
    for (;;) {
        WaitForSingleObject(s->ev_rp_scan, INFINITE);
        for (;;) {
            lock_svc(s);
            if (s->shutdown) {
                unlock_svc(s);
                return 0;
            }
            if (!s->rp_scan_requested) {
                unlock_svc(s);
                break;
            }
            s->rp_scan_requested = false;
            s->rp_busy = true;
            unlock_svc(s);

            execute_rp_scan(s);

            lock_svc(s);
            s->rp_busy = false;
            unlock_svc(s);
        }
    }
}

static DWORD WINAPI jobs_worker_thread(LPVOID param) {
    repair_service *s = param;
    for (;;) {
        WaitForSingleObject(s->ev_jobs, INFINITE);

        for (;;) {
            lock_svc(s);
            if (s->shutdown) {
                unlock_svc(s);
                return 0;
            }
            int next_idx = -1;
            for (size_t i = 0; i < s->job_count; ++i) {
                if (s->jobs[i].status == REPAIR_JOB_QUEUED) {
                    next_idx = (int)i;
                    break;
                }
            }
            if (next_idx < 0) {
                s->queue_running = false;
                unlock_svc(s);
                break;
            }

            s->jobs[next_idx].status = REPAIR_JOB_RUNNING;
            s->queue_running = true;
            s->cancel_current = false;
            if (s->jobs[next_idx].kind == REPAIR_JOB_TASK &&
                s->jobs[next_idx].task_id >= 0 && s->jobs[next_idx].task_id < REPAIR_TASK_COUNT) {
                s->task_states[s->jobs[next_idx].task_id] = REPAIR_RUN_RUNNING;
                snprintf(s->task_notes[s->jobs[next_idx].task_id],
                         sizeof s->task_notes[0], "Running…");
            }
            s->queue_generation++;
            repair_job local = s->jobs[next_idx];
            unlock_svc(s);

            execute_single_job(s, &local);

            lock_svc(s);
            for (size_t i = 0; i < s->job_count; ++i) {
                if (s->jobs[i].job_id == local.job_id) {
                    s->jobs[i] = local;
                    break;
                }
            }
            if (local.kind == REPAIR_JOB_TASK &&
                local.task_id >= 0 && local.task_id < REPAIR_TASK_COUNT) {
                if (local.status == REPAIR_JOB_SUCCEEDED) {
                    s->task_states[local.task_id] = REPAIR_RUN_OK;
                    snprintf(s->task_notes[local.task_id], sizeof s->task_notes[0],
                             local.recommends_reboot ? "Completed · Reboot recommended" : "Completed");
                    if (local.recommends_reboot) s->reboot_recommended = true;
                } else if (local.status == REPAIR_JOB_CANCELLED) {
                    s->task_states[local.task_id] = REPAIR_RUN_CANCELLED;
                    snprintf(s->task_notes[local.task_id], sizeof s->task_notes[0], "Cancelled");
                } else {
                    s->task_states[local.task_id] = REPAIR_RUN_FAILED;
                    snprintf(s->task_notes[local.task_id], sizeof s->task_notes[0], "%s", local.error);
                }
            }
            event_push_locked(s, &local);
            s->cancel_current = false;
            s->queue_generation++;
            unlock_svc(s);
        }
    }
}

/* ---------------- Public API ---------------- */

repair_service *repair_service_create(void) {
    repair_service *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    InitializeCriticalSection(&s->mu);
    repair_rp_list_init(&s->restore_points);
    s->is_admin = app_is_process_elevated();
    s->next_job_id = 1;
    s->rp_generation = 1;
    s->queue_generation = 1;

    s->ev_rp_scan = CreateEventW(NULL, FALSE, FALSE, NULL);
    s->ev_jobs = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!s->ev_rp_scan || !s->ev_jobs) {
        if (s->ev_rp_scan) CloseHandle(s->ev_rp_scan);
        if (s->ev_jobs) CloseHandle(s->ev_jobs);
        DeleteCriticalSection(&s->mu);
        free(s);
        return NULL;
    }

    s->th_rp_scan = CreateThread(NULL, 0, rp_scan_thread, s, 0, NULL);
    s->th_jobs = CreateThread(NULL, 0, jobs_worker_thread, s, 0, NULL);
    if (!s->th_rp_scan || !s->th_jobs) {
        repair_service_destroy(s);
        return NULL;
    }
    return s;
}

void repair_service_destroy(repair_service *svc) {
    if (!svc) return;
    lock_svc(svc);
    svc->shutdown = true;
    svc->cancel_current = true;
    HANDLE p1 = svc->active_rp_proc;
    HANDLE p2 = svc->active_job_proc;
    unlock_svc(svc);

    if (p1) TerminateProcess(p1, 1);
    if (p2) TerminateProcess(p2, 1);
    if (svc->ev_rp_scan) SetEvent(svc->ev_rp_scan);
    if (svc->ev_jobs) SetEvent(svc->ev_jobs);

    if (svc->th_rp_scan) {
        WaitForSingleObject(svc->th_rp_scan, 4000);
        CloseHandle(svc->th_rp_scan);
    }
    if (svc->th_jobs) {
        WaitForSingleObject(svc->th_jobs, 4000);
        CloseHandle(svc->th_jobs);
    }
    if (svc->ev_rp_scan) CloseHandle(svc->ev_rp_scan);
    if (svc->ev_jobs) CloseHandle(svc->ev_jobs);
    repair_rp_list_free(&svc->restore_points);
    DeleteCriticalSection(&svc->mu);
    free(svc);
}

void repair_service_request_rp_scan(repair_service *svc) {
    if (!svc) return;
    lock_svc(svc);
    svc->rp_scan_requested = true;
    unlock_svc(svc);
    SetEvent(svc->ev_rp_scan);
}

static bool enqueue_job(repair_service *svc, const repair_job *tpl, uint64_t *job_id_out) {
    if (!svc || !tpl) return false;
    lock_svc(svc);

    /* Deduplicate active queued/running identical jobs */
    for (size_t i = 0; i < svc->job_count; ++i) {
        const repair_job *e = &svc->jobs[i];
        if (e->status != REPAIR_JOB_QUEUED && e->status != REPAIR_JOB_RUNNING) continue;
        if (e->kind != tpl->kind) continue;
        if (tpl->kind == REPAIR_JOB_TASK && e->task_id == tpl->task_id) {
            unlock_svc(svc);
            return false;
        }
        if (tpl->kind == REPAIR_JOB_DELETE_RP && e->rp_sequence == tpl->rp_sequence) {
            unlock_svc(svc);
            return false;
        }
    }

    if (svc->job_count >= REPAIR_MAX_JOBS) {
        /* Evict oldest finished job if full */
        size_t evict = REPAIR_MAX_JOBS;
        for (size_t i = 0; i < svc->job_count; ++i) {
            if (svc->jobs[i].status != REPAIR_JOB_QUEUED &&
                svc->jobs[i].status != REPAIR_JOB_RUNNING) {
                evict = i;
                break;
            }
        }
        if (evict >= svc->job_count) {
            unlock_svc(svc);
            return false;
        }
        for (size_t i = evict + 1; i < svc->job_count; ++i) {
            svc->jobs[i - 1] = svc->jobs[i];
        }
        svc->job_count--;
    }

    repair_job *slot = &svc->jobs[svc->job_count++];
    *slot = *tpl;
    slot->job_id = svc->next_job_id++;
    slot->status = REPAIR_JOB_QUEUED;
    if (slot->kind == REPAIR_JOB_TASK &&
        slot->task_id >= 0 && slot->task_id < REPAIR_TASK_COUNT) {
        svc->task_states[slot->task_id] = REPAIR_RUN_QUEUED;
        snprintf(svc->task_notes[slot->task_id], sizeof svc->task_notes[0], "Queued");
    }
    svc->queue_generation++;
    if (job_id_out) *job_id_out = slot->job_id;
    unlock_svc(svc);

    SetEvent(svc->ev_jobs);
    return true;
}

bool repair_service_enqueue_task(repair_service *svc, repair_task_id task_id,
                                 uint64_t *job_id_out) {
    const repair_task_def *def = repair_task_get((size_t)task_id);
    if (!svc || !def) return false;
    repair_job job;
    memset(&job, 0, sizeof job);
    job.kind = REPAIR_JOB_TASK;
    job.task_id = task_id;
    job.recommends_reboot = def->recommends_reboot;
    snprintf(job.name, sizeof job.name, "%s", def->name);
    snprintf(job.description, sizeof job.description, "%s", def->command_preview);
    return enqueue_job(svc, &job, job_id_out);
}

bool repair_service_enqueue_create_rp(repair_service *svc, const char *description,
                                      uint64_t *job_id_out) {
    if (!svc || !description || !description[0]) return false;
    char cmd_check[512];
    if (!winkit_build_restore_point_cmd(description, cmd_check, sizeof cmd_check)) return false;

    repair_job job;
    memset(&job, 0, sizeof job);
    job.kind = REPAIR_JOB_CREATE_RP;
    snprintf(job.name, sizeof job.name, "Create Restore Point");
    snprintf(job.description, sizeof job.description, "%s", description);
    return enqueue_job(svc, &job, job_id_out);
}

bool repair_service_enqueue_delete_rp(repair_service *svc, uint32_t sequence_number,
                                      const char *description, uint64_t *job_id_out) {
    if (!svc || sequence_number == 0) return false;
    repair_job job;
    memset(&job, 0, sizeof job);
    job.kind = REPAIR_JOB_DELETE_RP;
    job.rp_sequence = sequence_number;
    snprintf(job.name, sizeof job.name, "Delete Restore Point #%u", (unsigned)sequence_number);
    snprintf(job.description, sizeof job.description, "%s",
             (description && description[0]) ? description : "");
    return enqueue_job(svc, &job, job_id_out);
}

bool repair_service_cancel_current(repair_service *svc) {
    if (!svc) return false;
    lock_svc(svc);
    bool running = svc->queue_running;
    svc->cancel_current = true;
    HANDLE p = svc->active_job_proc;
    unlock_svc(svc);
    if (p) TerminateProcess(p, 1);
    return running;
}

void repair_service_cancel_all(repair_service *svc) {
    if (!svc) return;
    lock_svc(svc);
    svc->cancel_current = true;
    for (size_t i = 0; i < svc->job_count; ++i) {
        if (svc->jobs[i].status == REPAIR_JOB_QUEUED) {
            svc->jobs[i].status = REPAIR_JOB_CANCELLED;
            snprintf(svc->jobs[i].error, sizeof svc->jobs[i].error, "Cancelled by user.");
            if (svc->jobs[i].kind == REPAIR_JOB_TASK &&
                svc->jobs[i].task_id >= 0 && svc->jobs[i].task_id < REPAIR_TASK_COUNT) {
                svc->task_states[svc->jobs[i].task_id] = REPAIR_RUN_CANCELLED;
                snprintf(svc->task_notes[svc->jobs[i].task_id], sizeof svc->task_notes[0], "Cancelled");
            }
        }
    }
    HANDLE p = svc->active_job_proc;
    svc->queue_generation++;
    unlock_svc(svc);
    if (p) TerminateProcess(p, 1);
}

bool repair_service_remove_job(repair_service *svc, uint64_t job_id) {
    if (!svc || job_id == 0) return false;
    lock_svc(svc);
    bool removed = false;
    for (size_t i = 0; i < svc->job_count; ++i) {
        if (svc->jobs[i].job_id == job_id && svc->jobs[i].status != REPAIR_JOB_RUNNING) {
            for (size_t j = i + 1; j < svc->job_count; ++j) svc->jobs[j - 1] = svc->jobs[j];
            svc->job_count--;
            svc->queue_generation++;
            removed = true;
            break;
        }
    }
    unlock_svc(svc);
    return removed;
}

bool repair_service_retry_job(repair_service *svc, uint64_t job_id) {
    if (!svc || job_id == 0) return false;
    lock_svc(svc);
    bool retried = false;
    for (size_t i = 0; i < svc->job_count; ++i) {
        if (svc->jobs[i].job_id == job_id &&
            (svc->jobs[i].status == REPAIR_JOB_FAILED ||
             svc->jobs[i].status == REPAIR_JOB_CANCELLED)) {
            svc->jobs[i].status = REPAIR_JOB_QUEUED;
            svc->jobs[i].error[0] = '\0';
            svc->queue_generation++;
            retried = true;
            break;
        }
    }
    unlock_svc(svc);
    if (retried) SetEvent(svc->ev_jobs);
    return retried;
}

void repair_service_clear_finished(repair_service *svc) {
    if (!svc) return;
    lock_svc(svc);
    size_t w = 0;
    for (size_t i = 0; i < svc->job_count; ++i) {
        if (svc->jobs[i].status == REPAIR_JOB_QUEUED ||
            svc->jobs[i].status == REPAIR_JOB_RUNNING) {
            svc->jobs[w++] = svc->jobs[i];
        }
    }
    svc->job_count = w;
    svc->queue_generation++;
    unlock_svc(svc);
}

void repair_service_get_status(repair_service *svc, repair_service_status *out) {
    if (!svc || !out) return;
    memset(out, 0, sizeof *out);
    lock_svc(svc);
    out->is_admin = svc->is_admin;
    out->rp_busy = svc->rp_busy || svc->rp_scan_requested;
    out->rp_loaded = svc->rp_loaded;
    out->rp_needs_admin = svc->rp_needs_admin;
    snprintf(out->rp_error, sizeof out->rp_error, "%s", svc->rp_error);
    out->rp_generation = svc->rp_generation;
    out->rp_count = svc->restore_points.count;
    out->protection = svc->protection;

    out->queue_running = svc->queue_running;
    out->queue_generation = svc->queue_generation;
    out->job_count = svc->job_count;
    for (size_t i = 0; i < svc->job_count; ++i) {
        if (svc->jobs[i].status == REPAIR_JOB_QUEUED) out->queued_count++;
        else if (svc->jobs[i].status == REPAIR_JOB_SUCCEEDED) out->succeeded_count++;
        else if (svc->jobs[i].status == REPAIR_JOB_FAILED) out->failed_count++;
    }
    out->reboot_recommended = svc->reboot_recommended;
    out->has_pending_output = svc->output_len > 0;
    memcpy(out->task_states, svc->task_states, sizeof out->task_states);
    memcpy(out->task_notes, svc->task_notes, sizeof out->task_notes);
    unlock_svc(svc);
}

bool repair_service_is_busy(repair_service *svc) {
    if (!svc) return false;
    lock_svc(svc);
    bool queued = false;
    for (size_t i = 0; i < svc->job_count; ++i) {
        if (svc->jobs[i].status == REPAIR_JOB_QUEUED ||
            svc->jobs[i].status == REPAIR_JOB_RUNNING) {
            queued = true;
            break;
        }
    }
    bool busy = svc->rp_busy || svc->rp_scan_requested || svc->queue_running || queued ||
                svc->output_len > 0 || svc->event_count > 0;
    unlock_svc(svc);
    return busy;
}

bool repair_service_copy_restore_points(repair_service *svc, repair_restore_point_list *dst) {
    if (!svc || !dst) return false;
    lock_svc(svc);
    bool ok = repair_rp_list_copy(dst, &svc->restore_points);
    unlock_svc(svc);
    return ok;
}

size_t repair_service_copy_jobs(repair_service *svc, repair_job *out, size_t cap) {
    if (!svc || !out || cap == 0) return 0;
    lock_svc(svc);
    size_t n = svc->job_count < cap ? svc->job_count : cap;
    if (n > 0) memcpy(out, svc->jobs, n * sizeof(repair_job));
    unlock_svc(svc);
    return n;
}

size_t repair_service_drain_output(repair_service *svc, char *out, size_t cap) {
    if (!svc || !out || cap == 0) return 0;
    lock_svc(svc);
    size_t n = svc->output_len < cap ? svc->output_len : cap;
    if (n > 0) {
        size_t first = RPR_OUTPUT_RING_CAP - svc->output_head;
        if (first > n) first = n;
        memcpy(out, svc->output_buf + svc->output_head, first);
        if (n > first) memcpy(out + first, svc->output_buf, n - first);
        svc->output_head = (svc->output_head + n) % RPR_OUTPUT_RING_CAP;
        svc->output_len -= n;
    }
    unlock_svc(svc);
    return n;
}

bool repair_service_pop_event(repair_service *svc, repair_job *out) {
    if (!svc || !out) return false;
    lock_svc(svc);
    if (svc->event_count == 0) {
        unlock_svc(svc);
        return false;
    }
    *out = svc->events[svc->event_head];
    svc->event_head = (svc->event_head + 1) % RPR_EVENT_CAP;
    svc->event_count--;
    unlock_svc(svc);
    return true;
}

bool repair_launch_rstrui(void) {
    HINSTANCE r = ShellExecuteW(NULL, L"open", L"rstrui.exe", NULL, NULL, SW_SHOWNORMAL);
    return (INT_PTR)r > 32;
}

bool repair_launch_protection_settings(void) {
    HINSTANCE r = ShellExecuteW(NULL, L"open", L"SystemPropertiesProtection.exe",
                                NULL, NULL, SW_SHOWNORMAL);
    return (INT_PTR)r > 32;
}
