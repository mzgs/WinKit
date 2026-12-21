#include "winget_service.h"
#include "app_log.h"
#include "winkit_history.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0600
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif
#include <windows.h>

enum {
    OUTPUT_RING_CAP = 128 * 1024,
    JOB_EVENT_CAP = 64,
    CAPTURE_MAX_BYTES = 4 * 1024 * 1024,
    CACHE_FILE_MAX_BYTES = 4 * 1024 * 1024,
};

struct winget_service {
    CRITICAL_SECTION mu;
    bool shutdown;

    HANDLE ev_inventory;
    HANDLE ev_search;
    HANDLE ev_queue;
    HANDLE th_inventory;
    HANDLE th_search;
    HANDLE th_queue;

    winget_wakeup_fn wakeup_fn;
    void *wakeup_user;
    ULONGLONG last_stream_wake_ms;

    wchar_t winget_exe[MAX_PATH];
    bool has_winget_exe;

    wchar_t cache_path[MAX_PATH];
    bool has_cache_path;

    /* Availability & inventory */
    winget_availability availability;
    char winget_version[64];
    bool inventory_requested;
    bool inventory_busy;
    bool inventory_loaded;
    bool inventory_from_cache;
    bool inventory_preliminary;
    char inventory_error[160];
    uint64_t inventory_generation;
    winget_package_list installed;
    winget_package_list updates;
    HANDLE active_inv_proc;

    /* Search */
    bool search_requested;
    bool search_cancel;
    bool search_busy;
    bool search_completed;
    char pending_search_query[WINGET_SEARCH_QUERY_MAX];
    char pending_search_source[WINGET_SOURCE_MAX];
    char active_search_query[WINGET_SEARCH_QUERY_MAX];
    char search_error[160];
    uint64_t search_generation;
    winget_package_list search_results;
    HANDLE active_search_proc;

    /* Action queue */
    winget_job jobs[WINGET_MAX_JOBS];
    size_t job_count;
    uint64_t next_job_id;
    uint64_t queue_generation;
    bool queue_running;
    bool cancel_current_job;
    HANDLE active_job_proc;

    /* Job completion events for UI toasts */
    winget_job events[JOB_EVENT_CAP];
    size_t event_head;
    size_t event_count;

    /* Live output ring buffer for UI terminal */
    char output_buf[OUTPUT_RING_CAP];
    size_t output_head;
    size_t output_len;
};

static void lock_svc(winget_service *s) { EnterCriticalSection(&s->mu); }
static void unlock_svc(winget_service *s) { LeaveCriticalSection(&s->mu); }

static void notify_wakeup(winget_service *s) {
    if (!s) return;
    winget_wakeup_fn fn = NULL;
    void *user = NULL;
    lock_svc(s);
    if (!s->shutdown) {
        fn = s->wakeup_fn;
        user = s->wakeup_user;
    }
    unlock_svc(s);
    if (fn) fn(user);
}

static void output_push_locked(winget_service *s, const char *data, size_t len) {
    if (!data || len == 0) return;
    if (len >= OUTPUT_RING_CAP) {
        data += (len - OUTPUT_RING_CAP);
        len = OUTPUT_RING_CAP;
        s->output_head = 0;
        s->output_len = 0;
    }
    if (s->output_len + len > OUTPUT_RING_CAP) {
        size_t drop = (s->output_len + len) - OUTPUT_RING_CAP;
        s->output_head = (s->output_head + drop) % OUTPUT_RING_CAP;
        s->output_len -= drop;
    }
    size_t write_pos = (s->output_head + s->output_len) % OUTPUT_RING_CAP;
    size_t first = OUTPUT_RING_CAP - write_pos;
    if (first > len) first = len;
    memcpy(s->output_buf + write_pos, data, first);
    if (len > first) {
        memcpy(s->output_buf, data + first, len - first);
    }
    s->output_len += len;
}

static void output_push(winget_service *s, const char *data, size_t len) {
    bool wake = false;
    ULONGLONG now = GetTickCount64();
    lock_svc(s);
    output_push_locked(s, data, len);
    if (!s->shutdown && s->wakeup_fn && (now - s->last_stream_wake_ms >= 20)) {
        s->last_stream_wake_ms = now;
        wake = true;
    }
    unlock_svc(s);
    if (wake) notify_wakeup(s);
}

static void output_printf(winget_service *s, const char *fmt, ...) {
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

static void event_push_locked(winget_service *s, const winget_job *job) {
    if (s->event_count >= JOB_EVENT_CAP) {
        s->event_head = (s->event_head + 1) % JOB_EVENT_CAP;
        s->event_count--;
    }
    size_t idx = (s->event_head + s->event_count) % JOB_EVENT_CAP;
    s->events[idx] = *job;
    s->event_count++;
}

static bool resolve_winget_exe(wchar_t *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = L'\0';
    DWORD n = SearchPathW(NULL, L"winget.exe", NULL, (DWORD)cap, out, NULL);
    if (n > 0 && n < cap) return true;

    wchar_t local_app[MAX_PATH];
    DWORD env_n = GetEnvironmentVariableW(L"LOCALAPPDATA", local_app, MAX_PATH);
    if (env_n > 0 && env_n < MAX_PATH) {
        int written = _snwprintf(out, cap, L"%ls\\Microsoft\\WindowsApps\\winget.exe", local_app);
        if (written > 0 && (size_t)written < cap) {
            DWORD attrs = GetFileAttributesW(out);
            if (attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY)) {
                return true;
            }
        }
    }
    out[0] = L'\0';
    return false;
}

typedef bool (*proc_cancel_fn)(void *user);
typedef void (*proc_chunk_fn)(const char *data, size_t len, void *user);

typedef struct {
    bool started;
    bool cancelled;
    DWORD exit_code;
    DWORD win32_err;
} proc_run_result;

static proc_run_result run_winget_process(winget_service *s, const char *cmdline_utf8,
                                          HANDLE *active_proc_slot,
                                          proc_cancel_fn should_cancel,
                                          proc_chunk_fn on_chunk, void *user) {
    proc_run_result res = { 0 };
    wchar_t exe_path[MAX_PATH] = { 0 };
    bool have_exe = false;

    lock_svc(s);
    if (s->has_winget_exe) {
        wcsncpy(exe_path, s->winget_exe, MAX_PATH - 1);
        have_exe = true;
    }
    unlock_svc(s);

    if (!have_exe) {
        if (resolve_winget_exe(exe_path, MAX_PATH)) {
            lock_svc(s);
            wcsncpy(s->winget_exe, exe_path, MAX_PATH - 1);
            s->has_winget_exe = true;
            unlock_svc(s);
            have_exe = true;
        }
    }

    int wlen = MultiByteToWideChar(CP_UTF8, 0, cmdline_utf8, -1, NULL, 0);
    if (wlen <= 0) {
        res.win32_err = ERROR_INVALID_PARAMETER;
        return res;
    }
    wchar_t *wcmd = malloc((size_t)wlen * sizeof(wchar_t));
    if (!wcmd) {
        res.win32_err = ERROR_OUTOFMEMORY;
        return res;
    }
    MultiByteToWideChar(CP_UTF8, 0, cmdline_utf8, -1, wcmd, wlen);

    SECURITY_ATTRIBUTES sa = {
        .nLength = sizeof sa,
        .lpSecurityDescriptor = NULL,
        .bInheritHandle = TRUE,
    };
    HANDLE read_pipe = NULL;
    HANDLE write_pipe = NULL;
    if (!CreatePipe(&read_pipe, &write_pipe, &sa, 0)) {
        res.win32_err = GetLastError();
        free(wcmd);
        return res;
    }
    SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = write_pipe;
    si.hStdError = write_pipe;

    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof pi);

    BOOL ok = CreateProcessW(have_exe ? exe_path : NULL, wcmd,
                             NULL, NULL, TRUE, CREATE_NO_WINDOW,
                             NULL, NULL, &si, &pi);
    DWORD err = ok ? 0 : GetLastError();
    CloseHandle(write_pipe);
    free(wcmd);

    if (!ok) {
        CloseHandle(read_pipe);
        res.win32_err = err;
        return res;
    }

    res.started = true;
    lock_svc(s);
    if (active_proc_slot) *active_proc_slot = pi.hProcess;
    unlock_svc(s);

    char chunk[4096];
    for (;;) {
        DWORD avail = 0;
        if (!PeekNamedPipe(read_pipe, NULL, 0, NULL, &avail, NULL)) {
            break;
        }
        if (avail > 0) {
            DWORD to_read = avail < (DWORD)sizeof chunk ? avail : (DWORD)sizeof chunk;
            DWORD got = 0;
            if (!ReadFile(read_pipe, chunk, to_read, &got, NULL) || got == 0) {
                break;
            }
            if (on_chunk) on_chunk(chunk, (size_t)got, user);
            if (should_cancel && should_cancel(s)) {
                TerminateProcess(pi.hProcess, 1);
                res.cancelled = true;
                break;
            }
            continue;
        }
        if (should_cancel && should_cancel(s)) {
            TerminateProcess(pi.hProcess, 1);
            res.cancelled = true;
            break;
        }
        DWORD wait = WaitForSingleObject(pi.hProcess, 8);
        if (wait == WAIT_OBJECT_0) {
            if (PeekNamedPipe(read_pipe, NULL, 0, NULL, &avail, NULL) && avail > 0) {
                continue;
            }
            break;
        }
    }

    WaitForSingleObject(pi.hProcess, 500);
    DWORD code = 1;
    if (GetExitCodeProcess(pi.hProcess, &code)) {
        res.exit_code = code;
    }

    lock_svc(s);
    if (active_proc_slot && *active_proc_slot == pi.hProcess) {
        *active_proc_slot = NULL;
    }
    unlock_svc(s);

    CloseHandle(read_pipe);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return res;
}

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} capture_buf;

static void capture_chunk(const char *chunk, size_t len, void *user) {
    capture_buf *cb = user;
    if (!cb || len == 0 || cb->len >= CAPTURE_MAX_BYTES) return;
    if (cb->len + len > CAPTURE_MAX_BYTES) {
        len = CAPTURE_MAX_BYTES - cb->len;
    }
    if (cb->len + len + 1 > cb->cap) {
        size_t next = cb->cap ? cb->cap * 2 : 16384;
        while (next < cb->len + len + 1) next *= 2;
        if (next > CAPTURE_MAX_BYTES + 1) next = CAPTURE_MAX_BYTES + 1;
        char *grown = realloc(cb->data, next);
        if (!grown) return;
        cb->data = grown;
        cb->cap = next;
    }
    memcpy(cb->data + cb->len, chunk, len);
    cb->len += len;
    cb->data[cb->len] = '\0';
}

static bool inv_should_cancel(void *user) {
    winget_service *s = user;
    lock_svc(s);
    bool cancel = s->shutdown;
    unlock_svc(s);
    return cancel;
}

static bool search_should_cancel(void *user) {
    winget_service *s = user;
    lock_svc(s);
    bool cancel = s->shutdown || s->search_cancel;
    unlock_svc(s);
    return cancel;
}

static bool job_should_cancel(void *user) {
    winget_service *s = user;
    lock_svc(s);
    bool cancel = s->shutdown || s->cancel_current_job;
    unlock_svc(s);
    return cancel;
}

static void stream_job_chunk(const char *chunk, size_t len, void *user) {
    winget_service *s = user;
    output_push(s, chunk, len);
}

static bool copy_package_list(const winget_package_list *src, winget_package_list *dst) {
    if (!src || !dst) return false;
    winget_package_list_clear(dst);
    dst->truncated = src->truncated;
    for (size_t i = 0; i < src->count; ++i) {
        if (!winget_package_list_push(dst, &src->items[i])) return false;
    }
    return true;
}

/* Merge upgrade info into installed entries so Installed stays consistent with Updates. */
static void merge_upgrades_into_installed(winget_package_list *installed,
                                          const winget_package_list *upgrades) {
    for (size_t u = 0; u < upgrades->count; ++u) {
        const winget_package *up = &upgrades->items[u];
        for (size_t i = 0; i < installed->count; ++i) {
            winget_package *inst = &installed->items[i];
            if (winget_str_eq_ci(inst->id, up->id)) {
                if (up->available[0]) {
                    snprintf(inst->available, sizeof inst->available, "%s", up->available);
                }
                if (up->explicit_target) inst->explicit_target = true;
            }
        }
    }
}

static bool wide_to_utf8_buf(const wchar_t *w, char *out, size_t cap) {
    if (!w || !out || cap == 0) return false;
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL);
    if (n <= 0) {
        out[0] = '\0';
        return false;
    }
    return true;
}

static bool utf8_to_wide_buf(const char *s, wchar_t *out, size_t cap) {
    if (!s || !out || cap == 0) return false;
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, out, (int)cap);
    if (n <= 0) {
        out[0] = L'\0';
        return false;
    }
    return true;
}

static void format_winget_version(const char *raw, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!raw || !raw[0]) return;

    char tmp[64];
    snprintf(tmp, sizeof tmp, "%s", raw);
    /* Trim trailing ".0" on 4-part AppX versions (e.g. "1.30.320.0" -> "1.30.320"). */
    int dots = 0;
    for (const char *p = tmp; *p; ++p) {
        if (*p == '.') ++dots;
    }
    size_t len = strlen(tmp);
    if (dots == 3 && len > 2 && tmp[len - 2] == '.' && tmp[len - 1] == '0') {
        tmp[len - 2] = '\0';
    }
    if (tmp[0] == 'v' || tmp[0] == 'V') {
        snprintf(out, cap, "%s", tmp);
    } else {
        snprintf(out, cap, "v%s", tmp);
    }
}

/* Detect winget version in <1 ms from the AppInstaller MSIX registry key without spawning winget.exe. */
static bool detect_winget_version_from_registry(char *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = '\0';

    HKEY hroot = NULL;
    if (RegOpenKeyExW(
            HKEY_CURRENT_USER,
            L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\AppModel\\Repository\\Packages",
            0, KEY_READ, &hroot) != ERROR_SUCCESS) {
        return false;
    }

    static const wchar_t k_prefix[] = L"Microsoft.DesktopAppInstaller_";
    const size_t prefix_len = (sizeof k_prefix / sizeof k_prefix[0]) - 1;
    wchar_t subname[256];
    bool found = false;

    for (DWORD i = 0; ; ++i) {
        DWORD sublen = (DWORD)(sizeof subname / sizeof subname[0]);
        if (RegEnumKeyExW(hroot, i, subname, &sublen, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) {
            break;
        }
        if (sublen > prefix_len && _wcsnicmp(subname, k_prefix, prefix_len) == 0) {
            const wchar_t *vstart = subname + prefix_len;
            const wchar_t *vend = wcschr(vstart, L'_');
            if (vend && vend > vstart && (size_t)(vend - vstart) < 48) {
                wchar_t vw[48];
                size_t vlen = (size_t)(vend - vstart);
                memcpy(vw, vstart, vlen * sizeof(wchar_t));
                vw[vlen] = L'\0';
                char vutf8[48];
                if (wide_to_utf8_buf(vw, vutf8, sizeof vutf8)) {
                    format_winget_version(vutf8, out, cap);
                    found = out[0] != '\0';
                    break;
                }
            }
        }
    }
    RegCloseKey(hroot);
    return found;
}

static bool extract_version_from_installed(const winget_package_list *list, char *out, size_t cap) {
    if (!list || !out || cap == 0) return false;
    for (size_t i = 0; i < list->count; ++i) {
        if (winget_str_eq_ci(list->items[i].id, "Microsoft.AppInstaller") &&
            list->items[i].version[0]) {
            format_winget_version(list->items[i].version, out, cap);
            return out[0] != '\0';
        }
    }
    return false;
}

static bool reg_read_wstr_val(HKEY key, const wchar_t *name, wchar_t *out, size_t cap) {
    DWORD type = 0;
    DWORD bytes = (DWORD)(cap * sizeof(wchar_t));
    if (RegQueryValueExW(key, name, NULL, &type, (LPBYTE)out, &bytes) != ERROR_SUCCESS) {
        return false;
    }
    if (type != REG_SZ && type != REG_EXPAND_SZ) return false;
    out[cap - 1] = L'\0';
    return out[0] != L'\0';
}

static bool reg_read_dword_val(HKEY key, const wchar_t *name, DWORD *out) {
    DWORD type = 0;
    DWORD val = 0;
    DWORD bytes = sizeof val;
    if (RegQueryValueExW(key, name, NULL, &type, (LPBYTE)&val, &bytes) != ERROR_SUCCESS) {
        return false;
    }
    if (type != REG_DWORD) return false;
    *out = val;
    return true;
}

static void scan_arp_hive_preliminary(HKEY root, const wchar_t *subpath,
                                      const char *arp_prefix, winget_package_list *out) {
    HKEY hroot = NULL;
    if (RegOpenKeyExW(root, subpath, 0, KEY_READ, &hroot) != ERROR_SUCCESS) return;

    wchar_t subname[256];
    for (DWORD i = 0; ; ++i) {
        DWORD sublen = (DWORD)(sizeof subname / sizeof subname[0]);
        if (RegEnumKeyExW(hroot, i, subname, &sublen, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) {
            break;
        }
        HKEY hsub = NULL;
        if (RegOpenKeyExW(hroot, subname, 0, KEY_READ, &hsub) != ERROR_SUCCESS) continue;

        DWORD sys_comp = 0;
        wchar_t parent_key[64] = { 0 };
        wchar_t rel_type[64] = { 0 };
        wchar_t disp_w[256] = { 0 };
        wchar_t uninst_w[32] = { 0 };

        bool skip = false;
        if (reg_read_dword_val(hsub, L"SystemComponent", &sys_comp) && sys_comp == 1) skip = true;
        if (!skip && reg_read_wstr_val(hsub, L"ParentKeyName", parent_key, 64)) skip = true;
        if (!skip && reg_read_wstr_val(hsub, L"ReleaseType", rel_type, 64)) {
            if (_wcsicmp(rel_type, L"Update") == 0 ||
                _wcsicmp(rel_type, L"Hotfix") == 0 ||
                _wcsicmp(rel_type, L"Security Update") == 0 ||
                _wcsicmp(rel_type, L"Service Pack") == 0) {
                skip = true;
            }
        }
        if (!skip && !reg_read_wstr_val(hsub, L"DisplayName", disp_w, 256)) skip = true;
        if (!skip &&
            !reg_read_wstr_val(hsub, L"UninstallString", uninst_w, 32) &&
            !reg_read_wstr_val(hsub, L"QuietUninstallString", uninst_w, 32)) {
            skip = true;
        }

        if (!skip) {
            wchar_t ver_w[64] = { 0 };
            reg_read_wstr_val(hsub, L"DisplayVersion", ver_w, 64);

            char name_utf8[WINGET_NAME_MAX] = "";
            char sub_utf8[WINGET_ID_MAX] = "";
            char ver_utf8[WINGET_VERSION_MAX] = "";
            if (wide_to_utf8_buf(disp_w, name_utf8, sizeof name_utf8) &&
                wide_to_utf8_buf(subname, sub_utf8, sizeof sub_utf8)) {
                if (!ver_w[0] || !wide_to_utf8_buf(ver_w, ver_utf8, sizeof ver_utf8)) {
                    snprintf(ver_utf8, sizeof ver_utf8, "Unknown");
                }
                winget_package pkg;
                memset(&pkg, 0, sizeof pkg);
                snprintf(pkg.name, sizeof pkg.name, "%s", name_utf8);
                snprintf(pkg.id, sizeof pkg.id, "%s%s", arp_prefix, sub_utf8);
                snprintf(pkg.version, sizeof pkg.version, "%s", ver_utf8);

                bool dup = false;
                for (size_t k = 0; k < out->count; ++k) {
                    if (winget_str_eq_ci(out->items[k].id, pkg.id) ||
                        (winget_str_eq_ci(out->items[k].name, pkg.name) &&
                         winget_str_eq_ci(out->items[k].version, pkg.version))) {
                        dup = true;
                        break;
                    }
                }
                if (!dup) {
                    winget_package_list_push(out, &pkg);
                }
            }
        }
        RegCloseKey(hsub);
    }
    RegCloseKey(hroot);
}

/* Fast (~15 ms) native ARP registry scan used on cold start when no disk cache exists yet. */
static bool seed_local_arp_inventory(winget_package_list *out) {
    if (!out) return false;
    winget_package_list_clear(out);
    scan_arp_hive_preliminary(HKEY_LOCAL_MACHINE,
                              L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall",
                              "ARP\\Machine\\X64\\", out);
    scan_arp_hive_preliminary(HKEY_LOCAL_MACHINE,
                              L"SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall",
                              "ARP\\Machine\\X86\\", out);
    scan_arp_hive_preliminary(HKEY_CURRENT_USER,
                              L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall",
                              "ARP\\User\\X64\\", out);
    return out->count > 0;
}

static void save_cache_file_atomic(const wchar_t *path, const char *json, size_t len) {
    if (!path || !path[0] || !json || len == 0) return;
    wchar_t tmp[MAX_PATH];
    int n = _snwprintf(tmp, MAX_PATH, L"%ls.%lu.tmp", path, (unsigned long)GetCurrentThreadId());
    if (n <= 0 || n >= MAX_PATH) return;

    FILE *f = _wfopen(tmp, L"wb");
    if (!f) return;
    size_t wrote = fwrite(json, 1, len, f);
    fclose(f);
    if (wrote == len) {
        if (!MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING)) {
            DeleteFileW(tmp);
        }
    } else {
        DeleteFileW(tmp);
    }
}

static void save_cache_snapshot(winget_service *s) {
    wchar_t path[MAX_PATH] = { 0 };
    char ver[64] = "";
    winget_package_list inst, upd;
    winget_package_list_init(&inst);
    winget_package_list_init(&upd);

    bool ok = false;
    lock_svc(s);
    if (s->has_cache_path && !s->shutdown && s->inventory_loaded && !s->inventory_preliminary) {
        wcsncpy(path, s->cache_path, MAX_PATH - 1);
        snprintf(ver, sizeof ver, "%s", s->winget_version);
        ok = copy_package_list(&s->installed, &inst) && copy_package_list(&s->updates, &upd);
    }
    unlock_svc(s);

    if (ok && path[0]) {
        uint64_t now_epoch = (uint64_t)time(NULL);
        char *json = winget_inventory_cache_to_json(&inst, &upd, ver, now_epoch);
        if (json) {
            save_cache_file_atomic(path, json, strlen(json));
            free(json);
        }
    }
    winget_package_list_free(&inst);
    winget_package_list_free(&upd);
}

static bool list_contains_id(const winget_package_list *list, const char *id) {
    if (!list || !id || !id[0]) return false;
    for (size_t i = 0; i < list->count; ++i) {
        if (winget_str_eq_ci(list->items[i].id, id)) return true;
    }
    return false;
}

static bool list_contains_name(const winget_package_list *list, const char *name) {
    if (!list || !name || !name[0]) return false;
    for (size_t i = 0; i < list->count; ++i) {
        if (winget_str_eq_ci(list->items[i].name, name)) return true;
    }
    return false;
}

static void apply_pin_state_locked(winget_service *s, const char *pkg_id, bool pinned) {
    if (!s || !pkg_id || !pkg_id[0]) return;
    for (size_t i = 0; i < s->installed.count; ++i) {
        if (winget_str_eq_ci(s->installed.items[i].id, pkg_id)) {
            s->installed.items[i].is_pinned = pinned;
        }
    }
    for (size_t i = 0; i < s->updates.count; ++i) {
        if (winget_str_eq_ci(s->updates.items[i].id, pkg_id)) {
            s->updates.items[i].is_pinned = pinned;
        }
    }
}

/* Query `winget pin list` silently; degrades gracefully on older winget versions without `pin`.
 * Returns false only if cancelled due to service shutdown. */
static bool fetch_and_apply_pins(winget_service *s) {
    char pin_cmd[256];
    if (!winget_build_pin_list_cmdline(pin_cmd, sizeof pin_cmd)) return true;

    capture_buf pbuf = { 0 };
    proc_run_result pres = run_winget_process(
        s, pin_cmd, &s->active_inv_proc,
        inv_should_cancel, capture_chunk, &pbuf);
    if (pres.cancelled) {
        free(pbuf.data);
        return false;
    }

    if (pres.started && pres.exit_code == 0) {
        winget_package_list pins;
        winget_package_list_init(&pins);
        if (winget_parse_pin_list_output(pbuf.data ? pbuf.data : "", &pins)) {
            lock_svc(s);
            winget_apply_pins(&s->installed, &pins);
            winget_apply_pins(&s->updates, &pins);
            unlock_svc(s);
        }
        winget_package_list_free(&pins);
    }
    free(pbuf.data);
    return true;
}

static void run_inventory_refresh(winget_service *s) {
    lock_svc(s);
    if (s->availability == WINGET_AVAIL_UNKNOWN || s->availability == WINGET_AVAIL_UNAVAILABLE) {
        s->availability = WINGET_AVAIL_CHECKING;
    }
    s->inventory_busy = true;
    s->inventory_error[0] = '\0';
    bool have_exe = s->has_winget_exe;
    bool need_version = !s->winget_version[0];
    bool already_loaded = s->inventory_loaded;
    unlock_svc(s);

    /* Fast path: check winget.exe presence & AppInstaller version via Win32 APIs (<1 ms)
     * instead of spawning a blocking `winget.exe --version` subprocess (~150-300 ms). */
    if (!have_exe) {
        wchar_t exe_path[MAX_PATH] = { 0 };
        if (resolve_winget_exe(exe_path, MAX_PATH)) {
            lock_svc(s);
            wcsncpy(s->winget_exe, exe_path, MAX_PATH - 1);
            s->has_winget_exe = true;
            unlock_svc(s);
            have_exe = true;
        }
    }

    if (!have_exe) {
        lock_svc(s);
        s->availability = WINGET_AVAIL_UNAVAILABLE;
        s->inventory_busy = false;
        snprintf(s->inventory_error, sizeof s->inventory_error,
                 "Windows Package Manager (winget) was not found.");
        s->inventory_generation++;
        unlock_svc(s);
        app_log_warn("winget.exe not found on PATH or WindowsApps");
        notify_wakeup(s);
        return;
    }

    if (need_version) {
        char reg_ver[64] = "";
        if (detect_winget_version_from_registry(reg_ver, sizeof reg_ver)) {
            lock_svc(s);
            snprintf(s->winget_version, sizeof s->winget_version, "%s", reg_ver);
            if (s->availability == WINGET_AVAIL_CHECKING) {
                s->availability = WINGET_AVAIL_READY;
            }
            unlock_svc(s);
            app_log_info("Detected winget %s (registry)", reg_ver);
        }
    }

    /* Cold-start fast path: when no cached snapshot is loaded yet, seed the UI immediately
     * from Windows Uninstall registry keys (~15 ms) while `winget list` runs. */
    if (!already_loaded) {
        winget_package_list prelim;
        winget_package_list_init(&prelim);
        if (seed_local_arp_inventory(&prelim)) {
            lock_svc(s);
            if (!s->shutdown && !s->inventory_loaded) {
                winget_package_list_free(&s->installed);
                s->installed = prelim;
                memset(&prelim, 0, sizeof prelim);
                s->inventory_loaded = true;
                s->inventory_from_cache = true;
                s->inventory_preliminary = true;
                s->inventory_generation++;
            }
            unlock_svc(s);
            notify_wakeup(s);
        }
        winget_package_list_free(&prelim);
    }

    /* Step 1: winget list (returns installed apps + Available column for both winget & msstore). */
    char list_cmd[256];
    winget_build_list_cmdline(list_cmd, sizeof list_cmd);
    capture_buf lbuf = { 0 };
    proc_run_result lres = run_winget_process(
        s, list_cmd, &s->active_inv_proc,
        inv_should_cancel, capture_chunk, &lbuf);
    if (lres.cancelled) {
        free(lbuf.data);
        return;
    }

    winget_package_list installed;
    winget_package_list_init(&installed);
    winget_package_list preliminary_updates;
    winget_package_list_init(&preliminary_updates);
    winget_package_list msstore_updates;
    winget_package_list_init(&msstore_updates);

    bool has_winget_upd = false;
    bool has_other_src_upd = false;

    if (lres.started) {
        winget_parse_table_output(lbuf.data ? lbuf.data : "", WINGET_PARSE_LIST, &installed);
        for (size_t i = 0; i < installed.count; ++i) {
            const winget_package *p = &installed.items[i];
            if (p->available[0]) {
                winget_package_list_push(&preliminary_updates, p);
                if (winget_str_eq_ci(p->source, "winget")) {
                    has_winget_upd = true;
                } else if (winget_str_eq_ci(p->source, "msstore")) {
                    winget_package_list_push(&msstore_updates, p);
                } else if (p->source[0]) {
                    has_other_src_upd = true;
                } else {
                    has_winget_upd = true;
                }
            }
        }
    }
    free(lbuf.data);

    if (!lres.started) {
        winget_package_list_free(&installed);
        winget_package_list_free(&preliminary_updates);
        winget_package_list_free(&msstore_updates);
        lock_svc(s);
        s->availability = WINGET_AVAIL_UNAVAILABLE;
        s->inventory_busy = false;
        snprintf(s->inventory_error, sizeof s->inventory_error, "Could not launch winget.");
        s->inventory_generation++;
        unlock_svc(s);
        notify_wakeup(s);
        return;
    }

    char fallback_ver[64] = "";
    extract_version_from_installed(&installed, fallback_ver, sizeof fallback_ver);

    size_t inst_count = installed.count;
    size_t prelim_upd_count = preliminary_updates.count;

    /* Preserve explicit_target and is_pinned hints from previous snapshot to avoid badge flicker. */
    lock_svc(s);
    for (size_t i = 0; i < installed.count; ++i) {
        for (size_t j = 0; j < s->installed.count; ++j) {
            if (s->installed.items[j].is_pinned &&
                winget_str_eq_ci(installed.items[i].id, s->installed.items[j].id)) {
                installed.items[i].is_pinned = true;
                break;
            }
        }
    }
    for (size_t i = 0; i < preliminary_updates.count; ++i) {
        for (size_t j = 0; j < s->updates.count; ++j) {
            if (winget_str_eq_ci(preliminary_updates.items[i].id, s->updates.items[j].id)) {
                if (s->updates.items[j].explicit_target) {
                    preliminary_updates.items[i].explicit_target = true;
                }
                if (s->updates.items[j].is_pinned) {
                    preliminary_updates.items[i].is_pinned = true;
                }
                break;
            }
        }
    }
    s->availability = WINGET_AVAIL_READY;
    if (!s->winget_version[0] && fallback_ver[0]) {
        snprintf(s->winget_version, sizeof s->winget_version, "%s", fallback_ver);
        app_log_info("Detected winget %s (list)", fallback_ver);
    }
    winget_package_list_free(&s->installed);
    s->installed = installed;
    winget_package_list_free(&s->updates);
    s->updates = preliminary_updates;
    s->inventory_loaded = true;
    s->inventory_from_cache = false;
    s->inventory_preliminary = false;

    /* Skip Step 2 (winget upgrade) when there are 0 updates or only msstore updates
     * (which `winget list` already queried live from StoreEdgeFD). */
    bool need_upgrade_pass = (prelim_upd_count > 0) && (has_winget_upd || has_other_src_upd);
    if (inst_count == 0) {
        need_upgrade_pass = true;
    }
    s->inventory_generation++;
    unlock_svc(s);

    notify_wakeup(s);

    if (!need_upgrade_pass) {
        winget_package_list_free(&msstore_updates);
        if (!fetch_and_apply_pins(s)) return;
        lock_svc(s);
        s->inventory_busy = false;
        s->inventory_generation++;
        unlock_svc(s);
        save_cache_snapshot(s);
        notify_wakeup(s);
        return;
    }

    /* Step 2: refine upgrades (explicit-target & pins). When no custom 3rd-party source is
     * present, query only `--source winget` (~2x faster by avoiding a duplicate msstore REST
     * round-trip) and keep msstore updates already discovered in Step 1. */
    bool winget_only = has_winget_upd && !has_other_src_upd && inst_count > 0;
    char upg_cmd[256];
    winget_build_upgrade_list_source_cmdline(winget_only ? "winget" : NULL, upg_cmd, sizeof upg_cmd);
    capture_buf ubuf = { 0 };
    proc_run_result ures = run_winget_process(
        s, upg_cmd, &s->active_inv_proc,
        inv_should_cancel, capture_chunk, &ubuf);
    if (ures.cancelled) {
        free(ubuf.data);
        winget_package_list_free(&msstore_updates);
        return;
    }

    winget_package_list upgrades;
    winget_package_list_init(&upgrades);
    if (ures.started) {
        winget_parse_table_output(ubuf.data ? ubuf.data : "", WINGET_PARSE_UPGRADE, &upgrades);
    }
    free(ubuf.data);

    if (winget_only) {
        winget_package_list merged;
        winget_package_list_init(&merged);

        lock_svc(s);
        for (size_t i = 0; i < upgrades.count; ++i) {
            winget_package pkg = upgrades.items[i];
            if (!pkg.source[0]) {
                snprintf(pkg.source, sizeof pkg.source, "winget");
            }
            /* If winget list correlated this app to msstore, skip its winget-source alias. */
            if (!list_contains_id(&s->installed, pkg.id) &&
                list_contains_name(&msstore_updates, pkg.name)) {
                continue;
            }
            winget_package_list_push(&merged, &pkg);
        }
        unlock_svc(s);

        for (size_t i = 0; i < msstore_updates.count; ++i) {
            if (!list_contains_id(&merged, msstore_updates.items[i].id)) {
                winget_package_list_push(&merged, &msstore_updates.items[i]);
            }
        }
        winget_package_list_free(&upgrades);
        upgrades = merged;
    }
    winget_package_list_free(&msstore_updates);

    lock_svc(s);
    merge_upgrades_into_installed(&s->installed, &upgrades);
    winget_package_list_free(&s->updates);
    s->updates = upgrades;
    s->inventory_loaded = true;
    s->inventory_from_cache = false;
    s->inventory_preliminary = false;
    unlock_svc(s);

    /* Step 3: query `winget pin list` and cross-reference pinned state onto installed & updates. */
    if (!fetch_and_apply_pins(s)) return;

    lock_svc(s);
    s->inventory_busy = false;
    s->inventory_generation++;
    unlock_svc(s);

    save_cache_snapshot(s);
    notify_wakeup(s);
}

static DWORD WINAPI inventory_thread_main(LPVOID param) {
    winget_service *s = param;
    for (;;) {
        WaitForSingleObject(s->ev_inventory, INFINITE);
        for (;;) {
            lock_svc(s);
            if (s->shutdown) {
                unlock_svc(s);
                return 0;
            }
            bool do_work = s->inventory_requested;
            s->inventory_requested = false;
            unlock_svc(s);

            if (!do_work) break;
            run_inventory_refresh(s);
        }
    }
}

static void run_search_query(winget_service *s, const char *query, const char *source) {
    char cmd[512];
    if (!winget_build_search_cmdline(query, source, 50, cmd, sizeof cmd)) {
        lock_svc(s);
        s->search_busy = false;
        s->search_completed = true;
        snprintf(s->search_error, sizeof s->search_error, "Invalid search query.");
        s->search_generation++;
        unlock_svc(s);
        return;
    }

    capture_buf buf = { 0 };
    proc_run_result res = run_winget_process(
        s, cmd, &s->active_search_proc,
        search_should_cancel, capture_chunk, &buf);

    if (res.cancelled) {
        free(buf.data);
        return;
    }

    winget_package_list parsed;
    winget_package_list_init(&parsed);
    if (res.started && buf.data) {
        winget_parse_table_output(buf.data, WINGET_PARSE_SEARCH, &parsed);
        if (source && source[0]) {
            for (size_t i = 0; i < parsed.count; ++i) {
                if (!parsed.items[i].source[0]) {
                    snprintf(parsed.items[i].source, sizeof parsed.items[i].source, "%s", source);
                }
            }
        }
    }
    free(buf.data);

    lock_svc(s);
    if (!s->search_requested && !s->shutdown) {
        winget_package_list_free(&s->search_results);
        s->search_results = parsed;
        s->search_busy = false;
        s->search_completed = true;
        if (!res.started) {
            snprintf(s->search_error, sizeof s->search_error, "Could not launch winget search.");
        } else if (res.exit_code != 0 && res.exit_code != 0x8A150014u && parsed.count == 0) {
            winget_format_exit_error((int)res.exit_code, s->search_error, sizeof s->search_error);
        } else {
            s->search_error[0] = '\0';
        }
        s->search_generation++;
    } else {
        winget_package_list_free(&parsed);
    }
    unlock_svc(s);
    notify_wakeup(s);
}

static DWORD WINAPI search_thread_main(LPVOID param) {
    winget_service *s = param;
    for (;;) {
        WaitForSingleObject(s->ev_search, INFINITE);
        for (;;) {
            char query[WINGET_SEARCH_QUERY_MAX] = "";
            char source[WINGET_SOURCE_MAX] = "";
            lock_svc(s);
            if (s->shutdown) {
                unlock_svc(s);
                return 0;
            }
            bool do_work = s->search_requested;
            if (do_work) {
                s->search_requested = false;
                s->search_cancel = false;
                s->search_busy = true;
                s->search_error[0] = '\0';
                snprintf(query, sizeof query, "%s", s->pending_search_query);
                snprintf(source, sizeof source, "%s", s->pending_search_source);
                snprintf(s->active_search_query, sizeof s->active_search_query, "%s", query);
            }
            unlock_svc(s);

            if (!do_work) break;
            run_search_query(s, query, source);
        }
    }
}

static const char *job_verb_label(winget_job_kind kind) {
    switch (kind) {
    case WINGET_JOB_INSTALL: return "Installing";
    case WINGET_JOB_UPGRADE: return "Upgrading";
    case WINGET_JOB_UNINSTALL: return "Uninstalling";
    case WINGET_JOB_PIN: return "Pinning";
    case WINGET_JOB_UNPIN: return "Unpinning";
    default: return "Processing";
    }
}

static const char *job_history_action(winget_job_kind kind) {
    switch (kind) {
    case WINGET_JOB_INSTALL: return "Install app";
    case WINGET_JOB_UPGRADE: return "Update app";
    case WINGET_JOB_UNINSTALL: return "Uninstall app";
    case WINGET_JOB_PIN: return "Pin package";
    case WINGET_JOB_UNPIN: return "Unpin package";
    default: return "WinGet task";
    }
}

static const char *job_history_undo_hint(winget_job_kind kind) {
    switch (kind) {
    case WINGET_JOB_INSTALL: return "Uninstall from Apps page";
    case WINGET_JOB_UNINSTALL: return "Reinstall from Apps -> Discover";
    case WINGET_JOB_PIN: return "Unpin from Apps page";
    case WINGET_JOB_UNPIN: return "Pin again from Apps page";
    default: return "";
    }
}

static DWORD WINAPI queue_thread_main(LPVOID param) {
    winget_service *s = param;
    for (;;) {
        WaitForSingleObject(s->ev_queue, INFINITE);
        bool did_any_success = false;
        for (;;) {
            winget_job job;
            memset(&job, 0, sizeof job);
            bool found = false;

            lock_svc(s);
            if (s->shutdown) {
                unlock_svc(s);
                return 0;
            }
            for (size_t i = 0; i < s->job_count; ++i) {
                if (s->jobs[i].status == WINGET_JOB_QUEUED) {
                    s->jobs[i].status = WINGET_JOB_RUNNING;
                    s->jobs[i].exit_code = 0;
                    s->jobs[i].error[0] = '\0';
                    s->cancel_current_job = false;
                    s->queue_running = true;
                    s->queue_generation++;
                    job = s->jobs[i];
                    found = true;
                    break;
                }
            }
            if (!found) {
                s->queue_running = false;
                s->queue_generation++;
            }
            unlock_svc(s);

            if (!found) break;

            char cmd[1024];
            bool cmd_ok = false;
            if (job.kind == WINGET_JOB_INSTALL) {
                cmd_ok = winget_build_install_cmdline(job.pkg_id, job.source, job.silent, cmd, sizeof cmd);
            } else if (job.kind == WINGET_JOB_UPGRADE) {
                cmd_ok = winget_build_upgrade_cmdline(job.pkg_id, job.source, job.silent, cmd, sizeof cmd);
            } else if (job.kind == WINGET_JOB_UNINSTALL) {
                cmd_ok = winget_build_uninstall_cmdline(job.pkg_id, job.source, job.silent, cmd, sizeof cmd);
            } else if (job.kind == WINGET_JOB_PIN) {
                cmd_ok = winget_build_pin_add_cmdline(job.pkg_id, job.source, true, cmd, sizeof cmd);
            } else if (job.kind == WINGET_JOB_UNPIN) {
                cmd_ok = winget_build_pin_remove_cmdline(job.pkg_id, job.source, cmd, sizeof cmd);
            }

            if (!cmd_ok) {
                output_printf(s, "\x1b[31mError: invalid package arguments for %s (%s)\x1b[0m\n\n",
                              job.name, job.pkg_id);
                lock_svc(s);
                for (size_t i = 0; i < s->job_count; ++i) {
                    if (s->jobs[i].job_id == job.job_id) {
                        s->jobs[i].status = WINGET_JOB_FAILED;
                        snprintf(s->jobs[i].error, sizeof s->jobs[i].error, "Invalid package identifier.");
                        event_push_locked(s, &s->jobs[i]);
                        break;
                    }
                }
                s->queue_generation++;
                unlock_svc(s);
                continue;
            }

            output_printf(s, "\x1b[1;36m==> %s %s (%s)\x1b[0m\n\x1b[2m$ %s\x1b[0m\n",
                          job_verb_label(job.kind), job.name, job.pkg_id, cmd);
            app_log_info("Running winget job #%llu: %s", (unsigned long long)job.job_id, cmd);

            proc_run_result res = run_winget_process(
                s, cmd, &s->active_job_proc,
                job_should_cancel, stream_job_chunk, s);

            winget_job_status final_status = WINGET_JOB_FAILED;
            char err_msg[160] = "";
            if (res.cancelled) {
                final_status = WINGET_JOB_CANCELLED;
                snprintf(err_msg, sizeof err_msg, "Cancelled.");
                output_printf(s, "\n\x1b[33m× Cancelled: %s\x1b[0m\n\n", job.name);
            } else if (!res.started) {
                final_status = WINGET_JOB_FAILED;
                snprintf(err_msg, sizeof err_msg, "Could not launch winget.");
                output_printf(s, "\n\x1b[31m✗ Failed to launch winget (Win32 error %lu)\x1b[0m\n\n",
                              (unsigned long)res.win32_err);
            } else if (res.exit_code == 0 || res.exit_code == ERROR_SUCCESS_REBOOT_REQUIRED) {
                final_status = WINGET_JOB_SUCCEEDED;
                did_any_success = true;
                if (res.exit_code == ERROR_SUCCESS_REBOOT_REQUIRED) {
                    snprintf(err_msg, sizeof err_msg, "Restart required to complete.");
                    output_printf(s, "\n\x1b[32m✓ Completed (restart required): %s\x1b[0m\n\n", job.name);
                } else {
                    output_printf(s, "\n\x1b[32m✓ Completed: %s\x1b[0m\n\n", job.name);
                }
            } else if (res.exit_code == 0x8A15002Bu || res.exit_code == 0x8A15002Cu) {
                /* Already installed / already up to date */
                final_status = WINGET_JOB_SUCCEEDED;
                did_any_success = true;
                snprintf(err_msg, sizeof err_msg, "Already up to date.");
                output_printf(s, "\n\x1b[32m✓ Already up to date: %s\x1b[0m\n\n", job.name);
            } else if (job.kind == WINGET_JOB_PIN && res.exit_code == 0x8A150061u) {
                final_status = WINGET_JOB_SUCCEEDED;
                did_any_success = true;
                snprintf(err_msg, sizeof err_msg, "Already pinned.");
                output_printf(s, "\n\x1b[32m✓ Already pinned: %s\x1b[0m\n\n", job.name);
            } else if (job.kind == WINGET_JOB_UNPIN && res.exit_code == 0x8A150062u) {
                final_status = WINGET_JOB_SUCCEEDED;
                did_any_success = true;
                snprintf(err_msg, sizeof err_msg, "Already unpinned.");
                output_printf(s, "\n\x1b[32m✓ Already unpinned: %s\x1b[0m\n\n", job.name);
            } else {
                final_status = WINGET_JOB_FAILED;
                winget_format_exit_error((int)res.exit_code, err_msg, sizeof err_msg);
                output_printf(s, "\n\x1b[31m✗ Failed: %s — %s\x1b[0m\n\n", job.name, err_msg);
            }

            if (final_status == WINGET_JOB_SUCCEEDED || final_status == WINGET_JOB_FAILED) {
                char hist_detail[256];
                if (final_status == WINGET_JOB_SUCCEEDED) {
                    snprintf(hist_detail, sizeof hist_detail, "%s (%s)", job.name, job.pkg_id);
                } else {
                    snprintf(hist_detail, sizeof hist_detail, "%s (%s) — %s",
                             job.name, job.pkg_id, err_msg[0] ? err_msg : "Failed");
                }
                winkit_history_record("Apps", "apps",
                                      job_history_action(job.kind),
                                      hist_detail,
                                      final_status == WINGET_JOB_SUCCEEDED
                                          ? job_history_undo_hint(job.kind) : "",
                                      final_status == WINGET_JOB_SUCCEEDED);
            }

            bool pin_changed = false;
            lock_svc(s);
            if (final_status == WINGET_JOB_SUCCEEDED &&
                (job.kind == WINGET_JOB_PIN || job.kind == WINGET_JOB_UNPIN)) {
                apply_pin_state_locked(s, job.pkg_id, job.kind == WINGET_JOB_PIN);
                s->inventory_generation++;
                pin_changed = true;
            }
            for (size_t i = 0; i < s->job_count; ++i) {
                if (s->jobs[i].job_id == job.job_id) {
                    s->jobs[i].status = final_status;
                    s->jobs[i].exit_code = (int)res.exit_code;
                    snprintf(s->jobs[i].error, sizeof s->jobs[i].error, "%s", err_msg);
                    event_push_locked(s, &s->jobs[i]);
                    break;
                }
            }
            s->queue_generation++;
            unlock_svc(s);
            if (pin_changed) save_cache_snapshot(s);
            notify_wakeup(s);
        }

        if (did_any_success) {
            lock_svc(s);
            bool alive = !s->shutdown;
            if (alive) s->inventory_requested = true;
            unlock_svc(s);
            if (alive) SetEvent(s->ev_inventory);
        }
    }
}

winget_service *winget_service_create(void) {
    winget_service *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    InitializeCriticalSection(&s->mu);
    winget_package_list_init(&s->installed);
    winget_package_list_init(&s->updates);
    winget_package_list_init(&s->search_results);
    s->next_job_id = 1;

    s->ev_inventory = CreateEventW(NULL, FALSE, FALSE, NULL);
    s->ev_search = CreateEventW(NULL, FALSE, FALSE, NULL);
    s->ev_queue = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!s->ev_inventory || !s->ev_search || !s->ev_queue) {
        winget_service_destroy(s);
        return NULL;
    }

    s->th_inventory = CreateThread(NULL, 0, inventory_thread_main, s, 0, NULL);
    s->th_search = CreateThread(NULL, 0, search_thread_main, s, 0, NULL);
    s->th_queue = CreateThread(NULL, 0, queue_thread_main, s, 0, NULL);
    if (!s->th_inventory || !s->th_search || !s->th_queue) {
        winget_service_destroy(s);
        return NULL;
    }
    return s;
}

void winget_service_destroy(winget_service *svc) {
    if (!svc) return;

    lock_svc(svc);
    svc->shutdown = true;
    svc->wakeup_fn = NULL;
    svc->wakeup_user = NULL;
    svc->cancel_current_job = true;
    svc->search_cancel = true;
    if (svc->active_inv_proc) TerminateProcess(svc->active_inv_proc, 1);
    if (svc->active_search_proc) TerminateProcess(svc->active_search_proc, 1);
    if (svc->active_job_proc) TerminateProcess(svc->active_job_proc, 1);
    unlock_svc(svc);

    if (svc->ev_inventory) SetEvent(svc->ev_inventory);
    if (svc->ev_search) SetEvent(svc->ev_search);
    if (svc->ev_queue) SetEvent(svc->ev_queue);

    HANDLE threads[3];
    DWORD count = 0;
    if (svc->th_inventory) threads[count++] = svc->th_inventory;
    if (svc->th_search) threads[count++] = svc->th_search;
    if (svc->th_queue) threads[count++] = svc->th_queue;
    if (count > 0) {
        WaitForMultipleObjects(count, threads, TRUE, 2000);
    }

    if (svc->th_inventory) CloseHandle(svc->th_inventory);
    if (svc->th_search) CloseHandle(svc->th_search);
    if (svc->th_queue) CloseHandle(svc->th_queue);
    if (svc->ev_inventory) CloseHandle(svc->ev_inventory);
    if (svc->ev_search) CloseHandle(svc->ev_search);
    if (svc->ev_queue) CloseHandle(svc->ev_queue);

    winget_package_list_free(&svc->installed);
    winget_package_list_free(&svc->updates);
    winget_package_list_free(&svc->search_results);
    DeleteCriticalSection(&svc->mu);
    free(svc);
}

void winget_service_set_wakeup(winget_service *svc, winget_wakeup_fn fn, void *user) {
    if (!svc) return;
    lock_svc(svc);
    svc->wakeup_fn = fn;
    svc->wakeup_user = user;
    unlock_svc(svc);
}

void winget_service_set_cache_path(winget_service *svc, const char *path_utf8) {
    if (!svc) return;
    wchar_t wpath[MAX_PATH] = { 0 };
    bool ok = path_utf8 && path_utf8[0] && utf8_to_wide_buf(path_utf8, wpath, MAX_PATH);
    lock_svc(svc);
    if (ok) {
        wcsncpy(svc->cache_path, wpath, MAX_PATH - 1);
        svc->cache_path[MAX_PATH - 1] = L'\0';
        svc->has_cache_path = true;
    } else {
        svc->cache_path[0] = L'\0';
        svc->has_cache_path = false;
    }
    unlock_svc(svc);
}

bool winget_service_load_cache(winget_service *svc) {
    if (!svc) return false;

    wchar_t path[MAX_PATH] = { 0 };
    lock_svc(svc);
    bool have_path = svc->has_cache_path && !svc->shutdown;
    if (have_path) {
        wcsncpy(path, svc->cache_path, MAX_PATH - 1);
    }
    unlock_svc(svc);
    if (!have_path || !path[0]) return false;

    FILE *f = _wfopen(path, L"rb");
    if (!f) return false;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return false;
    }
    long sz = ftell(f);
    if (sz <= 0 || sz > CACHE_FILE_MAX_BYTES) {
        fclose(f);
        return false;
    }
    rewind(f);
    char *buf = malloc((size_t)sz + 1);
    if (!buf) {
        fclose(f);
        return false;
    }
    size_t nread = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[nread] = '\0';

    winget_package_list inst, upd;
    winget_package_list_init(&inst);
    winget_package_list_init(&upd);
    char ver[64] = "";
    uint64_t saved_at = 0;

    bool parsed = winget_inventory_cache_from_json(buf, &inst, &upd, ver, sizeof ver, &saved_at);
    free(buf);
    if (!parsed || inst.count == 0) {
        winget_package_list_free(&inst);
        winget_package_list_free(&upd);
        return false;
    }

    wchar_t exe_path[MAX_PATH] = { 0 };
    bool have_exe = resolve_winget_exe(exe_path, MAX_PATH);

    lock_svc(svc);
    if (!svc->shutdown && !svc->inventory_loaded) {
        winget_package_list_free(&svc->installed);
        winget_package_list_free(&svc->updates);
        svc->installed = inst;
        svc->updates = upd;
        memset(&inst, 0, sizeof inst);
        memset(&upd, 0, sizeof upd);
        if (ver[0] && !svc->winget_version[0]) {
            snprintf(svc->winget_version, sizeof svc->winget_version, "%s", ver);
        }
        if (have_exe) {
            if (!svc->has_winget_exe) {
                wcsncpy(svc->winget_exe, exe_path, MAX_PATH - 1);
                svc->has_winget_exe = true;
            }
            if (svc->availability == WINGET_AVAIL_UNKNOWN ||
                svc->availability == WINGET_AVAIL_CHECKING) {
                svc->availability = WINGET_AVAIL_READY;
            }
        }
        svc->inventory_loaded = true;
        svc->inventory_from_cache = true;
        svc->inventory_preliminary = false;
        svc->inventory_generation++;
    }
    bool loaded = svc->inventory_loaded;
    size_t loaded_inst = svc->installed.count;
    size_t loaded_upd = svc->updates.count;
    unlock_svc(svc);

    winget_package_list_free(&inst);
    winget_package_list_free(&upd);
    if (loaded) {
        app_log_info("Loaded cached WinGet inventory (%zu installed, %zu updates)",
                     loaded_inst, loaded_upd);
        notify_wakeup(svc);
    }
    return loaded;
}

void winget_service_request_refresh(winget_service *svc) {
    if (!svc) return;
    lock_svc(svc);
    if (!svc->shutdown) {
        svc->inventory_requested = true;
        svc->inventory_busy = true;
        if (svc->availability == WINGET_AVAIL_UNKNOWN ||
            svc->availability == WINGET_AVAIL_UNAVAILABLE) {
            svc->availability = WINGET_AVAIL_CHECKING;
        }
    }
    unlock_svc(svc);
    SetEvent(svc->ev_inventory);
}

bool winget_service_request_search(winget_service *svc, const char *query, const char *source) {
    if (!svc || !query) return false;
    while (*query == ' ' || *query == '\t') ++query;
    if (!query[0]) return false;

    lock_svc(svc);
    if (svc->shutdown) {
        unlock_svc(svc);
        return false;
    }
    snprintf(svc->pending_search_query, sizeof svc->pending_search_query, "%s", query);
    snprintf(svc->pending_search_source, sizeof svc->pending_search_source, "%s",
             (source && source[0]) ? source : "");
    svc->search_requested = true;
    svc->search_cancel = true;
    svc->search_busy = true;
    svc->search_error[0] = '\0';
    if (svc->active_search_proc) {
        TerminateProcess(svc->active_search_proc, 1);
    }
    unlock_svc(svc);

    SetEvent(svc->ev_search);
    return true;
}

bool winget_service_enqueue(winget_service *svc, winget_job_kind kind,
                            const char *pkg_id, const char *name,
                            const char *source, bool silent, uint64_t *job_id_out) {
    if (!svc || !winget_is_valid_package_id(pkg_id)) return false;
    if (source && source[0] && !winget_is_valid_source(source)) source = "";

    lock_svc(svc);
    if (svc->shutdown) {
        unlock_svc(svc);
        return false;
    }

    /* Deduplicate against active/queued jobs for the same package ID. */
    for (size_t i = 0; i < svc->job_count; ++i) {
        const winget_job *j = &svc->jobs[i];
        if ((j->status == WINGET_JOB_QUEUED || j->status == WINGET_JOB_RUNNING) &&
            winget_str_eq_ci(j->pkg_id, pkg_id)) {
            unlock_svc(svc);
            return false;
        }
    }

    /* If queue array is full, reclaim the oldest finished job first. */
    if (svc->job_count >= WINGET_MAX_JOBS) {
        size_t evict = WINGET_MAX_JOBS;
        for (size_t i = 0; i < svc->job_count; ++i) {
            if (svc->jobs[i].status != WINGET_JOB_QUEUED &&
                svc->jobs[i].status != WINGET_JOB_RUNNING) {
                evict = i;
                break;
            }
        }
        if (evict >= WINGET_MAX_JOBS) {
            unlock_svc(svc);
            return false;
        }
        memmove(&svc->jobs[evict], &svc->jobs[evict + 1],
                (svc->job_count - evict - 1) * sizeof svc->jobs[0]);
        svc->job_count--;
    }

    winget_job *slot = &svc->jobs[svc->job_count++];
    memset(slot, 0, sizeof *slot);
    slot->job_id = svc->next_job_id++;
    slot->kind = kind;
    slot->status = WINGET_JOB_QUEUED;
    snprintf(slot->pkg_id, sizeof slot->pkg_id, "%s", pkg_id);
    snprintf(slot->name, sizeof slot->name, "%s", (name && name[0]) ? name : pkg_id);
    snprintf(slot->source, sizeof slot->source, "%s", (source && source[0]) ? source : "");
    slot->silent = silent;
    svc->queue_generation++;
    if (job_id_out) *job_id_out = slot->job_id;
    unlock_svc(svc);

    SetEvent(svc->ev_queue);
    return true;
}

bool winget_service_pin_package(winget_service *svc, const char *pkg_id,
                                const char *name, const char *source,
                                bool pin, uint64_t *job_id_out) {
    return winget_service_enqueue(svc, pin ? WINGET_JOB_PIN : WINGET_JOB_UNPIN,
                                  pkg_id, name, source, false, job_id_out);
}

bool winget_service_cancel_current(winget_service *svc) {
    if (!svc) return false;
    bool cancelled = false;
    lock_svc(svc);
    if (svc->queue_running) {
        svc->cancel_current_job = true;
        if (svc->active_job_proc) {
            TerminateProcess(svc->active_job_proc, 1);
        }
        cancelled = true;
    }
    unlock_svc(svc);
    return cancelled;
}

void winget_service_cancel_all(winget_service *svc) {
    if (!svc) return;
    lock_svc(svc);
    svc->cancel_current_job = true;
    if (svc->active_job_proc) {
        TerminateProcess(svc->active_job_proc, 1);
    }
    for (size_t i = 0; i < svc->job_count; ++i) {
        if (svc->jobs[i].status == WINGET_JOB_QUEUED) {
            svc->jobs[i].status = WINGET_JOB_CANCELLED;
            snprintf(svc->jobs[i].error, sizeof svc->jobs[i].error, "Cancelled.");
        }
    }
    svc->queue_generation++;
    unlock_svc(svc);
}

bool winget_service_remove_job(winget_service *svc, uint64_t job_id) {
    if (!svc || job_id == 0) return false;
    bool removed = false;
    lock_svc(svc);
    for (size_t i = 0; i < svc->job_count; ++i) {
        if (svc->jobs[i].job_id == job_id && svc->jobs[i].status != WINGET_JOB_RUNNING) {
            memmove(&svc->jobs[i], &svc->jobs[i + 1],
                    (svc->job_count - i - 1) * sizeof svc->jobs[0]);
            svc->job_count--;
            svc->queue_generation++;
            removed = true;
            break;
        }
    }
    unlock_svc(svc);
    return removed;
}

bool winget_service_retry_job(winget_service *svc, uint64_t job_id) {
    if (!svc || job_id == 0) return false;
    bool retried = false;
    lock_svc(svc);
    for (size_t i = 0; i < svc->job_count; ++i) {
        winget_job *j = &svc->jobs[i];
        if (j->job_id == job_id &&
            (j->status == WINGET_JOB_FAILED || j->status == WINGET_JOB_CANCELLED)) {
            j->status = WINGET_JOB_QUEUED;
            j->exit_code = 0;
            j->error[0] = '\0';
            svc->queue_generation++;
            retried = true;
            break;
        }
    }
    unlock_svc(svc);
    if (retried) SetEvent(svc->ev_queue);
    return retried;
}

void winget_service_clear_finished(winget_service *svc) {
    if (!svc) return;
    lock_svc(svc);
    size_t write = 0;
    for (size_t i = 0; i < svc->job_count; ++i) {
        if (svc->jobs[i].status == WINGET_JOB_QUEUED ||
            svc->jobs[i].status == WINGET_JOB_RUNNING) {
            if (write != i) svc->jobs[write] = svc->jobs[i];
            ++write;
        }
    }
    if (write != svc->job_count) {
        svc->job_count = write;
        svc->queue_generation++;
    }
    unlock_svc(svc);
}

void winget_service_get_status(winget_service *svc, winget_service_status *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (!svc) return;

    lock_svc(svc);
    out->availability = svc->availability;
    snprintf(out->winget_version, sizeof out->winget_version, "%s", svc->winget_version);

    out->inventory_busy = svc->inventory_busy;
    out->inventory_loaded = svc->inventory_loaded;
    out->inventory_from_cache = svc->inventory_from_cache;
    out->inventory_preliminary = svc->inventory_preliminary;
    snprintf(out->inventory_error, sizeof out->inventory_error, "%s", svc->inventory_error);
    out->inventory_generation = svc->inventory_generation;
    out->installed_count = svc->installed.count;
    out->updates_count = svc->updates.count;

    out->search_busy = svc->search_busy;
    out->search_completed = svc->search_completed;
    snprintf(out->search_query, sizeof out->search_query, "%s", svc->active_search_query);
    snprintf(out->search_error, sizeof out->search_error, "%s", svc->search_error);
    out->search_generation = svc->search_generation;
    out->search_count = svc->search_results.count;
    out->search_truncated = svc->search_results.truncated;

    out->queue_running = svc->queue_running;
    out->queue_generation = svc->queue_generation;
    out->job_count = svc->job_count;
    for (size_t i = 0; i < svc->job_count; ++i) {
        switch (svc->jobs[i].status) {
        case WINGET_JOB_QUEUED: out->queued_count++; break;
        case WINGET_JOB_SUCCEEDED: out->succeeded_count++; break;
        case WINGET_JOB_FAILED: out->failed_count++; break;
        default: break;
        }
    }
    out->has_pending_output = svc->output_len > 0;
    unlock_svc(svc);
}

bool winget_service_is_busy(winget_service *svc) {
    if (!svc) return false;
    lock_svc(svc);
    bool busy = svc->inventory_busy || svc->search_busy || svc->queue_running ||
                svc->output_len > 0 || svc->event_count > 0;
    unlock_svc(svc);
    return busy;
}

bool winget_service_copy_installed(winget_service *svc, winget_package_list *dst) {
    if (!svc || !dst) return false;
    lock_svc(svc);
    bool ok = copy_package_list(&svc->installed, dst);
    unlock_svc(svc);
    return ok;
}

bool winget_service_copy_updates(winget_service *svc, winget_package_list *dst) {
    if (!svc || !dst) return false;
    lock_svc(svc);
    bool ok = copy_package_list(&svc->updates, dst);
    unlock_svc(svc);
    return ok;
}

bool winget_service_copy_search(winget_service *svc, winget_package_list *dst, bool *truncated_out) {
    if (!svc || !dst) return false;
    lock_svc(svc);
    bool ok = copy_package_list(&svc->search_results, dst);
    if (truncated_out) *truncated_out = svc->search_results.truncated;
    unlock_svc(svc);
    return ok;
}

size_t winget_service_copy_jobs(winget_service *svc, winget_job *out, size_t cap) {
    if (!svc || !out || cap == 0) return 0;
    lock_svc(svc);
    size_t n = svc->job_count < cap ? svc->job_count : cap;
    if (n > 0) memcpy(out, svc->jobs, n * sizeof *out);
    unlock_svc(svc);
    return n;
}

size_t winget_service_drain_output(winget_service *svc, char *out, size_t cap) {
    if (!svc || !out || cap == 0) return 0;
    lock_svc(svc);
    size_t n = svc->output_len < cap ? svc->output_len : cap;
    if (n > 0) {
        size_t first = OUTPUT_RING_CAP - svc->output_head;
        if (first > n) first = n;
        memcpy(out, svc->output_buf + svc->output_head, first);
        if (n > first) {
            memcpy(out + first, svc->output_buf, n - first);
        }
        svc->output_head = (svc->output_head + n) % OUTPUT_RING_CAP;
        svc->output_len -= n;
    }
    unlock_svc(svc);
    return n;
}

bool winget_service_pop_event(winget_service *svc, winget_job *out) {
    if (!svc || !out) return false;
    bool got = false;
    lock_svc(svc);
    if (svc->event_count > 0) {
        *out = svc->events[svc->event_head];
        svc->event_head = (svc->event_head + 1) % JOB_EVENT_CAP;
        svc->event_count--;
        got = true;
    }
    unlock_svc(svc);
    return got;
}

void winget_format_exit_error(int exit_code, char *out, size_t cap) {
    if (!out || cap == 0) return;
    unsigned int code = (unsigned int)exit_code;
    switch (code) {
    case 0:
        snprintf(out, cap, "Success.");
        break;
    case 0x8A150014u:
        snprintf(out, cap, "Package not found in configured sources.");
        break;
    case 0x8A150011u:
        snprintf(out, cap, "Multiple packages matched; unable to disambiguate.");
        break;
    case 0x8A150010u:
        snprintf(out, cap, "Installer hash verification failed.");
        break;
    case 0x8A150019u:
        snprintf(out, cap, "Package is already installed.");
        break;
    case 0x8A15002Bu:
    case 0x8A15002Cu:
        snprintf(out, cap, "No applicable update found.");
        break;
    case 0x8A15004Cu:
    case 740u:
        snprintf(out, cap, "Administrator privileges required.");
        break;
    case 0x8A150061u:
        snprintf(out, cap, "Package is already pinned.");
        break;
    case 0x8A150062u:
        snprintf(out, cap, "No pin exists for this package.");
        break;
    case 0x8A150063u:
        snprintf(out, cap, "Upgrade blocked by a package pin. Unpin to upgrade.");
        break;
    case 1223u:
    case 1602u:
        snprintf(out, cap, "Operation cancelled by user.");
        break;
    case 1618u:
        snprintf(out, cap, "Another Windows installer is currently in progress.");
        break;
    default:
        snprintf(out, cap, "winget exited with code 0x%08X.", code);
        break;
    }
}
