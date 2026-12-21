#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0600
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif

#include <windows.h>
#include <shellapi.h>

#include "env_service.h"
#include "app_log.h"
#include "platform.h"
#include "winkit_common.h"
#include "winkit_history.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ENV_USER_SUBKEY_W   L"Environment"
#define ENV_SYSTEM_SUBKEY_W L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Environment"

enum {
    ENV_EVENT_CAP = 32,
    ENV_ACTION_CAP = 32,
    ENV_MAX_VALUE_BYTES = 512 * 1024,
    ENV_MAX_IMPORT_FILE_BYTES = 8 * 1024 * 1024,
};

typedef enum {
    ENV_ACT_NONE = 0,
    ENV_ACT_SAVE_PATH,
    ENV_ACT_SET_VAR,
    ENV_ACT_DELETE_VAR,
    ENV_ACT_IMPORT,
    ENV_ACT_BACKUP,
} env_action_kind;

typedef struct {
    env_action_kind kind;
    env_scope scope;
    env_reg_type reg_type;
    char label[160];
    char old_name[ENV_NAME_MAX];
    char name[ENV_NAME_MAX];
    char *raw_value;
    env_path_list path_list;
    env_snapshot snapshot;
    bool apply_user;
    bool apply_system;
} env_action;

struct env_service {
    CRITICAL_SECTION mu;
    bool shutdown;
    bool is_admin;
    char backup_path[4096];
    bool has_backup;
    bool session_backup_saved;

    HANDLE ev_work;
    HANDLE th_worker;

    bool scan_requested;
    bool scan_busy;
    bool loaded;
    uint64_t generation;
    uint64_t path_saved_gen[2];
    char last_error[256];

    env_var_list user_vars;
    env_var_list system_vars;
    env_path_list user_path;
    env_path_list system_path;

    env_action actions[ENV_ACTION_CAP];
    size_t action_head;
    size_t action_count;
    bool action_busy;
    char active_action_label[160];

    env_event events[ENV_EVENT_CAP];
    size_t event_head;
    size_t event_count;
};

/* ---------------- UTF-8 / Wide / Error Helpers ---------------- */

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

static char *wide_to_utf8_alloc(const wchar_t *w) {
    if (!w || !w[0]) {
        char *empty = malloc(1);
        if (empty) empty[0] = '\0';
        return empty;
    }
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    if (n <= 0) return NULL;
    char *out = malloc((size_t)n);
    if (!out) return NULL;
    if (WideCharToMultiByte(CP_UTF8, 0, w, -1, out, n, NULL, NULL) <= 0) {
        free(out);
        return NULL;
    }
    return out;
}

static void wide_to_utf8_buf(const wchar_t *w, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!w || !w[0]) return;
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL);
    if (n <= 0) out[0] = '\0';
    else out[cap - 1] = '\0';
}

static void format_win32_error(DWORD err, char *out, size_t cap) {
    if (!out || cap == 0) return;
    wchar_t wbuf[256] = { 0 };
    DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                             NULL, err, 0, wbuf, (DWORD)(sizeof wbuf / sizeof wbuf[0]), NULL);
    if (n > 0) {
        wide_to_utf8_buf(wbuf, out, cap);
        size_t len = strlen(out);
        while (len > 0 && isspace((unsigned char)out[len - 1])) out[--len] = '\0';
        for (char *p = out; *p; ++p) {
            if (*p == '\r' || *p == '\n') *p = ' ';
        }
        return;
    }
    snprintf(out, cap, "Windows error %lu", (unsigned long)err);
}

static char *expand_wide_to_utf8_alloc(const wchar_t *wraw) {
    if (!wraw || !wraw[0]) {
        char *empty = malloc(1);
        if (empty) empty[0] = '\0';
        return empty;
    }
    DWORD needed = ExpandEnvironmentStringsW(wraw, NULL, 0);
    if (needed == 0 || needed > 65536u) {
        return wide_to_utf8_alloc(wraw);
    }
    wchar_t *wexp = malloc((size_t)needed * sizeof(wchar_t));
    if (!wexp) return wide_to_utf8_alloc(wraw);
    DWORD got = ExpandEnvironmentStringsW(wraw, wexp, needed);
    char *utf8 = (got > 0 && got <= needed) ? wide_to_utf8_alloc(wexp) : wide_to_utf8_alloc(wraw);
    free(wexp);
    return utf8;
}

static bool probe_dir_exists_utf8(const char *expanded_utf8, bool skip_unc) {
    if (!expanded_utf8 || !expanded_utf8[0]) return false;

    const char *s = expanded_utf8;
    while (*s && isspace((unsigned char)*s)) ++s;
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) --len;
    if (len >= 2 && s[0] == '"' && s[len - 1] == '"') {
        ++s;
        len -= 2;
    }
    if (len == 0) return false;
    if (skip_unc && len >= 2 && (s[0] == '\\' || s[0] == '/') && (s[1] == '\\' || s[1] == '/')) {
        return false;
    }

    char clean[ENV_PATH_ENTRY_MAX];
    if (len >= sizeof clean) len = sizeof clean - 1;
    memcpy(clean, s, len);
    clean[len] = '\0';

    wchar_t *wpath = utf8_to_wide_alloc(clean);
    if (!wpath) return false;
    DWORD attrs = GetFileAttributesW(wpath);
    free(wpath);
    return (attrs != INVALID_FILE_ATTRIBUTES) && ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0);
}

static bool file_exists_utf8(const char *path_utf8) {
    if (!path_utf8 || !path_utf8[0]) return false;
    wchar_t *wpath = utf8_to_wide_alloc(path_utf8);
    if (!wpath) return false;
    DWORD attrs = GetFileAttributesW(wpath);
    free(wpath);
    return attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY);
}

static bool write_file_atomic_utf8(const char *path_utf8, const char *content) {
    if (!path_utf8 || !path_utf8[0] || !content) return false;
    wchar_t *wpath = utf8_to_wide_alloc(path_utf8);
    if (!wpath) return false;

    size_t wlen = wcslen(wpath);
    wchar_t *wtmp = malloc((wlen + 8) * sizeof(wchar_t));
    if (!wtmp) {
        free(wpath);
        return false;
    }
    _snwprintf(wtmp, wlen + 8, L"%ls.tmp", wpath);
    wtmp[wlen + 7] = L'\0';

    HANDLE h = CreateFileW(wtmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        free(wtmp);
        free(wpath);
        return false;
    }

    size_t len = strlen(content);
    size_t written_total = 0;
    bool ok = true;
    while (written_total < len) {
        DWORD chunk = (len - written_total > 65536u) ? 65536u : (DWORD)(len - written_total);
        DWORD wrote = 0;
        if (!WriteFile(h, content + written_total, chunk, &wrote, NULL) || wrote != chunk) {
            ok = false;
            break;
        }
        written_total += wrote;
    }
    CloseHandle(h);

    if (!ok) {
        DeleteFileW(wtmp);
        free(wtmp);
        free(wpath);
        return false;
    }

    if (!MoveFileExW(wtmp, wpath, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(wtmp);
        free(wtmp);
        free(wpath);
        return false;
    }

    free(wtmp);
    free(wpath);
    return true;
}

/* ---------------- Public Fast Sync Utilities ---------------- */

void env_service_expand_string(const char *raw_utf8, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!raw_utf8 || !raw_utf8[0]) return;

    wchar_t *wraw = utf8_to_wide_alloc(raw_utf8);
    if (!wraw) {
        snprintf(out, cap, "%s", raw_utf8);
        return;
    }
    char *exp = expand_wide_to_utf8_alloc(wraw);
    free(wraw);
    if (exp) {
        snprintf(out, cap, "%s", exp);
        free(exp);
    } else {
        snprintf(out, cap, "%s", raw_utf8);
    }
}

void env_service_probe_path_entry(env_path_entry *entry) {
    if (!entry) return;
    entry->has_unexpanded_vars = env_value_has_var_ref(entry->raw);
    env_service_expand_string(entry->raw, entry->expanded, sizeof entry->expanded);

    const char *target = entry->expanded[0] ? entry->expanded : entry->raw;
    const char *s = target;
    while (*s && isspace((unsigned char)*s)) ++s;
    if (*s == '"') ++s;
    bool is_unc = (s[0] == '\\' || s[0] == '/') && (s[1] == '\\' || s[1] == '/');
    if (is_unc) {
        /* Avoid stalling the UI thread on unreachable network shares. */
        entry->checked_exists = false;
        entry->exists = false;
        return;
    }
    entry->exists = probe_dir_exists_utf8(target, true);
    entry->checked_exists = true;
}

bool env_service_open_in_explorer(const char *path_utf8) {
    if (!path_utf8 || !path_utf8[0]) return false;
    char expanded[ENV_PATH_ENTRY_MAX];
    env_service_expand_string(path_utf8, expanded, sizeof expanded);
    const char *s = expanded[0] ? expanded : path_utf8;
    while (*s && isspace((unsigned char)*s)) ++s;
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) --len;
    if (len >= 2 && s[0] == '"' && s[len - 1] == '"') {
        ++s;
        len -= 2;
    }
    if (len == 0) return false;
    char clean[ENV_PATH_ENTRY_MAX];
    if (len >= sizeof clean) len = sizeof clean - 1;
    memcpy(clean, s, len);
    clean[len] = '\0';

    wchar_t *wpath = utf8_to_wide_alloc(clean);
    if (!wpath) return false;
    HINSTANCE res = ShellExecuteW(NULL, L"open", wpath, NULL, NULL, SW_SHOWNORMAL);
    free(wpath);
    return (INT_PTR)res > 32;
}

bool env_service_write_utf8_file(const char *path_utf8, const char *content) {
    return write_file_atomic_utf8(path_utf8, content);
}

char *env_service_read_utf8_file(const char *path_utf8) {
    if (!path_utf8 || !path_utf8[0]) return NULL;
    wchar_t *wpath = utf8_to_wide_alloc(path_utf8);
    if (!wpath) return NULL;

    HANDLE h = CreateFileW(wpath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    free(wpath);
    if (h == INVALID_HANDLE_VALUE) return NULL;

    LARGE_INTEGER sz;
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0 || sz.QuadPart > ENV_MAX_IMPORT_FILE_BYTES) {
        CloseHandle(h);
        return NULL;
    }

    size_t size = (size_t)sz.QuadPart;
    char *buf = malloc(size + 1);
    if (!buf) {
        CloseHandle(h);
        return NULL;
    }
    size_t total = 0;
    bool ok = true;
    while (total < size) {
        DWORD chunk = (size - total > 65536u) ? 65536u : (DWORD)(size - total);
        DWORD got = 0;
        if (!ReadFile(h, buf + total, chunk, &got, NULL)) {
            ok = false;
            break;
        }
        if (got == 0) break;
        total += got;
    }
    CloseHandle(h);
    if (!ok) {
        free(buf);
        return NULL;
    }
    buf[total] = '\0';
    return buf;
}

/* ---------------- Registry Read / Write & Broadcast ---------------- */

static HKEY scope_root_key(env_scope scope) {
    return scope == ENV_SCOPE_SYSTEM ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER;
}

static const wchar_t *scope_subkey(env_scope scope) {
    return scope == ENV_SCOPE_SYSTEM ? ENV_SYSTEM_SUBKEY_W : ENV_USER_SUBKEY_W;
}

static int cmp_var_item_ci(const void *pa, const void *pb) {
    const env_var_item *a = (const env_var_item *)pa;
    const env_var_item *b = (const env_var_item *)pb;
    return winkit_str_cmp_ci(a->name, b->name);
}

static bool read_scope_from_registry(env_scope scope, env_var_list *vars_out,
                                     env_path_list *path_out, char *err, size_t err_cap) {
    if (err && err_cap > 0) err[0] = '\0';
    env_var_list_clear(vars_out);
    env_path_list_clear(path_out);
    path_out->reg_type = ENV_TYPE_EXPAND_SZ;
    path_out->present_in_registry = false;

    HKEY hkey = NULL;
    LONG r = RegOpenKeyExW(scope_root_key(scope), scope_subkey(scope), 0, KEY_READ, &hkey);
    if (r != ERROR_SUCCESS) {
        if (scope == ENV_SCOPE_USER && r == ERROR_FILE_NOT_FOUND) {
            return true; /* Empty HKCU\Environment is valid */
        }
        char werr[192] = { 0 };
        format_win32_error((DWORD)r, werr, sizeof werr);
        if (err && err_cap > 0) {
            snprintf(err, err_cap, "Could not read %s environment: %s",
                     env_scope_label(scope), werr);
        }
        return false;
    }

    DWORD val_count = 0, max_name_cch = 0, max_data_cb = 0;
    r = RegQueryInfoKeyW(hkey, NULL, NULL, NULL, NULL, NULL, NULL,
                         &val_count, &max_name_cch, &max_data_cb, NULL, NULL);
    if (r != ERROR_SUCCESS) {
        RegCloseKey(hkey);
        return false;
    }

    DWORD name_cap = (max_name_cch + 4 > 512) ? (max_name_cch + 4) : 512;
    DWORD data_cap = (max_data_cb + 8 > 4096) ? (max_data_cb + 8) : 4096;
    if (data_cap > ENV_MAX_VALUE_BYTES) data_cap = ENV_MAX_VALUE_BYTES;

    wchar_t *wname = malloc((size_t)name_cap * sizeof(wchar_t));
    BYTE *data = malloc((size_t)data_cap + sizeof(wchar_t) * 2);
    if (!wname || !data) {
        free(wname);
        free(data);
        RegCloseKey(hkey);
        return false;
    }

    for (DWORD idx = 0; idx < val_count; ++idx) {
        DWORD nlen = name_cap;
        DWORD dlen = data_cap;
        DWORD type = 0;
        r = RegEnumValueW(hkey, idx, wname, &nlen, NULL, &type, data, &dlen);
        if (r == ERROR_NO_MORE_ITEMS) break;
        if (r == ERROR_MORE_DATA) {
            if (dlen <= ENV_MAX_VALUE_BYTES && dlen > data_cap) {
                BYTE *grown = realloc(data, (size_t)dlen + sizeof(wchar_t) * 2);
                if (grown) {
                    data = grown;
                    data_cap = dlen;
                    nlen = name_cap;
                    r = RegEnumValueW(hkey, idx, wname, &nlen, NULL, &type, data, &dlen);
                }
            }
        }
        if (r != ERROR_SUCCESS) continue;
        if (type != REG_SZ && type != REG_EXPAND_SZ) continue;

        wname[nlen] = L'\0';
        size_t wchars = dlen / sizeof(wchar_t);
        wchar_t *wval = (wchar_t *)data;
        wval[wchars] = L'\0';

        char name_utf8[ENV_NAME_MAX] = { 0 };
        wide_to_utf8_buf(wname, name_utf8, sizeof name_utf8);
        if (!name_utf8[0]) continue;

        char *raw_utf8 = wide_to_utf8_alloc(wval);
        char *exp_utf8 = expand_wide_to_utf8_alloc(wval);
        env_reg_type rtype = (type == REG_EXPAND_SZ) ? ENV_TYPE_EXPAND_SZ : ENV_TYPE_SZ;

        if (raw_utf8) {
            env_var_list_push(vars_out, scope, name_utf8, rtype, raw_utf8,
                              exp_utf8 ? exp_utf8 : raw_utf8);
            if (winkit_str_eq_ci(name_utf8, "Path")) {
                path_out->reg_type = rtype;
                path_out->present_in_registry = true;
                env_path_split(raw_utf8, path_out);
                for (size_t pi = 0; pi < path_out->count; ++pi) {
                    env_path_entry *pe = &path_out->items[pi];
                    env_service_expand_string(pe->raw, pe->expanded, sizeof pe->expanded);
                    const char *probe_target = pe->expanded[0] ? pe->expanded : pe->raw;
                    pe->exists = probe_dir_exists_utf8(probe_target, false);
                    pe->checked_exists = true;
                }
                env_path_list_mark_duplicates(path_out);
            }
        }
        free(raw_utf8);
        free(exp_utf8);
    }

    free(wname);
    free(data);
    RegCloseKey(hkey);

    if (vars_out->count > 1) {
        qsort(vars_out->items, vars_out->count, sizeof(env_var_item), cmp_var_item_ci);
    }
    return true;
}

static bool write_reg_string_value(env_scope scope, const char *name_utf8,
                                   env_reg_type type, const char *val_utf8,
                                   char *err, size_t err_cap) {
    if (err && err_cap > 0) err[0] = '\0';
    wchar_t *wname = utf8_to_wide_alloc(name_utf8);
    wchar_t *wval = utf8_to_wide_alloc(val_utf8 ? val_utf8 : "");
    if (!wname || !wval) {
        free(wname);
        free(wval);
        if (err && err_cap > 0) snprintf(err, err_cap, "UTF-8 conversion failed.");
        return false;
    }

    HKEY hkey = NULL;
    LONG r = 0;
    if (scope == ENV_SCOPE_USER) {
        r = RegCreateKeyExW(HKEY_CURRENT_USER, ENV_USER_SUBKEY_W, 0, NULL,
                            REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, NULL, &hkey, NULL);
    } else {
        r = RegOpenKeyExW(HKEY_LOCAL_MACHINE, ENV_SYSTEM_SUBKEY_W, 0, KEY_SET_VALUE, &hkey);
    }
    if (r != ERROR_SUCCESS) {
        char werr[192] = { 0 };
        format_win32_error((DWORD)r, werr, sizeof werr);
        if (err && err_cap > 0) {
            snprintf(err, err_cap, "Cannot open %s registry key: %s",
                     env_scope_label(scope), werr);
        }
        free(wname);
        free(wval);
        return false;
    }

    DWORD reg_type = (type == ENV_TYPE_EXPAND_SZ) ? REG_EXPAND_SZ : REG_SZ;
    DWORD cb = (DWORD)((wcslen(wval) + 1) * sizeof(wchar_t));
    r = RegSetValueExW(hkey, wname, 0, reg_type, (const BYTE *)wval, cb);
    RegCloseKey(hkey);
    free(wname);
    free(wval);

    if (r != ERROR_SUCCESS) {
        char werr[192] = { 0 };
        format_win32_error((DWORD)r, werr, sizeof werr);
        if (err && err_cap > 0) {
            snprintf(err, err_cap, "Failed to write '%s': %s", name_utf8, werr);
        }
        return false;
    }
    return true;
}

static bool delete_reg_value(env_scope scope, const char *name_utf8,
                             char *err, size_t err_cap) {
    if (err && err_cap > 0) err[0] = '\0';
    wchar_t *wname = utf8_to_wide_alloc(name_utf8);
    if (!wname) {
        if (err && err_cap > 0) snprintf(err, err_cap, "UTF-8 conversion failed.");
        return false;
    }

    HKEY hkey = NULL;
    LONG r = RegOpenKeyExW(scope_root_key(scope), scope_subkey(scope), 0, KEY_SET_VALUE, &hkey);
    if (r != ERROR_SUCCESS) {
        char werr[192] = { 0 };
        format_win32_error((DWORD)r, werr, sizeof werr);
        if (err && err_cap > 0) {
            snprintf(err, err_cap, "Cannot open %s registry key: %s",
                     env_scope_label(scope), werr);
        }
        free(wname);
        return false;
    }

    r = RegDeleteValueW(hkey, wname);
    RegCloseKey(hkey);
    free(wname);

    if (r != ERROR_SUCCESS && r != ERROR_FILE_NOT_FOUND) {
        char werr[192] = { 0 };
        format_win32_error((DWORD)r, werr, sizeof werr);
        if (err && err_cap > 0) {
            snprintf(err, err_cap, "Failed to delete '%s': %s", name_utf8, werr);
        }
        return false;
    }
    return true;
}

static void broadcast_environment_change(void) {
    DWORD_PTR res = 0;
    LRESULT ok = SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0,
                                     (LPARAM)L"Environment",
                                     SMTO_ABORTIFHUNG, 3000, &res);
    if (!ok) {
        app_log_warn("env: WM_SETTINGCHANGE broadcast returned 0 (err=%lu)",
                     (unsigned long)GetLastError());
    } else {
        app_log_info("env: broadcast WM_SETTINGCHANGE (Environment)");
    }
}

/* ---------------- Action & Event Queue Helpers ---------------- */

static void free_action_payload(env_action *act) {
    if (!act) return;
    free(act->raw_value);
    act->raw_value = NULL;
    env_path_list_free(&act->path_list);
    env_snapshot_free(&act->snapshot);
}

static void push_event(env_service *svc, env_event_level level, const char *msg) {
    if (!svc || !msg) return;
    EnterCriticalSection(&svc->mu);
    if (svc->event_count >= ENV_EVENT_CAP) {
        svc->event_head = (svc->event_head + 1) % ENV_EVENT_CAP;
        svc->event_count--;
    }
    size_t idx = (svc->event_head + svc->event_count) % ENV_EVENT_CAP;
    svc->events[idx].level = level;
    snprintf(svc->events[idx].message, sizeof svc->events[idx].message, "%s", msg);
    svc->event_count++;
    LeaveCriticalSection(&svc->mu);
}

static DWORD WINAPI env_worker_proc(LPVOID param);

static void ensure_worker_locked(env_service *svc) {
    if (!svc || svc->shutdown || svc->th_worker) return;
    svc->th_worker = CreateThread(NULL, 0, env_worker_proc, svc, 0, NULL);
}

static bool enqueue_action(env_service *svc, env_action *act) {
    if (!svc || !act) return false;
    EnterCriticalSection(&svc->mu);
    if (svc->shutdown || svc->action_count >= ENV_ACTION_CAP) {
        LeaveCriticalSection(&svc->mu);
        free_action_payload(act);
        return false;
    }
    size_t idx = (svc->action_head + svc->action_count) % ENV_ACTION_CAP;
    svc->actions[idx] = *act;
    svc->action_count++;
    ensure_worker_locked(svc);
    SetEvent(svc->ev_work);
    LeaveCriticalSection(&svc->mu);
    return true;
}

/* ---------------- Backup Snapshot Helper ---------------- */

static bool save_backup_now(env_service *svc, bool explicit_request, char *err, size_t err_cap) {
    if (err && err_cap > 0) err[0] = '\0';
    if (!svc) return false;

    char path[4096] = { 0 };
    bool already_saved = false;
    EnterCriticalSection(&svc->mu);
    snprintf(path, sizeof path, "%s", svc->backup_path);
    already_saved = svc->session_backup_saved;
    LeaveCriticalSection(&svc->mu);

    if (!path[0]) {
        if (err && err_cap > 0) snprintf(err, err_cap, "Backup path is not configured.");
        return false;
    }
    if (!explicit_request && already_saved) {
        return true;
    }

    /* Always snapshot authoritative live registry values before mutating */
    env_var_list uvars, svars;
    env_path_list upath, spath;
    env_var_list_init(&uvars);
    env_var_list_init(&svars);
    env_path_list_init(&upath);
    env_path_list_init(&spath);

    (void)read_scope_from_registry(ENV_SCOPE_USER, &uvars, &upath, NULL, 0);
    (void)read_scope_from_registry(ENV_SCOPE_SYSTEM, &svars, &spath, NULL, 0);

    char *json = env_export_snapshot_json(&uvars, &svars);
    env_var_list_free(&uvars);
    env_var_list_free(&svars);
    env_path_list_free(&upath);
    env_path_list_free(&spath);

    if (!json) {
        if (err && err_cap > 0) snprintf(err, err_cap, "Failed to serialize backup JSON.");
        return false;
    }

    bool ok = write_file_atomic_utf8(path, json);
    free(json);
    if (!ok) {
        if (err && err_cap > 0) snprintf(err, err_cap, "Could not write %s", path);
        app_log_warn("env: failed to write backup snapshot to %s", path);
        return false;
    }

    EnterCriticalSection(&svc->mu);
    svc->has_backup = true;
    svc->session_backup_saved = true;
    LeaveCriticalSection(&svc->mu);
    app_log_info("env: saved environment backup snapshot to %s", path);
    return true;
}

/* ---------------- Worker Execution ---------------- */

static void perform_scan(env_service *svc) {
    env_var_list uvars, svars;
    env_path_list upath, spath;
    env_var_list_init(&uvars);
    env_var_list_init(&svars);
    env_path_list_init(&upath);
    env_path_list_init(&spath);

    char err_u[256] = { 0 };
    char err_s[256] = { 0 };
    bool ok_u = read_scope_from_registry(ENV_SCOPE_USER, &uvars, &upath, err_u, sizeof err_u);
    bool ok_s = read_scope_from_registry(ENV_SCOPE_SYSTEM, &svars, &spath, err_s, sizeof err_s);

    EnterCriticalSection(&svc->mu);
    if (ok_u) {
        env_var_list_free(&svc->user_vars);
        svc->user_vars = uvars;
        env_path_list_free(&svc->user_path);
        svc->user_path = upath;
    } else {
        env_var_list_free(&uvars);
        env_path_list_free(&upath);
    }

    if (ok_s) {
        env_var_list_free(&svc->system_vars);
        svc->system_vars = svars;
        env_path_list_free(&svc->system_path);
        svc->system_path = spath;
    } else {
        env_var_list_free(&svars);
        env_path_list_free(&spath);
    }

    svc->last_error[0] = '\0';
    if (!ok_u) snprintf(svc->last_error, sizeof svc->last_error, "%s", err_u);
    else if (!ok_s) snprintf(svc->last_error, sizeof svc->last_error, "%s", err_s);

    svc->loaded = true;
    svc->scan_busy = false;
    svc->generation++;
    LeaveCriticalSection(&svc->mu);
}

static void find_existing_path_var_name(env_service *svc, env_scope scope,
                                        char *out, size_t cap) {
    snprintf(out, cap, "Path");
    EnterCriticalSection(&svc->mu);
    const env_var_list *list = (scope == ENV_SCOPE_SYSTEM) ? &svc->system_vars : &svc->user_vars;
    const env_var_item *existing = env_var_list_find_const(list, "Path");
    if (existing && existing->name[0]) {
        snprintf(out, cap, "%s", existing->name);
    }
    LeaveCriticalSection(&svc->mu);
}

static void execute_action(env_service *svc, const env_action *act) {
    char err[256] = { 0 };
    char msg[256] = { 0 };

    if (act->kind == ENV_ACT_BACKUP) {
        if (save_backup_now(svc, true, err, sizeof err)) {
            push_event(svc, ENV_EVENT_OK, "Saved environment backup to env-backup.json.");
        } else {
            snprintf(msg, sizeof msg, "Backup failed: %s", err[0] ? err : "unknown error");
            push_event(svc, ENV_EVENT_ERROR, msg);
        }
        return;
    }

    if (act->kind == ENV_ACT_SAVE_PATH) {
        if (act->scope == ENV_SCOPE_SYSTEM && !svc->is_admin) {
            push_event(svc, ENV_EVENT_WARN, "Administrator privileges are required to save System PATH.");
            return;
        }
        size_t joined_len = env_path_joined_length(&act->path_list);
        if (joined_len > ENV_PATH_HARD_LIMIT) {
            push_event(svc, ENV_EVENT_ERROR, "PATH exceeds Windows 32,767-character limit.");
            return;
        }
        (void)save_backup_now(svc, false, NULL, 0);

        char *joined = env_path_join(&act->path_list);
        if (!joined) {
            push_event(svc, ENV_EVENT_ERROR, "Out of memory while joining PATH.");
            return;
        }
        char var_name[ENV_NAME_MAX] = { 0 };
        find_existing_path_var_name(svc, act->scope, var_name, sizeof var_name);
        env_reg_type rtype = env_path_recommended_reg_type(&act->path_list);

        bool ok = write_reg_string_value(act->scope, var_name, rtype, joined, err, sizeof err);
        free(joined);

        char action_title[96];
        char detail[256];
        snprintf(action_title, sizeof action_title, "Update %s PATH", env_scope_short_label(act->scope));
        snprintf(detail, sizeof detail, "%zu entries, %zu chars (%s)",
                 act->path_list.count, joined_len, env_reg_type_label(rtype));

        if (ok) {
            broadcast_environment_change();
            winkit_history_record("Environment", "env", action_title, detail,
                                  "Restore from env-backup.json", true);
            EnterCriticalSection(&svc->mu);
            svc->path_saved_gen[act->scope]++;
            LeaveCriticalSection(&svc->mu);
            snprintf(msg, sizeof msg, "Saved %s PATH (%zu entries) and notified Windows.",
                     env_scope_short_label(act->scope), act->path_list.count);
            push_event(svc, ENV_EVENT_OK, msg);
            perform_scan(svc);
        } else {
            winkit_history_record("Environment", "env", action_title, err, "", false);
            push_event(svc, ENV_EVENT_ERROR, err[0] ? err : "Failed to save PATH.");
        }
        return;
    }

    if (act->kind == ENV_ACT_SET_VAR) {
        if (act->scope == ENV_SCOPE_SYSTEM && !svc->is_admin) {
            push_event(svc, ENV_EVENT_WARN, "Administrator privileges are required to edit System variables.");
            return;
        }
        if (!env_validate_var_name(act->name, err, sizeof err)) {
            push_event(svc, ENV_EVENT_ERROR, err);
            return;
        }
        (void)save_backup_now(svc, false, NULL, 0);

        bool ok = write_reg_string_value(act->scope, act->name, act->reg_type,
                                         act->raw_value ? act->raw_value : "", err, sizeof err);
        bool renamed = false;
        if (ok && act->old_name[0] && !winkit_str_eq_ci(act->old_name, act->name)) {
            renamed = true;
            (void)delete_reg_value(act->scope, act->old_name, NULL, 0);
        }

        char action_title[96];
        char detail[256];
        snprintf(action_title, sizeof action_title, "%s %s Variable",
                 act->old_name[0] ? "Update" : "Add", env_scope_short_label(act->scope));
        if (renamed) {
            snprintf(detail, sizeof detail, "Renamed %s -> %s (%s)",
                     act->old_name, act->name, env_reg_type_label(act->reg_type));
        } else {
            snprintf(detail, sizeof detail, "%s (%s)", act->name, env_reg_type_label(act->reg_type));
        }

        if (ok) {
            broadcast_environment_change();
            winkit_history_record("Environment", "env", action_title, detail,
                                  "Restore from env-backup.json", true);
            if (winkit_str_eq_ci(act->name, "Path") || winkit_str_eq_ci(act->old_name, "Path")) {
                EnterCriticalSection(&svc->mu);
                svc->path_saved_gen[act->scope]++;
                LeaveCriticalSection(&svc->mu);
            }
            snprintf(msg, sizeof msg, "Saved %s variable '%s'.",
                     env_scope_short_label(act->scope), act->name);
            push_event(svc, ENV_EVENT_OK, msg);
            perform_scan(svc);
        } else {
            winkit_history_record("Environment", "env", action_title, err, "", false);
            push_event(svc, ENV_EVENT_ERROR, err[0] ? err : "Failed to save variable.");
        }
        return;
    }

    if (act->kind == ENV_ACT_DELETE_VAR) {
        if (act->scope == ENV_SCOPE_SYSTEM && !svc->is_admin) {
            push_event(svc, ENV_EVENT_WARN, "Administrator privileges are required to delete System variables.");
            return;
        }
        (void)save_backup_now(svc, false, NULL, 0);

        bool ok = delete_reg_value(act->scope, act->name, err, sizeof err);
        char action_title[96];
        snprintf(action_title, sizeof action_title, "Delete %s Variable", env_scope_short_label(act->scope));

        if (ok) {
            broadcast_environment_change();
            winkit_history_record("Environment", "env", action_title, act->name,
                                  "Restore from env-backup.json", true);
            if (winkit_str_eq_ci(act->name, "Path")) {
                EnterCriticalSection(&svc->mu);
                svc->path_saved_gen[act->scope]++;
                LeaveCriticalSection(&svc->mu);
            }
            snprintf(msg, sizeof msg, "Deleted %s variable '%s'.",
                     env_scope_short_label(act->scope), act->name);
            push_event(svc, ENV_EVENT_OK, msg);
            perform_scan(svc);
        } else {
            winkit_history_record("Environment", "env", action_title, err, "", false);
            push_event(svc, ENV_EVENT_ERROR, err[0] ? err : "Failed to delete variable.");
        }
        return;
    }

    if (act->kind == ENV_ACT_IMPORT) {
        bool do_user = act->apply_user;
        bool do_sys = act->apply_system && svc->is_admin;
        if (!do_user && !do_sys) {
            push_event(svc, ENV_EVENT_WARN,
                       act->apply_system ? "Administrator privileges required for System variables."
                                         : "No scopes selected for import.");
            return;
        }
        (void)save_backup_now(svc, false, NULL, 0);

        size_t applied_u = 0, applied_s = 0, skipped = 0, failed = 0;
        bool touched_user_path = false, touched_sys_path = false;

        env_var_list cur_u, cur_s;
        env_path_list tmp_up, tmp_sp;
        env_var_list_init(&cur_u);
        env_var_list_init(&cur_s);
        env_path_list_init(&tmp_up);
        env_path_list_init(&tmp_sp);
        if (do_user) (void)read_scope_from_registry(ENV_SCOPE_USER, &cur_u, &tmp_up, NULL, 0);
        if (do_sys)  (void)read_scope_from_registry(ENV_SCOPE_SYSTEM, &cur_s, &tmp_sp, NULL, 0);
        env_path_list_free(&tmp_up);
        env_path_list_free(&tmp_sp);

        if (do_user) {
            for (size_t i = 0; i < act->snapshot.user_vars.count; ++i) {
                const env_var_item *v = &act->snapshot.user_vars.items[i];
                const char *val = v->raw_value ? v->raw_value : "";
                const env_var_item *cur = env_var_list_find_const(&cur_u, v->name);
                if (cur && cur->type == v->type &&
                    strcmp(cur->raw_value ? cur->raw_value : "", val) == 0) {
                    skipped++;
                    continue;
                }
                if (write_reg_string_value(ENV_SCOPE_USER, v->name, v->type, val, NULL, 0)) {
                    applied_u++;
                    if (winkit_str_eq_ci(v->name, "Path")) touched_user_path = true;
                } else {
                    failed++;
                }
            }
        }
        if (do_sys) {
            for (size_t i = 0; i < act->snapshot.system_vars.count; ++i) {
                const env_var_item *v = &act->snapshot.system_vars.items[i];
                const char *val = v->raw_value ? v->raw_value : "";
                const env_var_item *cur = env_var_list_find_const(&cur_s, v->name);
                if (cur && cur->type == v->type &&
                    strcmp(cur->raw_value ? cur->raw_value : "", val) == 0) {
                    skipped++;
                    continue;
                }
                if (write_reg_string_value(ENV_SCOPE_SYSTEM, v->name, v->type, val, NULL, 0)) {
                    applied_s++;
                    if (winkit_str_eq_ci(v->name, "Path")) touched_sys_path = true;
                } else {
                    failed++;
                }
            }
        }
        env_var_list_free(&cur_u);
        env_var_list_free(&cur_s);
        (void)skipped;

        if (applied_u + applied_s > 0) {
            broadcast_environment_change();
            EnterCriticalSection(&svc->mu);
            if (touched_user_path) svc->path_saved_gen[ENV_SCOPE_USER]++;
            if (touched_sys_path) svc->path_saved_gen[ENV_SCOPE_SYSTEM]++;
            LeaveCriticalSection(&svc->mu);
        }

        char detail[256];
        snprintf(detail, sizeof detail, "Applied %zu user, %zu system variable(s)%s",
                 applied_u, applied_s, failed ? " (some failed)" : "");
        winkit_history_record("Environment", "env", "Import Environment Snapshot", detail,
                              "Restore from env-backup.json", failed == 0);

        if (failed == 0) {
            snprintf(msg, sizeof msg, "Imported %zu user and %zu system variable(s).",
                     applied_u, applied_s);
            push_event(svc, ENV_EVENT_OK, msg);
        } else {
            snprintf(msg, sizeof msg, "Imported %zu variable(s), %zu failed.",
                     applied_u + applied_s, failed);
            push_event(svc, ENV_EVENT_WARN, msg);
        }
        perform_scan(svc);
        return;
    }
}

static DWORD WINAPI env_worker_proc(LPVOID param) {
    env_service *svc = (env_service *)param;
    for (;;) {
        WaitForSingleObject(svc->ev_work, 500);

        for (;;) {
            bool do_scan = false;
            bool has_act = false;
            env_action act;
            memset(&act, 0, sizeof act);

            EnterCriticalSection(&svc->mu);
            if (svc->shutdown) {
                LeaveCriticalSection(&svc->mu);
                return 0;
            }
            if (svc->action_count > 0) {
                act = svc->actions[svc->action_head];
                svc->action_head = (svc->action_head + 1) % ENV_ACTION_CAP;
                svc->action_count--;
                svc->action_busy = true;
                snprintf(svc->active_action_label, sizeof svc->active_action_label,
                         "%s", act.label);
                has_act = true;
            } else if (svc->scan_requested) {
                svc->scan_requested = false;
                svc->scan_busy = true;
                do_scan = true;
            }
            LeaveCriticalSection(&svc->mu);

            if (has_act) {
                execute_action(svc, &act);
                free_action_payload(&act);
                EnterCriticalSection(&svc->mu);
                svc->action_busy = false;
                svc->active_action_label[0] = '\0';
                LeaveCriticalSection(&svc->mu);
                continue;
            }
            if (do_scan) {
                perform_scan(svc);
                continue;
            }
            break;
        }
    }
}

/* ---------------- Public Lifecycle & API ---------------- */

env_service *env_service_create(const char *settings_dir) {
    env_service *svc = calloc(1, sizeof *svc);
    if (!svc) return NULL;

    InitializeCriticalSection(&svc->mu);
    svc->is_admin = app_is_process_elevated();
    env_var_list_init(&svc->user_vars);
    env_var_list_init(&svc->system_vars);
    env_path_list_init(&svc->user_path);
    env_path_list_init(&svc->system_path);

    if (settings_dir && settings_dir[0]) {
        size_t len = strlen(settings_dir);
        const char *sep = (len > 0 && (settings_dir[len - 1] == '\\' || settings_dir[len - 1] == '/'))
                              ? ""
                              : "\\";
        snprintf(svc->backup_path, sizeof svc->backup_path, "%s%senv-backup.json", settings_dir, sep);
        svc->has_backup = file_exists_utf8(svc->backup_path);
    }

    svc->ev_work = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!svc->ev_work) {
        DeleteCriticalSection(&svc->mu);
        free(svc);
        return NULL;
    }
    return svc;
}

void env_service_destroy(env_service *svc) {
    if (!svc) return;
    EnterCriticalSection(&svc->mu);
    svc->shutdown = true;
    HANDLE th = svc->th_worker;
    svc->th_worker = NULL;
    SetEvent(svc->ev_work);
    LeaveCriticalSection(&svc->mu);

    if (th) {
        WaitForSingleObject(th, 5000);
        CloseHandle(th);
    }

    while (svc->action_count > 0) {
        free_action_payload(&svc->actions[svc->action_head]);
        svc->action_head = (svc->action_head + 1) % ENV_ACTION_CAP;
        svc->action_count--;
    }

    env_var_list_free(&svc->user_vars);
    env_var_list_free(&svc->system_vars);
    env_path_list_free(&svc->user_path);
    env_path_list_free(&svc->system_path);

    if (svc->ev_work) CloseHandle(svc->ev_work);
    DeleteCriticalSection(&svc->mu);
    free(svc);
}

void env_service_get_status(env_service *svc, env_service_status *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (!svc) return;

    EnterCriticalSection(&svc->mu);
    out->is_admin = svc->is_admin;
    out->scan_busy = svc->scan_busy || svc->scan_requested;
    out->loaded = svc->loaded;
    out->action_busy = svc->action_busy;
    out->queued_actions = svc->action_count;
    snprintf(out->active_action_label, sizeof out->active_action_label, "%s",
             svc->active_action_label);
    snprintf(out->last_error, sizeof out->last_error, "%s", svc->last_error);
    out->generation = svc->generation;
    out->path_saved_gen[0] = svc->path_saved_gen[0];
    out->path_saved_gen[1] = svc->path_saved_gen[1];
    out->has_backup = svc->has_backup;
    out->session_backup_saved = svc->session_backup_saved;
    snprintf(out->backup_path, sizeof out->backup_path, "%s", svc->backup_path);
    LeaveCriticalSection(&svc->mu);
}

bool env_service_is_busy(env_service *svc) {
    if (!svc) return false;
    EnterCriticalSection(&svc->mu);
    bool busy = svc->scan_busy || svc->scan_requested ||
                svc->action_busy || svc->action_count > 0;
    LeaveCriticalSection(&svc->mu);
    return busy;
}

void env_service_request_scan(env_service *svc) {
    if (!svc) return;
    EnterCriticalSection(&svc->mu);
    if (!svc->shutdown) {
        svc->scan_requested = true;
        ensure_worker_locked(svc);
        SetEvent(svc->ev_work);
    }
    LeaveCriticalSection(&svc->mu);
}

bool env_service_save_path(env_service *svc, env_scope scope, const env_path_list *path_list) {
    if (!svc || !path_list) return false;
    env_action act;
    memset(&act, 0, sizeof act);
    act.kind = ENV_ACT_SAVE_PATH;
    act.scope = scope;
    env_path_list_init(&act.path_list);
    env_snapshot_init(&act.snapshot);
    snprintf(act.label, sizeof act.label, "Saving %s PATH", env_scope_short_label(scope));
    if (!env_path_list_copy(path_list, &act.path_list)) {
        free_action_payload(&act);
        return false;
    }
    return enqueue_action(svc, &act);
}

bool env_service_set_var(env_service *svc, env_scope scope, const char *old_name,
                         const char *name, env_reg_type type, const char *raw_value) {
    if (!svc || !name || !name[0]) return false;
    env_action act;
    memset(&act, 0, sizeof act);
    act.kind = ENV_ACT_SET_VAR;
    act.scope = scope;
    act.reg_type = type;
    env_path_list_init(&act.path_list);
    env_snapshot_init(&act.snapshot);
    if (old_name && old_name[0]) {
        snprintf(act.old_name, sizeof act.old_name, "%s", old_name);
    }
    snprintf(act.name, sizeof act.name, "%s", name);
    snprintf(act.label, sizeof act.label, "Saving %s variable '%s'",
             env_scope_short_label(scope), name);

    const char *v = raw_value ? raw_value : "";
    size_t vlen = strlen(v);
    act.raw_value = malloc(vlen + 1);
    if (!act.raw_value) {
        free_action_payload(&act);
        return false;
    }
    memcpy(act.raw_value, v, vlen + 1);
    return enqueue_action(svc, &act);
}

bool env_service_delete_var(env_service *svc, env_scope scope, const char *name) {
    if (!svc || !name || !name[0]) return false;
    env_action act;
    memset(&act, 0, sizeof act);
    act.kind = ENV_ACT_DELETE_VAR;
    act.scope = scope;
    env_path_list_init(&act.path_list);
    env_snapshot_init(&act.snapshot);
    snprintf(act.name, sizeof act.name, "%s", name);
    snprintf(act.label, sizeof act.label, "Deleting %s variable '%s'",
             env_scope_short_label(scope), name);
    return enqueue_action(svc, &act);
}

bool env_service_import_snapshot(env_service *svc, const env_snapshot *snap,
                                 bool apply_user, bool apply_system) {
    if (!svc || !snap) return false;
    env_action act;
    memset(&act, 0, sizeof act);
    act.kind = ENV_ACT_IMPORT;
    env_path_list_init(&act.path_list);
    env_snapshot_init(&act.snapshot);
    act.apply_user = apply_user;
    act.apply_system = apply_system;
    snprintf(act.label, sizeof act.label, "Importing environment snapshot");

    if (!env_var_list_copy(&snap->user_vars, &act.snapshot.user_vars) ||
        !env_var_list_copy(&snap->system_vars, &act.snapshot.system_vars)) {
        free_action_payload(&act);
        return false;
    }
    return enqueue_action(svc, &act);
}

bool env_service_request_backup(env_service *svc) {
    if (!svc) return false;
    env_action act;
    memset(&act, 0, sizeof act);
    act.kind = ENV_ACT_BACKUP;
    env_path_list_init(&act.path_list);
    env_snapshot_init(&act.snapshot);
    snprintf(act.label, sizeof act.label, "Backing up environment variables");
    return enqueue_action(svc, &act);
}

bool env_service_copy_snapshot(env_service *svc,
                               env_var_list *user_vars,
                               env_var_list *system_vars,
                               env_path_list *user_path,
                               env_path_list *system_path) {
    if (!svc) return false;
    bool ok = true;
    EnterCriticalSection(&svc->mu);
    if (user_vars && !env_var_list_copy(&svc->user_vars, user_vars)) ok = false;
    if (ok && system_vars && !env_var_list_copy(&svc->system_vars, system_vars)) ok = false;
    if (ok && user_path && !env_path_list_copy(&svc->user_path, user_path)) ok = false;
    if (ok && system_path && !env_path_list_copy(&svc->system_path, system_path)) ok = false;
    LeaveCriticalSection(&svc->mu);
    return ok;
}

bool env_service_pop_event(env_service *svc, env_event *out) {
    if (!svc || !out) return false;
    EnterCriticalSection(&svc->mu);
    if (svc->event_count == 0) {
        LeaveCriticalSection(&svc->mu);
        return false;
    }
    *out = svc->events[svc->event_head];
    svc->event_head = (svc->event_head + 1) % ENV_EVENT_CAP;
    svc->event_count--;
    LeaveCriticalSection(&svc->mu);
    return true;
}
