#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0A00
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif

#include <windows.h>
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable: 4201)
#endif
#include <restartmanager.h>
#ifdef _MSC_VER
#pragma warning(pop)
#endif
#include <shellapi.h>

#include "filetools_service.h"
#include "app_log.h"
#include "platform.h"
#include "winkit_common.h"
#include "winkit_history.h"

#include <ctype.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    FT_EVENT_CAP = 32,
    FT_RM_BATCH_SIZE = 64,
};

/* ---------------- String & Win32 Helpers ---------------- */

static void set_err(char *err, size_t cap, const char *msg) {
    if (!err || cap == 0) return;
    snprintf(err, cap, "%s", msg ? msg : "");
}

static void trim_path_input(const char *raw, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!raw) return;

    const char *s = raw;
    while (*s && isspace((unsigned char)*s)) ++s;
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) --len;
    if (len >= 2 && s[0] == '"' && s[len - 1] == '"') {
        ++s;
        len -= 2;
    }
    if (len >= cap) len = cap - 1;
    memcpy(out, s, len);
    out[len] = '\0';
    for (size_t i = 0; i < len; ++i) {
        if (out[i] == '/') out[i] = '\\';
    }
    while (len > 3 && out[len - 1] == '\\') {
        out[--len] = '\0';
    }
}

static wchar_t *utf8_to_wide_alloc(const char *s) {
    if (!s || !s[0]) return NULL;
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
    if (n <= 0) {
        out[0] = '\0';
    } else {
        out[cap - 1] = '\0';
    }
}

static void format_win32_err(DWORD err_code, char *out, size_t cap) {
    if (!out || cap == 0) return;
    wchar_t wbuf[256] = { 0 };
    DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                             NULL, err_code, 0, wbuf,
                             (DWORD)(sizeof wbuf / sizeof wbuf[0]), NULL);
    if (n > 0) {
        wide_to_utf8(wbuf, out, cap);
        size_t len = strlen(out);
        while (len > 0 && (out[len - 1] == '\r' || out[len - 1] == '\n' || out[len - 1] == ' ')) {
            out[--len] = '\0';
        }
        for (char *p = out; *p; ++p) {
            if (*p == '\r' || *p == '\n') *p = ' ';
        }
        return;
    }
    snprintf(out, cap, "Windows error %lu", (unsigned long)err_code);
}

static wchar_t *join_path_w(const wchar_t *dir, const wchar_t *name) {
    if (!dir || !name) return NULL;
    size_t dlen = wcslen(dir);
    size_t nlen = wcslen(name);
    bool need_sep = (dlen > 0 && dir[dlen - 1] != L'\\' && dir[dlen - 1] != L'/');
    size_t total = dlen + (need_sep ? 1u : 0u) + nlen + 1u;
    wchar_t *out = malloc(total * sizeof(wchar_t));
    if (!out) return NULL;
    memcpy(out, dir, dlen * sizeof(wchar_t));
    size_t pos = dlen;
    if (need_sep) out[pos++] = L'\\';
    memcpy(out + pos, name, (nlen + 1u) * sizeof(wchar_t));
    return out;
}

/* ---------------- Restart Manager File Lock Finder ---------------- */

typedef struct {
    wchar_t **paths;
    size_t count;
    size_t cap;
    bool truncated;
} wpath_vec;

static void wpath_vec_free(wpath_vec *v) {
    if (!v) return;
    for (size_t i = 0; i < v->count; ++i) {
        free(v->paths[i]);
    }
    free(v->paths);
    v->paths = NULL;
    v->count = 0;
    v->cap = 0;
}

static bool wpath_vec_push(wpath_vec *v, wchar_t *owned_path) {
    if (!v || !owned_path) return false;
    if (v->count >= v->cap) {
        size_t next = v->cap ? v->cap * 2 : 64;
        wchar_t **grown = realloc(v->paths, next * sizeof(wchar_t *));
        if (!grown) {
            free(owned_path);
            return false;
        }
        v->paths = grown;
        v->cap = next;
    }
    v->paths[v->count++] = owned_path;
    return true;
}

static void collect_folder_files_w(const wchar_t *dir, int depth, wpath_vec *out) {
    if (!dir || !out) return;
    if (out->count >= FILETOOLS_LOCK_MAX_FILES) {
        out->truncated = true;
        return;
    }
    if (depth > FILETOOLS_LOCK_MAX_DEPTH) {
        out->truncated = true;
        return;
    }

    wchar_t *pattern = join_path_w(dir, L"*");
    if (!pattern) return;

    WIN32_FIND_DATAW fd;
    HANDLE hf = FindFirstFileExW(pattern, FindExInfoBasic, &fd,
                                 FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    free(pattern);
    if (hf == INVALID_HANDLE_VALUE) return;

    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) {
            continue;
        }
        if (out->count >= FILETOOLS_LOCK_MAX_FILES) {
            out->truncated = true;
            break;
        }
        wchar_t *child = join_path_w(dir, fd.cFileName);
        if (!child) continue;

        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                collect_folder_files_w(child, depth + 1, out);
            }
            free(child);
        } else {
            wpath_vec_push(out, child);
        }
    } while (FindNextFileW(hf, &fd));

    FindClose(hf);
}

static filetools_proc_type map_rm_app_type(RM_APP_TYPE t) {
    switch (t) {
    case RmMainWindow:
    case RmOtherWindow:
    case RmConsole:
        return FILETOOLS_PROC_APPLICATION;
    case RmService:
        return FILETOOLS_PROC_SERVICE;
    case RmExplorer:
        return FILETOOLS_PROC_EXPLORER;
    case RmCritical:
        return FILETOOLS_PROC_CRITICAL;
    default:
        return FILETOOLS_PROC_UNKNOWN;
    }
}

static void query_process_image_path(uint32_t pid, const FILETIME *expected_start,
                                     char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (pid == 0 || pid == 4) return;

    HANDLE h_proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)pid);
    if (!h_proc) return;

    bool start_matches = true;
    if (expected_start && (expected_start->dwLowDateTime != 0 || expected_start->dwHighDateTime != 0)) {
        FILETIME ft_create, ft_exit, ft_kernel, ft_user;
        if (GetProcessTimes(h_proc, &ft_create, &ft_exit, &ft_kernel, &ft_user)) {
            if (CompareFileTime(expected_start, &ft_create) != 0) {
                start_matches = false;
            }
        }
    }

    if (start_matches) {
        wchar_t wimg[1024];
        DWORD wlen = (DWORD)(sizeof wimg / sizeof wimg[0]);
        if (QueryFullProcessImageNameW(h_proc, 0, wimg, &wlen) && wlen > 0) {
            wide_to_utf8(wimg, out, cap);
        }
    }

    CloseHandle(h_proc);
}

bool filetools_scan_locks_sync(const char *target_path,
                               filetools_lock_list *out,
                               size_t *files_scanned_out,
                               bool *truncated_out,
                               char *err, size_t err_cap) {
    if (out) out->count = 0;
    if (files_scanned_out) *files_scanned_out = 0;
    if (truncated_out) *truncated_out = false;
    set_err(err, err_cap, "");

    char clean[FILETOOLS_PATH_MAX];
    trim_path_input(target_path, clean, sizeof clean);
    if (!clean[0]) {
        set_err(err, err_cap, "Enter or browse a file or folder path first.");
        return false;
    }

    wchar_t *wtarget = utf8_to_wide_alloc(clean);
    if (!wtarget) {
        set_err(err, err_cap, "Could not decode target path.");
        return false;
    }

    DWORD attrs = GetFileAttributesW(wtarget);
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        DWORD e = GetLastError();
        char emsg[192];
        format_win32_err(e, emsg, sizeof emsg);
        snprintf(err, err_cap, "Target path not found: %s", emsg);
        free(wtarget);
        return false;
    }

    wpath_vec files;
    memset(&files, 0, sizeof files);

    if (attrs & FILE_ATTRIBUTE_DIRECTORY) {
        collect_folder_files_w(wtarget, 0, &files);
        if (files_scanned_out) *files_scanned_out = files.count;
        if (truncated_out) *truncated_out = files.truncated;
        if (files.count == 0) {
            wchar_t *dup = _wcsdup(wtarget);
            if (dup) wpath_vec_push(&files, dup);
        }
    } else {
        wchar_t *dup = _wcsdup(wtarget);
        if (dup) wpath_vec_push(&files, dup);
        if (files_scanned_out) *files_scanned_out = 1;
    }
    free(wtarget);

    if (files.count == 0) {
        wpath_vec_free(&files);
        return true;
    }

    DWORD session = 0;
    WCHAR session_key[CCH_RM_SESSION_KEY + 1];
    memset(session_key, 0, sizeof session_key);

    DWORD rm_err = RmStartSession(&session, 0, session_key);
    if (rm_err != ERROR_SUCCESS) {
        char emsg[192];
        format_win32_err(rm_err, emsg, sizeof emsg);
        snprintf(err, err_cap, "RmStartSession failed: %s", emsg);
        wpath_vec_free(&files);
        return false;
    }

    size_t idx = 0;
    while (idx < files.count) {
        UINT batch = (UINT)((files.count - idx > FT_RM_BATCH_SIZE) ? FT_RM_BATCH_SIZE : (files.count - idx));
        rm_err = RmRegisterResources(session, batch, (LPCWSTR *)(files.paths + idx),
                                     0, NULL, 0, NULL);
        if (rm_err != ERROR_SUCCESS && rm_err != ERROR_FILE_NOT_FOUND && rm_err != ERROR_PATH_NOT_FOUND) {
            for (UINT j = 0; j < batch; ++j) {
                LPCWSTR single = files.paths[idx + j];
                (void)RmRegisterResources(session, 1, &single, 0, NULL, 0, NULL);
            }
        }
        idx += batch;
    }

    UINT needed = 0;
    UINT count = 0;
    DWORD reboot_reasons = RmRebootReasonNone;
    RM_PROCESS_INFO *rgpi = NULL;

    for (int attempt = 0; attempt < 5; ++attempt) {
        rm_err = RmGetList(session, &needed, &count, rgpi, &reboot_reasons);
        if (rm_err == ERROR_MORE_DATA) {
            UINT next_count = needed + 8u;
            RM_PROCESS_INFO *grown = realloc(rgpi, next_count * sizeof(RM_PROCESS_INFO));
            if (!grown) {
                rm_err = ERROR_OUTOFMEMORY;
                break;
            }
            rgpi = grown;
            count = next_count;
            continue;
        }
        break;
    }

    bool ok = true;
    if (rm_err != ERROR_SUCCESS) {
        char emsg[192];
        format_win32_err(rm_err, emsg, sizeof emsg);
        snprintf(err, err_cap, "RmGetList failed: %s", emsg);
        ok = false;
    } else if (out && count > 0 && rgpi) {
        uint32_t self_pid = (uint32_t)GetCurrentProcessId();
        for (UINT i = 0; i < count; ++i) {
            uint32_t pid = (uint32_t)rgpi[i].Process.dwProcessId;
            bool dup = false;
            for (size_t k = 0; k < out->count; ++k) {
                if (out->items[k].pid == pid) {
                    dup = true;
                    break;
                }
            }
            if (dup) continue;

            filetools_lock_entry item;
            memset(&item, 0, sizeof item);
            item.pid = pid;
            wide_to_utf8(rgpi[i].strAppName, item.app_name, sizeof item.app_name);
            wide_to_utf8(rgpi[i].strServiceShortName, item.service_short_name, sizeof item.service_short_name);
            item.proc_type = map_rm_app_type(rgpi[i].ApplicationType);
            item.restartable = (rgpi[i].bRestartable != FALSE);
            item.app_status = (uint32_t)rgpi[i].AppStatus;

            query_process_image_path(pid, &rgpi[i].Process.ProcessStartTime,
                                     item.image_path, sizeof item.image_path);

            if (!item.app_name[0] && item.image_path[0]) {
                const char *slash = strrchr(item.image_path, '\\');
                snprintf(item.app_name, sizeof item.app_name, "%s",
                         (slash && slash[1]) ? (slash + 1) : item.image_path);
            }
            if (!item.app_name[0]) {
                snprintf(item.app_name, sizeof item.app_name, "PID %u", (unsigned)pid);
            }

            item.is_critical_blocked = filetools_is_critical_process(
                item.pid, self_pid, item.app_name, item.image_path, item.proc_type);

            filetools_lock_list_push(out, &item);
        }
    }

    free(rgpi);
    RmEndSession(session);
    wpath_vec_free(&files);
    return ok;
}

/* ---------------- Async Worker Service ---------------- */

typedef enum {
    FT_JOB_NONE = 0,
    FT_JOB_SCAN_LOCKS,
    FT_JOB_KILL_PROCESS,
    FT_JOB_DELETE_ON_REBOOT,
} ft_job_kind;

struct filetools_service {
    CRITICAL_SECTION mu;
    HANDLE ev_work;
    HANDLE th_worker;
    bool shutdown;
    bool is_admin;

    ft_job_kind pending_job;
    char req_path1[FILETOOLS_PATH_MAX];
    char req_path2[FILETOOLS_PATH_MAX];
    uint32_t req_pid;
    filetools_proc_type req_proc_type;

    bool lock_busy;
    bool lock_scanned;
    bool lock_truncated;
    size_t lock_files_scanned;
    uint64_t lock_gen;
    char lock_target[FILETOOLS_PATH_MAX];
    char lock_error[256];
    filetools_lock_list locks;

    bool action_busy;
    char active_action_label[160];

    filetools_event events[FT_EVENT_CAP];
    size_t event_head;
    size_t event_count;
};

static void push_event(filetools_service *svc, filetools_event_level level, const char *msg) {
    if (!svc || !msg || !msg[0]) return;
    EnterCriticalSection(&svc->mu);
    if (svc->event_count >= FT_EVENT_CAP) {
        svc->event_head = (svc->event_head + 1) % FT_EVENT_CAP;
        svc->event_count--;
    }
    size_t idx = (svc->event_head + svc->event_count) % FT_EVENT_CAP;
    svc->events[idx].level = level;
    snprintf(svc->events[idx].message, sizeof svc->events[idx].message, "%s", msg);
    svc->event_count++;
    LeaveCriticalSection(&svc->mu);
}

static void run_job_scan_locks(filetools_service *svc, const char *target) {
    filetools_lock_list found;
    filetools_lock_list_init(&found);
    size_t scanned = 0;
    bool truncated = false;
    char err[256] = { 0 };

    bool ok = filetools_scan_locks_sync(target, &found, &scanned, &truncated, err, sizeof err);

    EnterCriticalSection(&svc->mu);
    filetools_lock_list_copy(&svc->locks, &found);
    svc->lock_files_scanned = scanned;
    svc->lock_truncated = truncated;
    svc->lock_scanned = ok;
    snprintf(svc->lock_target, sizeof svc->lock_target, "%s", target);
    snprintf(svc->lock_error, sizeof svc->lock_error, "%s", ok ? "" : err);
    svc->lock_gen++;
    svc->lock_busy = false;
    LeaveCriticalSection(&svc->mu);

    filetools_lock_list_free(&found);

    if (!ok) {
        push_event(svc, FILETOOLS_EVENT_ERROR, err[0] ? err : "Lock scan failed.");
    }
}

static void run_job_kill_process(filetools_service *svc, uint32_t pid,
                                 const char *app_name, const char *image_path,
                                 filetools_proc_type proc_type) {
    uint32_t self_pid = (uint32_t)GetCurrentProcessId();
    char err[256] = { 0 };
    bool ok = false;

    if (filetools_is_critical_process(pid, self_pid, app_name, image_path, proc_type)) {
        snprintf(err, sizeof err, "Refused to terminate protected OS or WinKit process (PID %u).", (unsigned)pid);
    } else {
        HANDLE h_proc = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION,
                                    FALSE, (DWORD)pid);
        if (!h_proc) {
            DWORD e = GetLastError();
            if (e == ERROR_ACCESS_DENIED && !app_is_process_elevated()) {
                snprintf(err, sizeof err, "Access denied ending PID %u — restart WinKit as Administrator.", (unsigned)pid);
            } else {
                char emsg[160];
                format_win32_err(e, emsg, sizeof emsg);
                snprintf(err, sizeof err, "Could not open PID %u: %s", (unsigned)pid, emsg);
            }
        } else {
            char live_img[FILETOOLS_PATH_MAX] = { 0 };
            wchar_t wimg[1024];
            DWORD wlen = (DWORD)(sizeof wimg / sizeof wimg[0]);
            if (QueryFullProcessImageNameW(h_proc, 0, wimg, &wlen) && wlen > 0) {
                wide_to_utf8(wimg, live_img, sizeof live_img);
            }
            if (filetools_is_critical_process(pid, self_pid, app_name, live_img, proc_type)) {
                snprintf(err, sizeof err, "Refused to terminate critical system process (PID %u).", (unsigned)pid);
            } else if (!TerminateProcess(h_proc, 1)) {
                DWORD e = GetLastError();
                char emsg[160];
                format_win32_err(e, emsg, sizeof emsg);
                snprintf(err, sizeof err, "TerminateProcess failed for PID %u: %s", (unsigned)pid, emsg);
            } else {
                WaitForSingleObject(h_proc, 2000);
                ok = true;
            }
            CloseHandle(h_proc);
        }
    }

    char detail[256];
    snprintf(detail, sizeof detail, "%s (PID %u)", app_name && app_name[0] ? app_name : "Process", (unsigned)pid);
    winkit_history_record("File Tools", "file-tools", "Ended locking process", detail,
                          "Restart the closed application if needed", ok);

    if (ok) {
        char msg[256];
        snprintf(msg, sizeof msg, "Ended process %s (PID %u).",
                 app_name && app_name[0] ? app_name : "", (unsigned)pid);
        push_event(svc, FILETOOLS_EVENT_OK, msg);
        app_log_info("File Tools: %s", msg);

        char rescan_target[FILETOOLS_PATH_MAX] = { 0 };
        EnterCriticalSection(&svc->mu);
        snprintf(rescan_target, sizeof rescan_target, "%s", svc->lock_target);
        if (rescan_target[0]) svc->lock_busy = true;
        LeaveCriticalSection(&svc->mu);
        if (rescan_target[0]) {
            run_job_scan_locks(svc, rescan_target);
        }
    } else {
        push_event(svc, FILETOOLS_EVENT_ERROR, err[0] ? err : "Could not end process.");
        app_log_warn("File Tools: %s", err);
    }

    EnterCriticalSection(&svc->mu);
    svc->action_busy = false;
    svc->active_action_label[0] = '\0';
    LeaveCriticalSection(&svc->mu);
}

static void run_job_delete_on_reboot(filetools_service *svc, const char *target) {
    char clean[FILETOOLS_PATH_MAX];
    trim_path_input(target, clean, sizeof clean);

    char err[256] = { 0 };
    bool ok = false;

    if (!app_is_process_elevated()) {
        snprintf(err, sizeof err, "Administrator privileges are required to schedule deletion on reboot.");
    } else if (filetools_is_protected_path(clean, err, sizeof err)) {
        /* err already explains why it is protected */
    } else {
        wchar_t *wpath = utf8_to_wide_alloc(clean);
        if (!wpath) {
            snprintf(err, sizeof err, "Could not decode target path.");
        } else if (GetFileAttributesW(wpath) == INVALID_FILE_ATTRIBUTES) {
            snprintf(err, sizeof err, "Target path does not exist.");
            free(wpath);
        } else {
            if (MoveFileExW(wpath, NULL, MOVEFILE_DELAY_UNTIL_REBOOT)) {
                ok = true;
            } else {
                DWORD e = GetLastError();
                char emsg[160];
                format_win32_err(e, emsg, sizeof emsg);
                snprintf(err, sizeof err, "MoveFileExW failed: %s", emsg);
            }
            free(wpath);
        }
    }

    winkit_history_record("File Tools", "file-tools", "Scheduled delete on reboot", clean,
                          "Deletion runs automatically on the next Windows restart", ok);

    if (ok) {
        char msg[256];
        snprintf(msg, sizeof msg, "Scheduled for deletion on next reboot: %s", clean);
        push_event(svc, FILETOOLS_EVENT_OK, msg);
        app_log_info("File Tools: %s", msg);
    } else {
        push_event(svc, FILETOOLS_EVENT_ERROR, err[0] ? err : "Could not schedule deletion on reboot.");
        app_log_warn("File Tools: delete-on-reboot failed: %s", err);
    }

    EnterCriticalSection(&svc->mu);
    svc->action_busy = false;
    svc->active_action_label[0] = '\0';
    LeaveCriticalSection(&svc->mu);
}

static DWORD WINAPI worker_thread_proc(LPVOID param) {
    filetools_service *svc = (filetools_service *)param;
    for (;;) {
        WaitForSingleObject(svc->ev_work, 250);

        ft_job_kind job = FT_JOB_NONE;
        char p1[FILETOOLS_PATH_MAX] = { 0 };
        char p2[FILETOOLS_PATH_MAX] = { 0 };
        uint32_t pid = 0;
        filetools_proc_type ptype = FILETOOLS_PROC_UNKNOWN;

        EnterCriticalSection(&svc->mu);
        if (svc->shutdown) {
            LeaveCriticalSection(&svc->mu);
            break;
        }
        job = svc->pending_job;
        if (job != FT_JOB_NONE) {
            svc->pending_job = FT_JOB_NONE;
            snprintf(p1, sizeof p1, "%s", svc->req_path1);
            snprintf(p2, sizeof p2, "%s", svc->req_path2);
            pid = svc->req_pid;
            ptype = svc->req_proc_type;
        }
        LeaveCriticalSection(&svc->mu);

        switch (job) {
        case FT_JOB_SCAN_LOCKS:
            run_job_scan_locks(svc, p1);
            break;
        case FT_JOB_KILL_PROCESS:
            run_job_kill_process(svc, pid, p1, p2, ptype);
            break;
        case FT_JOB_DELETE_ON_REBOOT:
            run_job_delete_on_reboot(svc, p1);
            break;
        default:
            break;
        }
    }
    return 0;
}

/* ---------------- Public Async Service API ---------------- */

filetools_service *filetools_service_create(void) {
    filetools_service *svc = calloc(1, sizeof *svc);
    if (!svc) return NULL;

    InitializeCriticalSection(&svc->mu);
    svc->is_admin = app_is_process_elevated();
    filetools_lock_list_init(&svc->locks);

    svc->ev_work = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!svc->ev_work) {
        DeleteCriticalSection(&svc->mu);
        free(svc);
        return NULL;
    }

    svc->th_worker = CreateThread(NULL, 0, worker_thread_proc, svc, 0, NULL);
    if (!svc->th_worker) {
        CloseHandle(svc->ev_work);
        DeleteCriticalSection(&svc->mu);
        free(svc);
        return NULL;
    }
    return svc;
}

void filetools_service_destroy(filetools_service *svc) {
    if (!svc) return;

    EnterCriticalSection(&svc->mu);
    svc->shutdown = true;
    LeaveCriticalSection(&svc->mu);

    SetEvent(svc->ev_work);
    WaitForSingleObject(svc->th_worker, 5000);
    CloseHandle(svc->th_worker);
    CloseHandle(svc->ev_work);

    filetools_lock_list_free(&svc->locks);
    DeleteCriticalSection(&svc->mu);
    free(svc);
}

static bool is_busy_locked(const filetools_service *svc) {
    return svc->pending_job != FT_JOB_NONE ||
           svc->lock_busy ||
           svc->action_busy;
}

void filetools_service_get_status(filetools_service *svc, filetools_service_status *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (!svc) return;

    EnterCriticalSection(&svc->mu);
    out->is_admin = svc->is_admin;

    out->lock_busy = svc->lock_busy;
    out->lock_scanned = svc->lock_scanned;
    out->lock_truncated = svc->lock_truncated;
    out->lock_files_scanned = svc->lock_files_scanned;
    out->lock_count = svc->locks.count;
    out->lock_gen = svc->lock_gen;
    snprintf(out->lock_target, sizeof out->lock_target, "%s", svc->lock_target);
    snprintf(out->lock_error, sizeof out->lock_error, "%s", svc->lock_error);

    out->action_busy = svc->action_busy;
    snprintf(out->active_action_label, sizeof out->active_action_label, "%s", svc->active_action_label);
    LeaveCriticalSection(&svc->mu);
}

bool filetools_service_is_busy(filetools_service *svc) {
    if (!svc) return false;
    EnterCriticalSection(&svc->mu);
    bool busy = is_busy_locked(svc);
    LeaveCriticalSection(&svc->mu);
    return busy;
}

bool filetools_service_pop_event(filetools_service *svc, filetools_event *out) {
    if (!svc || !out) return false;
    EnterCriticalSection(&svc->mu);
    if (svc->event_count == 0) {
        LeaveCriticalSection(&svc->mu);
        return false;
    }
    *out = svc->events[svc->event_head];
    svc->event_head = (svc->event_head + 1) % FT_EVENT_CAP;
    svc->event_count--;
    LeaveCriticalSection(&svc->mu);
    return true;
}

bool filetools_service_scan_locks(filetools_service *svc, const char *target_path) {
    if (!svc || !target_path || !target_path[0]) return false;
    EnterCriticalSection(&svc->mu);
    if (is_busy_locked(svc)) {
        LeaveCriticalSection(&svc->mu);
        return false;
    }
    svc->pending_job = FT_JOB_SCAN_LOCKS;
    snprintf(svc->req_path1, sizeof svc->req_path1, "%s", target_path);
    svc->lock_busy = true;
    svc->lock_error[0] = '\0';
    LeaveCriticalSection(&svc->mu);
    SetEvent(svc->ev_work);
    return true;
}

bool filetools_service_copy_locks(filetools_service *svc, filetools_lock_list *out) {
    if (!svc || !out) return false;
    EnterCriticalSection(&svc->mu);
    bool ok = filetools_lock_list_copy(out, &svc->locks);
    LeaveCriticalSection(&svc->mu);
    return ok;
}

bool filetools_service_kill_process(filetools_service *svc, uint32_t pid,
                                    const char *app_name, const char *image_path,
                                    filetools_proc_type proc_type) {
    if (!svc) return false;
    if (filetools_is_critical_process(pid, (uint32_t)GetCurrentProcessId(),
                                      app_name, image_path, proc_type)) {
        push_event(svc, FILETOOLS_EVENT_ERROR, "Protected OS or WinKit process cannot be terminated.");
        return false;
    }
    EnterCriticalSection(&svc->mu);
    if (is_busy_locked(svc)) {
        LeaveCriticalSection(&svc->mu);
        return false;
    }
    svc->pending_job = FT_JOB_KILL_PROCESS;
    svc->req_pid = pid;
    svc->req_proc_type = proc_type;
    snprintf(svc->req_path1, sizeof svc->req_path1, "%s", app_name ? app_name : "");
    snprintf(svc->req_path2, sizeof svc->req_path2, "%s", image_path ? image_path : "");
    svc->action_busy = true;
    snprintf(svc->active_action_label, sizeof svc->active_action_label,
             "Ending %s (PID %u)", app_name && app_name[0] ? app_name : "process", (unsigned)pid);
    LeaveCriticalSection(&svc->mu);
    SetEvent(svc->ev_work);
    return true;
}

bool filetools_service_schedule_delete_reboot(filetools_service *svc, const char *target_path) {
    if (!svc || !target_path || !target_path[0]) return false;
    EnterCriticalSection(&svc->mu);
    if (is_busy_locked(svc)) {
        LeaveCriticalSection(&svc->mu);
        return false;
    }
    svc->pending_job = FT_JOB_DELETE_ON_REBOOT;
    snprintf(svc->req_path1, sizeof svc->req_path1, "%s", target_path);
    svc->action_busy = true;
    snprintf(svc->active_action_label, sizeof svc->active_action_label, "Scheduling delete on reboot");
    LeaveCriticalSection(&svc->mu);
    SetEvent(svc->ev_work);
    return true;
}

bool filetools_service_reveal_in_explorer(const char *path) {
    if (!path || !path[0]) return false;
    char arg[FILETOOLS_PATH_MAX + 32];
    snprintf(arg, sizeof arg, "/select,\"%s\"", path);
    wchar_t *warg = utf8_to_wide_alloc(arg);
    if (!warg) return false;
    HINSTANCE res = ShellExecuteW(NULL, L"open", L"explorer.exe", warg, NULL, SW_SHOWNORMAL);
    free(warg);
    return (INT_PTR)res > 32;
}
