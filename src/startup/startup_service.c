#define COBJMACROS
#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0600
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif

#include <windows.h>
#include <oleauto.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <psapi.h>
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable: 4201)
#endif
#include <taskschd.h>
#ifdef _MSC_VER
#pragma warning(pop)
#endif
#include <winver.h>

#include "startup_service.h"
#include "app_log.h"
#include "platform.h"
#include "winkit_common.h"
#include "winkit_history.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    STARTUP_EVENT_CAP = 32,
    STARTUP_ACTION_CAP = 32,
    STARTUP_VER_CACHE_INIT_CAP = 1024,
    STARTUP_MAX_TASKS = 4096,
    STARTUP_MAX_TASK_DEPTH = 16,
};

typedef enum {
    ACT_NONE = 0,
    ACT_TOGGLE_STARTUP,
    ACT_ADD_STARTUP,
    ACT_DELETE_STARTUP,
    ACT_TASK_ENABLE,
    ACT_TASK_RUN,
    ACT_TASK_STOP,
    ACT_TASK_DELETE,
    ACT_SVC_START,
    ACT_SVC_STOP,
    ACT_SVC_RESTART,
    ACT_SVC_SET_START_TYPE,
    ACT_PROC_KILL,
    ACT_PROC_KILL_TREE,
    ACT_PROC_SET_PRIORITY,
    ACT_PROC_SET_AFFINITY,
} startup_action_kind;

typedef struct {
    startup_action_kind kind;
    char label[160];
    char name[260];
    char display_name[256];
    char location[384];
    char full_path[512];
    char command[1024];
    startup_source source;
    win_service_start_type start_type;
    uint32_t pid;
    uint32_t priority_class;
    uint64_t affinity_mask;
    bool flag;
} startup_action;

typedef struct {
    bool occupied;
    uint64_t hash;
    char path_lower[512];
    char company[160];
    char description[256];
    bool exists;
    bool sig_checked;
    winkit_sig_status sig_status;
    char sig_signer[128];
} ver_cache_entry;

typedef struct {
    ver_cache_entry *entries;
    size_t count;
    size_t cap;
} ver_cache;

typedef struct {
    uint32_t pid;
    uint64_t create_100ns;
    uint64_t cpu_100ns;
    float last_pct;
    bool has_last_pct;
} proc_cpu_entry;

typedef struct {
    bool has_baseline;
    uint64_t prev_sys_idle;
    uint64_t prev_sys_kernel;
    uint64_t prev_sys_user;
    proc_cpu_entry *entries;
    size_t count;
    size_t cap;
} proc_cpu_tracker;

struct startup_service {
    CRITICAL_SECTION mu;
    bool shutdown;
    bool is_admin;

    HANDLE ev_work;
    HANDLE th_worker;

    bool scan_startup_req;
    bool scan_tasks_req;
    bool scan_services_req;
    bool scan_processes_req;

    bool startup_busy;
    bool startup_loaded;
    uint64_t startup_gen;
    char startup_error[256];

    bool tasks_busy;
    bool tasks_loaded;
    uint64_t tasks_gen;
    char tasks_error[256];

    bool services_busy;
    bool services_loaded;
    uint64_t services_gen;
    char services_error[256];

    bool processes_busy;
    bool processes_loaded;
    uint64_t processes_gen;
    char processes_error[256];
    float total_cpu_percent;
    bool has_cpu_sample;
    uint64_t system_affinity_mask;
    uint32_t logical_cpu_count;

    startup_item_list startups;
    sched_task_list tasks;
    win_service_list services;
    win_process_list processes;

    startup_action actions[STARTUP_ACTION_CAP];
    size_t action_head;
    size_t action_count;
    bool action_busy;
    char active_action_label[160];

    startup_event events[STARTUP_EVENT_CAP];
    size_t event_head;
    size_t event_count;
};

/* ---------------- UTF-8 / Wide Helpers ---------------- */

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

static void bstr_to_utf8(BSTR b, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!b) return;
    wide_to_utf8((const wchar_t *)b, out, cap);
}

static void trim_inplace(char *s) {
    if (!s) return;
    char *p = s;
    while (*p && isspace((unsigned char)*p)) ++p;
    if (p != s) memmove(s, p, strlen(p) + 1);
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) s[--len] = '\0';
}

static void format_win32_error(DWORD err, char *out, size_t cap) {
    if (!out || cap == 0) return;
    wchar_t wbuf[256] = { 0 };
    DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                             NULL, err, 0, wbuf, (DWORD)(sizeof wbuf / sizeof wbuf[0]), NULL);
    if (n > 0) {
        wide_to_utf8(wbuf, out, cap);
        trim_inplace(out);
        for (char *p = out; *p; ++p) {
            if (*p == '\r' || *p == '\n') *p = ' ';
        }
        return;
    }
    snprintf(out, cap, "Windows error %lu", (unsigned long)err);
}

static void push_event(startup_service *svc, startup_event_level level, const char *msg) {
    if (!svc || !msg) return;
    EnterCriticalSection(&svc->mu);
    if (svc->event_count >= STARTUP_EVENT_CAP) {
        svc->event_head = (svc->event_head + 1) % STARTUP_EVENT_CAP;
        svc->event_count--;
    }
    size_t idx = (svc->event_head + svc->event_count) % STARTUP_EVENT_CAP;
    svc->events[idx].level = level;
    snprintf(svc->events[idx].message, sizeof svc->events[idx].message, "%s", msg);
    svc->event_count++;
    LeaveCriticalSection(&svc->mu);
}

/* ---------------- File Path Resolution, Version Info & Signature Cache ---------------- */

static uint64_t fnv1a_hash_str(const char *s) {
    uint64_t h = 14695981039346656037ULL;
    for (const unsigned char *p = (const unsigned char *)s; *p; ++p) {
        h ^= (uint64_t)(*p);
        h *= 1099511628211ULL;
    }
    return h ? h : 1ULL;
}

static void normalize_cache_path(const char *in, char *out, size_t cap) {
    if (!out || cap == 0) return;
    size_t i = 0;
    if (in) {
        for (; in[i] && i + 1 < cap; ++i) {
            char ch = (char)tolower((unsigned char)in[i]);
            if (ch == '/') ch = '\\';
            out[i] = ch;
        }
    }
    out[i] = '\0';
}

static void ver_cache_init(ver_cache *c) {
    c->entries = calloc(STARTUP_VER_CACHE_INIT_CAP, sizeof(ver_cache_entry));
    c->count = 0;
    c->cap = c->entries ? STARTUP_VER_CACHE_INIT_CAP : 0;
}

static void ver_cache_free(ver_cache *c) {
    free(c->entries);
    c->entries = NULL;
    c->count = 0;
    c->cap = 0;
}

static bool ver_cache_grow(ver_cache *c) {
    if (!c) return false;
    size_t next_cap = c->cap ? (c->cap * 2) : STARTUP_VER_CACHE_INIT_CAP;
    ver_cache_entry *next = calloc(next_cap, sizeof(ver_cache_entry));
    if (!next) return false;
    size_t mask = next_cap - 1;
    for (size_t i = 0; i < c->cap; ++i) {
        if (!c->entries[i].occupied) continue;
        size_t idx = (size_t)(c->entries[i].hash & mask);
        while (next[idx].occupied) {
            idx = (idx + 1) & mask;
        }
        next[idx] = c->entries[i];
    }
    free(c->entries);
    c->entries = next;
    c->cap = next_cap;
    return true;
}

static ver_cache_entry *ver_cache_find(ver_cache *c, const char *lower, uint64_t h) {
    if (!c || !c->entries || c->cap == 0) return NULL;
    size_t mask = c->cap - 1;
    size_t idx = (size_t)(h & mask);
    for (size_t step = 0; step < c->cap; ++step) {
        ver_cache_entry *e = &c->entries[idx];
        if (!e->occupied) return NULL;
        if (e->hash == h && strcmp(e->path_lower, lower) == 0) return e;
        idx = (idx + 1) & mask;
    }
    return NULL;
}

static ver_cache_entry *ver_cache_insert(ver_cache *c, const ver_cache_entry *src) {
    if (!c || !src) return NULL;
    if (c->cap == 0 || (c->count + 1) * 2 >= c->cap) {
        if (!ver_cache_grow(c)) return NULL;
    }
    size_t mask = c->cap - 1;
    size_t idx = (size_t)(src->hash & mask);
    while (c->entries[idx].occupied) {
        if (c->entries[idx].hash == src->hash &&
            strcmp(c->entries[idx].path_lower, src->path_lower) == 0) {
            c->entries[idx] = *src;
            return &c->entries[idx];
        }
        idx = (idx + 1) & mask;
    }
    c->entries[idx] = *src;
    c->entries[idx].occupied = true;
    c->count++;
    return &c->entries[idx];
}

static void query_file_version_info(const wchar_t *wpath, char *company_out, size_t company_cap,
                                    char *desc_out, size_t desc_cap) {
    if (company_out && company_cap) company_out[0] = '\0';
    if (desc_out && desc_cap) desc_out[0] = '\0';
    if (!wpath || !wpath[0]) return;

    DWORD handle = 0;
    DWORD sz = GetFileVersionInfoSizeW(wpath, &handle);
    if (sz == 0 || sz > 2 * 1024 * 1024) return;

    void *buf = malloc(sz);
    if (!buf) return;
    if (!GetFileVersionInfoW(wpath, 0, sz, buf)) {
        free(buf);
        return;
    }

    struct { WORD lang; WORD codepage; } *trans = NULL;
    UINT trans_len = 0;
    WORD lang = 0x0409, cp = 0x04B0;
    if (VerQueryValueW(buf, L"\\VarFileInfo\\Translation", (LPVOID *)&trans, &trans_len) &&
        trans && trans_len >= sizeof(*trans)) {
        lang = trans[0].lang;
        cp = trans[0].codepage;
    }

    const WORD langs[2][2] = { { lang, cp }, { 0x0409, 0x04B0 } };
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (company_out && company_cap && !company_out[0]) {
            wchar_t q[128];
            swprintf(q, sizeof q / sizeof q[0], L"\\StringFileInfo\\%04x%04x\\CompanyName",
                     langs[attempt][0], langs[attempt][1]);
            wchar_t *val = NULL;
            UINT vlen = 0;
            if (VerQueryValueW(buf, q, (LPVOID *)&val, &vlen) && val && vlen > 0) {
                wide_to_utf8(val, company_out, company_cap);
                trim_inplace(company_out);
            }
        }
        if (desc_out && desc_cap && !desc_out[0]) {
            wchar_t q[128];
            swprintf(q, sizeof q / sizeof q[0], L"\\StringFileInfo\\%04x%04x\\FileDescription",
                     langs[attempt][0], langs[attempt][1]);
            wchar_t *val = NULL;
            UINT vlen = 0;
            if (VerQueryValueW(buf, q, (LPVOID *)&val, &vlen) && val && vlen > 0) {
                wide_to_utf8(val, desc_out, desc_cap);
                trim_inplace(desc_out);
            }
        }
        if ((!company_out || company_out[0]) && (!desc_out || desc_out[0])) break;
    }

    free(buf);
}

static bool resolve_executable_path(const char *raw_exe, char *resolved_out, size_t resolved_cap,
                                    bool *exists_out) {
    if (resolved_out && resolved_cap) resolved_out[0] = '\0';
    if (exists_out) *exists_out = false;
    if (!raw_exe || !raw_exe[0]) return false;

    wchar_t *wraw = utf8_to_wide_alloc(raw_exe);
    if (!wraw) return false;

    wchar_t expanded[1024] = { 0 };
    DWORD n = ExpandEnvironmentStringsW(wraw, expanded, (DWORD)(sizeof expanded / sizeof expanded[0]));
    free(wraw);
    if (n == 0 || n >= sizeof expanded / sizeof expanded[0]) return false;

    /* Handle \SystemRoot\ prefix used by some service ImagePaths */
    wchar_t normalized[1024] = { 0 };
    if (_wcsnicmp(expanded, L"\\SystemRoot\\", 12) == 0) {
        wchar_t win_dir[512] = { 0 };
        if (GetWindowsDirectoryW(win_dir, (DWORD)(sizeof win_dir / sizeof win_dir[0])) > 0) {
            swprintf(normalized, sizeof normalized / sizeof normalized[0], L"%ls\\%ls",
                     win_dir, expanded + 12);
        } else {
            wcsncpy(normalized, expanded, (sizeof normalized / sizeof normalized[0]) - 1);
        }
    } else if (_wcsnicmp(expanded, L"System32\\", 9) == 0) {
        wchar_t win_dir[512] = { 0 };
        if (GetWindowsDirectoryW(win_dir, (DWORD)(sizeof win_dir / sizeof win_dir[0])) > 0) {
            swprintf(normalized, sizeof normalized / sizeof normalized[0], L"%ls\\%ls",
                     win_dir, expanded);
        } else {
            wcsncpy(normalized, expanded, (sizeof normalized / sizeof normalized[0]) - 1);
        }
    } else {
        wcsncpy(normalized, expanded, (sizeof normalized / sizeof normalized[0]) - 1);
    }

    DWORD attrs = GetFileAttributesW(normalized);
    if (attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY)) {
        wide_to_utf8(normalized, resolved_out, resolved_cap);
        if (exists_out) *exists_out = true;
        return true;
    }

    /* If bare filename (e.g. "ctfmon.exe", "svchost.exe"), resolve via SearchPathW */
    if (!wcschr(normalized, L'\\') && !wcschr(normalized, L'/')) {
        wchar_t found[1024] = { 0 };
        DWORD sn = SearchPathW(NULL, normalized, L".exe",
                               (DWORD)(sizeof found / sizeof found[0]), found, NULL);
        if (sn > 0 && sn < sizeof found / sizeof found[0]) {
            wide_to_utf8(found, resolved_out, resolved_cap);
            if (exists_out) *exists_out = true;
            return true;
        }
    }

    /* Keep expanded path even if missing so user can inspect it */
    wide_to_utf8(normalized, resolved_out, resolved_cap);
    if (exists_out) *exists_out = false;
    return true;
}

static void ver_cache_lookup(ver_cache *c, const char *resolved_path, bool skip_sys32_version,
                             bool verify_sig,
                             char *company_out, size_t company_cap,
                             char *desc_out, size_t desc_cap, bool *exists_out,
                             winkit_sig_status *sig_status_out,
                             char *sig_signer_out, size_t sig_signer_cap) {
    if (company_out && company_cap) company_out[0] = '\0';
    if (desc_out && desc_cap) desc_out[0] = '\0';
    if (sig_status_out) *sig_status_out = WINKIT_SIG_UNKNOWN;
    if (sig_signer_out && sig_signer_cap) sig_signer_out[0] = '\0';
    if (!resolved_path || !resolved_path[0]) {
        if (exists_out) *exists_out = false;
        return;
    }

    char lower[512];
    normalize_cache_path(resolved_path, lower, sizeof lower);
    uint64_t h = fnv1a_hash_str(lower);

    ver_cache_entry *hit = ver_cache_find(c, lower, h);
    if (hit) {
        if (verify_sig && !hit->sig_checked) {
            if (!hit->exists) {
                hit->sig_status = WINKIT_SIG_NOT_FOUND;
                hit->sig_signer[0] = '\0';
            } else {
                hit->sig_status = winkit_verify_file_signature(
                    resolved_path, hit->sig_signer, sizeof hit->sig_signer);
            }
            hit->sig_checked = true;
        }
        if (company_out && company_cap) snprintf(company_out, company_cap, "%s", hit->company);
        if (desc_out && desc_cap) snprintf(desc_out, desc_cap, "%s", hit->description);
        if (exists_out) *exists_out = hit->exists;
        if (sig_status_out) *sig_status_out = hit->sig_status;
        if (sig_signer_out && sig_signer_cap) {
            snprintf(sig_signer_out, sig_signer_cap, "%s", hit->sig_signer);
        }
        return;
    }

    wchar_t *wpath = utf8_to_wide_alloc(resolved_path);
    bool exists = false;
    char comp[160] = { 0 };
    char desc[256] = { 0 };
    if (wpath) {
        DWORD attrs = GetFileAttributesW(wpath);
        exists = (attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY));
        if (exists) {
            if (skip_sys32_version &&
                (winkit_str_contains_ci(resolved_path, "\\Windows\\System32\\svchost.exe") ||
                 winkit_str_contains_ci(resolved_path, "\\Windows\\SysWOW64\\svchost.exe"))) {
                snprintf(comp, sizeof comp, "Microsoft Corporation");
                snprintf(desc, sizeof desc, "Host Process for Windows Services");
            } else {
                query_file_version_info(wpath, comp, sizeof comp, desc, sizeof desc);
            }
        }
        free(wpath);
    }

    winkit_sig_status sig_st = WINKIT_SIG_UNKNOWN;
    char sig_signer[128] = { 0 };
    bool sig_checked = false;
    if (verify_sig) {
        if (!exists) {
            sig_st = WINKIT_SIG_NOT_FOUND;
        } else {
            sig_st = winkit_verify_file_signature(resolved_path, sig_signer, sizeof sig_signer);
        }
        sig_checked = true;
    }

    if (c) {
        ver_cache_entry entry;
        memset(&entry, 0, sizeof entry);
        entry.occupied = true;
        entry.hash = h;
        snprintf(entry.path_lower, sizeof entry.path_lower, "%s", lower);
        snprintf(entry.company, sizeof entry.company, "%s", comp);
        snprintf(entry.description, sizeof entry.description, "%s", desc);
        entry.exists = exists;
        entry.sig_checked = sig_checked;
        entry.sig_status = sig_st;
        snprintf(entry.sig_signer, sizeof entry.sig_signer, "%s", sig_signer);
        ver_cache_insert(c, &entry);
    }

    if (company_out && company_cap) snprintf(company_out, company_cap, "%s", comp);
    if (desc_out && desc_cap) snprintf(desc_out, desc_cap, "%s", desc);
    if (exists_out) *exists_out = exists;
    if (sig_status_out) *sig_status_out = sig_st;
    if (sig_signer_out && sig_signer_cap) snprintf(sig_signer_out, sig_signer_cap, "%s", sig_signer);
}

/* ---------------- Startup Scanner ---------------- */

static const wchar_t *startup_approved_subkey_w(startup_source src) {
    switch (src) {
    case STARTUP_SRC_HKCU_RUN:
    case STARTUP_SRC_HKLM_RUN:
        return L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";
    case STARTUP_SRC_HKLM_RUN32:
        return L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run32";
    case STARTUP_SRC_FOLDER_USER:
    case STARTUP_SRC_FOLDER_COMMON:
        return L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\StartupFolder";
    default:
        return NULL;
    }
}

static bool query_startup_approved_enabled(startup_source src, const wchar_t *value_name) {
    const wchar_t *subkey = startup_approved_subkey_w(src);
    if (!subkey || !value_name || !value_name[0]) return true;

    HKEY root = startup_source_is_machine(src) ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER;
    HKEY h = NULL;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ | KEY_WOW64_64KEY, &h) != ERROR_SUCCESS) {
        return true;
    }
    uint8_t data[32] = { 0 };
    DWORD sz = sizeof data;
    DWORD type = 0;
    bool enabled = true;
    if (RegQueryValueExW(h, value_name, NULL, &type, data, &sz) == ERROR_SUCCESS &&
        type == REG_BINARY && sz >= 4) {
        enabled = startup_approved_is_enabled(data, sz);
    }
    RegCloseKey(h);
    return enabled;
}

static void scan_registry_run_key(startup_item_list *out, ver_cache *vc,
                                  HKEY root, const wchar_t *subkey, REGSAM wow_flag,
                                  startup_source src, const char *id_prefix,
                                  const char *loc_label) {
    HKEY h = NULL;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ | wow_flag, &h) != ERROR_SUCCESS) {
        return;
    }

    bool is_run_once = (src == STARTUP_SRC_HKCU_RUN_ONCE ||
                        src == STARTUP_SRC_HKLM_RUN_ONCE ||
                        src == STARTUP_SRC_HKLM_RUN_ONCE32);

    for (DWORD idx = 0; ; ++idx) {
        wchar_t wname[260];
        DWORD wname_len = (DWORD)(sizeof wname / sizeof wname[0]);
        BYTE data[2048];
        DWORD data_sz = sizeof data - sizeof(wchar_t);
        DWORD type = 0;
        LONG r = RegEnumValueW(h, idx, wname, &wname_len, NULL, &type, data, &data_sz);
        if (r == ERROR_NO_MORE_ITEMS) break;
        if (r != ERROR_SUCCESS) continue;
        if (type != REG_SZ && type != REG_EXPAND_SZ) continue;

        /* Guarantee NUL termination for wide string buffer */
        data[data_sz] = 0;
        data[data_sz + 1] = 0;
        const wchar_t *wcmd = (const wchar_t *)data;

        startup_item it;
        memset(&it, 0, sizeof it);
        it.source = src;
        it.needs_admin = startup_source_is_machine(src);
        it.can_toggle = !is_run_once;
        it.can_delete = true;
        wide_to_utf8(wname, it.value_name, sizeof it.value_name);
        snprintf(it.name, sizeof it.name, "%s", it.value_name[0] ? it.value_name : "(Default)");
        snprintf(it.id, sizeof it.id, "%s:%s", id_prefix, it.value_name);
        snprintf(it.location, sizeof it.location, "%s", loc_label);
        wide_to_utf8(wcmd, it.command, sizeof it.command);
        trim_inplace(it.command);

        it.enabled = is_run_once ? true : query_startup_approved_enabled(src, wname);

        char raw_exe[512] = { 0 };
        if (startup_extract_exe_path(it.command, raw_exe, sizeof raw_exe)) {
            bool exists = false;
            resolve_executable_path(raw_exe, it.target_path, sizeof it.target_path, &exists);
            if (it.target_path[0]) {
                ver_cache_lookup(vc, it.target_path, false, true,
                                 it.publisher, sizeof it.publisher,
                                 it.description, sizeof it.description, &exists,
                                 &it.sig_status, it.sig_signer, sizeof it.sig_signer);
                it.target_missing = !exists;
            }
        }
        it.is_microsoft = startup_is_microsoft_publisher(it.publisher, it.target_path);

        startup_item_list_push(out, &it);
    }

    RegCloseKey(h);
}

static bool resolve_lnk_shortcut(const wchar_t *lnk_path, char *target_out, size_t target_cap,
                                 char *args_out, size_t args_cap, char *desc_out, size_t desc_cap) {
    if (target_out && target_cap) target_out[0] = '\0';
    if (args_out && args_cap) args_out[0] = '\0';
    if (desc_out && desc_cap) desc_out[0] = '\0';

    IShellLinkW *sl = NULL;
    HRESULT hr = CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER,
                                  &IID_IShellLinkW, (void **)&sl);
    if (FAILED(hr) || !sl) return false;

    IPersistFile *pf = NULL;
    hr = IShellLinkW_QueryInterface(sl, &IID_IPersistFile, (void **)&pf);
    bool ok = false;
    if (SUCCEEDED(hr) && pf) {
        if (SUCCEEDED(IPersistFile_Load(pf, lnk_path, STGM_READ))) {
            wchar_t wtarget[MAX_PATH] = { 0 };
            wchar_t wargs[512] = { 0 };
            wchar_t wdesc[256] = { 0 };
            if (SUCCEEDED(IShellLinkW_GetPath(sl, wtarget, MAX_PATH, NULL, 0)) && wtarget[0]) {
                wide_to_utf8(wtarget, target_out, target_cap);
                ok = true;
            }
            if (SUCCEEDED(IShellLinkW_GetArguments(sl, wargs, (int)(sizeof wargs / sizeof wargs[0])))) {
                wide_to_utf8(wargs, args_out, args_cap);
            }
            if (SUCCEEDED(IShellLinkW_GetDescription(sl, wdesc, (int)(sizeof wdesc / sizeof wdesc[0])))) {
                wide_to_utf8(wdesc, desc_out, desc_cap);
            }
        }
        IPersistFile_Release(pf);
    }
    IShellLinkW_Release(sl);
    return ok;
}

static void scan_startup_folder(startup_item_list *out, ver_cache *vc,
                                REFKNOWNFOLDERID folder_id, startup_source src,
                                const char *id_prefix) {
    PWSTR wdir = NULL;
    if (FAILED(SHGetKnownFolderPath(folder_id, 0, NULL, &wdir)) || !wdir) return;

    char dir_utf8[384] = { 0 };
    wide_to_utf8(wdir, dir_utf8, sizeof dir_utf8);

    wchar_t pattern[1024];
    swprintf(pattern, sizeof pattern / sizeof pattern[0], L"%ls\\*", wdir);

    WIN32_FIND_DATAW fd;
    HANDLE hf = FindFirstFileW(pattern, &fd);
    if (hf != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            if (_wcsicmp(fd.cFileName, L"desktop.ini") == 0) continue;
            if (fd.cFileName[0] == L'.') continue;

            wchar_t full_w[1024];
            swprintf(full_w, sizeof full_w / sizeof full_w[0], L"%ls\\%ls", wdir, fd.cFileName);

            startup_item it;
            memset(&it, 0, sizeof it);
            it.source = src;
            it.needs_admin = (src == STARTUP_SRC_FOLDER_COMMON);
            it.can_toggle = true;
            it.can_delete = true;
            wide_to_utf8(fd.cFileName, it.value_name, sizeof it.value_name);

            /* Friendly name: strip .lnk extension */
            snprintf(it.name, sizeof it.name, "%s", it.value_name);
            size_t nlen = strlen(it.name);
            if (nlen > 4 && winkit_str_ends_with_ci(it.name, ".lnk")) {
                it.name[nlen - 4] = '\0';
            }

            snprintf(it.id, sizeof it.id, "%s:%s", id_prefix, it.value_name);
            snprintf(it.location, sizeof it.location, "%s", dir_utf8);
            it.enabled = query_startup_approved_enabled(src, fd.cFileName);

            if (winkit_str_ends_with_ci(it.value_name, ".lnk")) {
                char target[512] = { 0 };
                char args[512] = { 0 };
                char ldesc[256] = { 0 };
                if (resolve_lnk_shortcut(full_w, target, sizeof target, args, sizeof args,
                                         ldesc, sizeof ldesc) && target[0]) {
                    startup_build_command_line(target, args, it.command, sizeof it.command);
                    bool exists = false;
                    resolve_executable_path(target, it.target_path, sizeof it.target_path, &exists);
                    if (it.target_path[0]) {
                        ver_cache_lookup(vc, it.target_path, false, true,
                                         it.publisher, sizeof it.publisher,
                                         it.description, sizeof it.description, &exists,
                                         &it.sig_status, it.sig_signer, sizeof it.sig_signer);
                        it.target_missing = !exists;
                    }
                    if (!it.description[0] && ldesc[0]) {
                        snprintf(it.description, sizeof it.description, "%s", ldesc);
                    }
                } else {
                    wide_to_utf8(full_w, it.command, sizeof it.command);
                    wide_to_utf8(full_w, it.target_path, sizeof it.target_path);
                }
            } else {
                wide_to_utf8(full_w, it.command, sizeof it.command);
                wide_to_utf8(full_w, it.target_path, sizeof it.target_path);
                bool exists = true;
                ver_cache_lookup(vc, it.target_path, false, true,
                                 it.publisher, sizeof it.publisher,
                                 it.description, sizeof it.description, &exists,
                                 &it.sig_status, it.sig_signer, sizeof it.sig_signer);
                it.target_missing = !exists;
            }
            it.is_microsoft = startup_is_microsoft_publisher(it.publisher, it.target_path);
            startup_item_list_push(out, &it);
        } while (FindNextFileW(hf, &fd));
        FindClose(hf);
    }

    CoTaskMemFree(wdir);
}

static void prettify_uwp_name(const char *pkg_family, const char *task_id,
                              char *name_out, size_t name_cap,
                              char *pub_out, size_t pub_cap) {
    if (name_out && name_cap) name_out[0] = '\0';
    if (pub_out && pub_cap) pub_out[0] = '\0';
    if (!pkg_family) return;

    char base[192];
    snprintf(base, sizeof base, "%s", pkg_family);
    char *us = strrchr(base, '_');
    if (us) *us = '\0';

    char *dot = strchr(base, '.');
    if (dot && dot[1]) {
        size_t plen = (size_t)(dot - base);
        if (pub_out && pub_cap > 1) {
            if (plen >= pub_cap) plen = pub_cap - 1;
            memcpy(pub_out, base, plen);
            pub_out[plen] = '\0';
        }
        if (name_out && name_cap) {
            snprintf(name_out, name_cap, "%s", dot + 1);
        }
    } else {
        if (name_out && name_cap) {
            snprintf(name_out, name_cap, "%s", base[0] ? base : (task_id ? task_id : "Store App"));
        }
    }
}

static void scan_uwp_startup_tasks(startup_item_list *out) {
    static const wchar_t *k_root =
        L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\AppModel\\SystemAppData";
    HKEY hroot = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, k_root, 0, KEY_READ, &hroot) != ERROR_SUCCESS) {
        return;
    }

    for (DWORD i = 0; ; ++i) {
        wchar_t wpkg[260];
        DWORD wpkg_len = (DWORD)(sizeof wpkg / sizeof wpkg[0]);
        if (RegEnumKeyExW(hroot, i, wpkg, &wpkg_len, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) {
            break;
        }
        HKEY hpkg = NULL;
        if (RegOpenKeyExW(hroot, wpkg, 0, KEY_READ, &hpkg) != ERROR_SUCCESS) continue;

        for (DWORD j = 0; ; ++j) {
            wchar_t wtask[260];
            DWORD wtask_len = (DWORD)(sizeof wtask / sizeof wtask[0]);
            if (RegEnumKeyExW(hpkg, j, wtask, &wtask_len, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) {
                break;
            }
            HKEY htask = NULL;
            if (RegOpenKeyExW(hpkg, wtask, 0, KEY_READ, &htask) != ERROR_SUCCESS) continue;

            DWORD state = 0, type = 0, sz = sizeof state;
            if (RegQueryValueExW(htask, L"State", NULL, &type, (LPBYTE)&state, &sz) == ERROR_SUCCESS &&
                type == REG_DWORD && state <= 4) {
                char pkg_u8[200] = { 0 };
                char task_u8[160] = { 0 };
                wide_to_utf8(wpkg, pkg_u8, sizeof pkg_u8);
                wide_to_utf8(wtask, task_u8, sizeof task_u8);

                startup_item it;
                memset(&it, 0, sizeof it);
                it.source = STARTUP_SRC_UWP;
                it.needs_admin = false;
                it.can_delete = false;

                bool enabled = false, locked = false;
                startup_uwp_state_info(state, &enabled, &locked);
                it.enabled = enabled;
                it.policy_locked = locked;
                it.can_toggle = !locked;

                prettify_uwp_name(pkg_u8, task_u8, it.name, sizeof it.name,
                                  it.publisher, sizeof it.publisher);
                snprintf(it.value_name, sizeof it.value_name, "%s", task_u8);
                snprintf(it.location, sizeof it.location, "%s\\%s", pkg_u8, task_u8);
                snprintf(it.id, sizeof it.id, "uwp:%s\\%s", pkg_u8, task_u8);
                snprintf(it.command, sizeof it.command, "AppX StartupTask (%s)", task_u8);
                snprintf(it.description, sizeof it.description, "Packaged Windows app (%s)", pkg_u8);
                it.is_microsoft = startup_is_microsoft_publisher(it.publisher, pkg_u8);

                startup_item_list_push(out, &it);
            }
            RegCloseKey(htask);
        }
        RegCloseKey(hpkg);
    }

    RegCloseKey(hroot);
}

static bool read_reg_string_value(HKEY root, const wchar_t *subkey, REGSAM wow_flag,
                                  const wchar_t *val_name, char *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = '\0';
    HKEY h = NULL;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ | wow_flag, &h) != ERROR_SUCCESS) {
        return false;
    }
    BYTE buf[2048];
    DWORD sz = sizeof buf - sizeof(wchar_t);
    DWORD type = 0;
    LONG r = RegQueryValueExW(h, val_name, NULL, &type, buf, &sz);
    RegCloseKey(h);
    if (r != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ) || sz == 0) {
        return false;
    }
    buf[sz] = 0;
    buf[sz + 1] = 0;
    wide_to_utf8((const wchar_t *)buf, out, cap);
    trim_inplace(out);
    return out[0] != '\0';
}

static void scan_winlogon_entries(startup_item_list *out, ver_cache *vc) {
    static const wchar_t *k_subkey = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Winlogon";
    static const char *k_loc = "HKLM\\SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Winlogon";
    static const struct {
        const wchar_t *wname;
        const char *name;
        const char *default_desc;
    } k_vals[] = {
        { L"Userinit", "Userinit", "Windows Logon user initialization launcher" },
        { L"Shell",    "Shell",    "Windows Logon desktop shell executable" },
    };

    for (size_t i = 0; i < sizeof k_vals / sizeof k_vals[0]; ++i) {
        char val_data[1024] = { 0 };
        if (!read_reg_string_value(HKEY_LOCAL_MACHINE, k_subkey, KEY_WOW64_64KEY,
                                   k_vals[i].wname, val_data, sizeof val_data)) {
            continue;
        }

        startup_item it;
        memset(&it, 0, sizeof it);
        it.source = STARTUP_SRC_WINLOGON;
        it.needs_admin = true;
        it.enabled = true;
        it.can_toggle = false;
        it.can_delete = false;
        snprintf(it.value_name, sizeof it.value_name, "%s", k_vals[i].name);
        snprintf(it.name, sizeof it.name, "Winlogon: %s", k_vals[i].name);
        snprintf(it.id, sizeof it.id, "winlogon:%s", k_vals[i].name);
        snprintf(it.location, sizeof it.location, "%s", k_loc);
        snprintf(it.command, sizeof it.command, "%s", val_data);
        it.is_nonstandard = startup_winlogon_is_nonstandard(k_vals[i].name, it.command);

        /* If a comma-separated extra command was injected after Userinit/Shell,
         * verify the injected target so unsigned hijackers are immediately surfaced. */
        const char *target_cmd = it.command;
        const char *comma = strchr(it.command, ',');
        if (comma) {
            const char *extra = comma + 1;
            while (*extra && isspace((unsigned char)*extra)) ++extra;
            if (*extra) target_cmd = extra;
        }

        char raw_exe[512] = { 0 };
        if (startup_extract_exe_path(target_cmd, raw_exe, sizeof raw_exe)) {
            bool exists = false;
            resolve_executable_path(raw_exe, it.target_path, sizeof it.target_path, &exists);
            if (it.target_path[0]) {
                ver_cache_lookup(vc, it.target_path, false, true,
                                 it.publisher, sizeof it.publisher,
                                 it.description, sizeof it.description, &exists,
                                 &it.sig_status, it.sig_signer, sizeof it.sig_signer);
                it.target_missing = !exists;
            }
        }
        if (!it.description[0]) {
            snprintf(it.description, sizeof it.description, "%s", k_vals[i].default_desc);
        }
        it.is_microsoft = !it.is_nonstandard &&
                          startup_is_microsoft_publisher(it.publisher, it.target_path);

        startup_item_list_push(out, &it);
    }
}

static void scan_ifeo_entries(startup_item_list *out, ver_cache *vc) {
    static const wchar_t *k_ifeo =
        L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Image File Execution Options";
    HKEY hroot = NULL;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, k_ifeo, 0, KEY_READ | KEY_WOW64_64KEY, &hroot) != ERROR_SUCCESS) {
        return;
    }

    for (DWORD idx = 0; ; ++idx) {
        wchar_t wsub[260];
        DWORD wsub_len = (DWORD)(sizeof wsub / sizeof wsub[0]);
        LONG r = RegEnumKeyExW(hroot, idx, wsub, &wsub_len, NULL, NULL, NULL, NULL);
        if (r == ERROR_NO_MORE_ITEMS) break;
        if (r != ERROR_SUCCESS || wsub[0] == L'\0') continue;

        HKEY hsub = NULL;
        if (RegOpenKeyExW(hroot, wsub, 0, KEY_READ | KEY_WOW64_64KEY, &hsub) != ERROR_SUCCESS) {
            continue;
        }
        BYTE data[2048];
        DWORD data_sz = sizeof data - sizeof(wchar_t);
        DWORD type = 0;
        LONG qr = RegQueryValueExW(hsub, L"Debugger", NULL, &type, data, &data_sz);
        RegCloseKey(hsub);
        if (qr != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ) || data_sz == 0) {
            continue;
        }

        data[data_sz] = 0;
        data[data_sz + 1] = 0;
        char dbg_cmd[1024] = { 0 };
        wide_to_utf8((const wchar_t *)data, dbg_cmd, sizeof dbg_cmd);
        trim_inplace(dbg_cmd);
        if (!dbg_cmd[0]) continue;

        char exe_name[260] = { 0 };
        wide_to_utf8(wsub, exe_name, sizeof exe_name);
        trim_inplace(exe_name);
        if (!exe_name[0]) continue;

        startup_item it;
        memset(&it, 0, sizeof it);
        it.source = STARTUP_SRC_IFEO;
        it.needs_admin = true;
        it.enabled = true;
        it.can_toggle = false;
        it.can_delete = true;
        snprintf(it.value_name, sizeof it.value_name, "%s", exe_name);
        snprintf(it.name, sizeof it.name, "IFEO: %s", exe_name);
        snprintf(it.id, sizeof it.id, "ifeo:%s", exe_name);
        snprintf(it.location, sizeof it.location,
                 "HKLM\\SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Image File Execution Options\\%s",
                 exe_name);
        snprintf(it.command, sizeof it.command, "%s", dbg_cmd);

        char raw_exe[512] = { 0 };
        if (startup_extract_exe_path(it.command, raw_exe, sizeof raw_exe)) {
            bool exists = false;
            resolve_executable_path(raw_exe, it.target_path, sizeof it.target_path, &exists);
            if (it.target_path[0]) {
                ver_cache_lookup(vc, it.target_path, false, true,
                                 it.publisher, sizeof it.publisher,
                                 it.description, sizeof it.description, &exists,
                                 &it.sig_status, it.sig_signer, sizeof it.sig_signer);
                it.target_missing = !exists;
            }
        }
        if (!it.description[0]) {
            snprintf(it.description, sizeof it.description,
                     "IFEO Debugger redirect for %s", exe_name);
        }
        it.is_microsoft = startup_is_microsoft_publisher(it.publisher, it.target_path);

        startup_item_list_push(out, &it);
    }

    RegCloseKey(hroot);
}

static void scan_bho_key(startup_item_list *out, ver_cache *vc, REGSAM wow_flag,
                         const char *id_prefix, const char *loc_label) {
    static const wchar_t *k_bho =
        L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Browser Helper Objects";
    HKEY hroot = NULL;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, k_bho, 0, KEY_READ | wow_flag, &hroot) != ERROR_SUCCESS) {
        return;
    }

    for (DWORD idx = 0; ; ++idx) {
        wchar_t wclsid[160];
        DWORD wclsid_len = (DWORD)(sizeof wclsid / sizeof wclsid[0]);
        LONG r = RegEnumKeyExW(hroot, idx, wclsid, &wclsid_len, NULL, NULL, NULL, NULL);
        if (r == ERROR_NO_MORE_ITEMS) break;
        if (r != ERROR_SUCCESS || wclsid[0] == L'\0') continue;

        char clsid_u8[160] = { 0 };
        wide_to_utf8(wclsid, clsid_u8, sizeof clsid_u8);
        trim_inplace(clsid_u8);
        if (!clsid_u8[0]) continue;

        char bho_def[160] = { 0 };
        {
            HKEY hb = NULL;
            if (RegOpenKeyExW(hroot, wclsid, 0, KEY_READ | wow_flag, &hb) == ERROR_SUCCESS) {
                BYTE bbuf[512];
                DWORD bsz = sizeof bbuf - sizeof(wchar_t);
                DWORD btype = 0;
                if (RegQueryValueExW(hb, NULL, NULL, &btype, bbuf, &bsz) == ERROR_SUCCESS &&
                    (btype == REG_SZ || btype == REG_EXPAND_SZ) && bsz > 0) {
                    bbuf[bsz] = 0;
                    bbuf[bsz + 1] = 0;
                    wide_to_utf8((const wchar_t *)bbuf, bho_def, sizeof bho_def);
                    trim_inplace(bho_def);
                }
                RegCloseKey(hb);
            }
        }

        wchar_t clsid_sub[320];
        wchar_t inproc_sub[360];
        swprintf(clsid_sub, sizeof clsid_sub / sizeof clsid_sub[0],
                 L"SOFTWARE\\Classes\\CLSID\\%ls", wclsid);
        swprintf(inproc_sub, sizeof inproc_sub / sizeof inproc_sub[0],
                 L"SOFTWARE\\Classes\\CLSID\\%ls\\InprocServer32", wclsid);

        char clsid_name[160] = { 0 };
        char dll_path[512] = { 0 };
        if (!read_reg_string_value(HKEY_LOCAL_MACHINE, clsid_sub, wow_flag,
                                   NULL, clsid_name, sizeof clsid_name)) {
            wchar_t hkcr_sub[260];
            swprintf(hkcr_sub, sizeof hkcr_sub / sizeof hkcr_sub[0], L"CLSID\\%ls", wclsid);
            (void)read_reg_string_value(HKEY_CLASSES_ROOT, hkcr_sub, wow_flag,
                                        NULL, clsid_name, sizeof clsid_name);
        }
        if (!read_reg_string_value(HKEY_LOCAL_MACHINE, inproc_sub, wow_flag,
                                   NULL, dll_path, sizeof dll_path)) {
            wchar_t hkcr_inproc[300];
            swprintf(hkcr_inproc, sizeof hkcr_inproc / sizeof hkcr_inproc[0],
                     L"CLSID\\%ls\\InprocServer32", wclsid);
            (void)read_reg_string_value(HKEY_CLASSES_ROOT, hkcr_inproc, wow_flag,
                                        NULL, dll_path, sizeof dll_path);
        }

        startup_item it;
        memset(&it, 0, sizeof it);
        it.source = STARTUP_SRC_BHO;
        it.needs_admin = true;
        it.enabled = true;
        it.can_toggle = false;
        it.can_delete = true;
        snprintf(it.value_name, sizeof it.value_name, "%s", clsid_u8);
        const char *best_name = clsid_name[0] ? clsid_name : (bho_def[0] ? bho_def : clsid_u8);
        if (wow_flag == KEY_WOW64_32KEY) {
            snprintf(it.name, sizeof it.name, "%s (32-bit)", best_name);
        } else {
            snprintf(it.name, sizeof it.name, "%s", best_name);
        }
        snprintf(it.id, sizeof it.id, "%s:%s", id_prefix, clsid_u8);
        snprintf(it.location, sizeof it.location, "%s", loc_label);
        snprintf(it.command, sizeof it.command, "%s", dll_path[0] ? dll_path : clsid_u8);

        if (dll_path[0]) {
            char raw_exe[512] = { 0 };
            if (startup_extract_exe_path(dll_path, raw_exe, sizeof raw_exe)) {
                bool exists = false;
                resolve_executable_path(raw_exe, it.target_path, sizeof it.target_path, &exists);
                if (it.target_path[0]) {
                    ver_cache_lookup(vc, it.target_path, false, true,
                                     it.publisher, sizeof it.publisher,
                                     it.description, sizeof it.description, &exists,
                                     &it.sig_status, it.sig_signer, sizeof it.sig_signer);
                    it.target_missing = !exists;
                }
            }
        }
        if (!it.description[0]) {
            snprintf(it.description, sizeof it.description, "Browser Helper Object (%s)", clsid_u8);
        }
        it.is_microsoft = startup_is_microsoft_publisher(it.publisher, it.target_path);

        startup_item_list_push(out, &it);
    }

    RegCloseKey(hroot);
}

static void perform_scan_startup(startup_service *svc, ver_cache *vc) {
    startup_item_list list;
    startup_item_list_init(&list);

    scan_registry_run_key(&list, vc, HKEY_CURRENT_USER,
                          L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                          KEY_WOW64_64KEY, STARTUP_SRC_HKCU_RUN, "hkcu-run",
                          "HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Run");
    scan_registry_run_key(&list, vc, HKEY_CURRENT_USER,
                          L"Software\\Microsoft\\Windows\\CurrentVersion\\RunOnce",
                          KEY_WOW64_64KEY, STARTUP_SRC_HKCU_RUN_ONCE, "hkcu-runonce",
                          "HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\RunOnce");
    scan_registry_run_key(&list, vc, HKEY_LOCAL_MACHINE,
                          L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                          KEY_WOW64_64KEY, STARTUP_SRC_HKLM_RUN, "hklm-run",
                          "HKLM\\Software\\Microsoft\\Windows\\CurrentVersion\\Run");
    scan_registry_run_key(&list, vc, HKEY_LOCAL_MACHINE,
                          L"Software\\Microsoft\\Windows\\CurrentVersion\\RunOnce",
                          KEY_WOW64_64KEY, STARTUP_SRC_HKLM_RUN_ONCE, "hklm-runonce",
                          "HKLM\\Software\\Microsoft\\Windows\\CurrentVersion\\RunOnce");
    scan_registry_run_key(&list, vc, HKEY_LOCAL_MACHINE,
                          L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                          KEY_WOW64_32KEY, STARTUP_SRC_HKLM_RUN32, "hklm-run32",
                          "HKLM\\Software\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Run");
    scan_registry_run_key(&list, vc, HKEY_LOCAL_MACHINE,
                          L"Software\\Microsoft\\Windows\\CurrentVersion\\RunOnce",
                          KEY_WOW64_32KEY, STARTUP_SRC_HKLM_RUN_ONCE32, "hklm-runonce32",
                          "HKLM\\Software\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\RunOnce");

    scan_startup_folder(&list, vc, &FOLDERID_Startup, STARTUP_SRC_FOLDER_USER, "folder-user");
    scan_startup_folder(&list, vc, &FOLDERID_CommonStartup, STARTUP_SRC_FOLDER_COMMON, "folder-common");
    scan_uwp_startup_tasks(&list);
    scan_winlogon_entries(&list, vc);
    scan_ifeo_entries(&list, vc);
    scan_bho_key(&list, vc, KEY_WOW64_64KEY, "bho",
                 "HKLM\\SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Browser Helper Objects");
    scan_bho_key(&list, vc, KEY_WOW64_32KEY, "bho32",
                 "HKLM\\SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Browser Helper Objects");

    EnterCriticalSection(&svc->mu);
    startup_item_list_free(&svc->startups);
    svc->startups = list;
    svc->startup_loaded = true;
    svc->startup_busy = false;
    svc->startup_error[0] = '\0';
    svc->startup_gen++;
    LeaveCriticalSection(&svc->mu);
}

/* ---------------- Scheduled Tasks Scanner ---------------- */

static void format_ole_date(DATE d, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (d <= 2.0) return; /* Ignore 1899-12-30 sentinel */
    SYSTEMTIME st;
    if (!VariantTimeToSystemTime(d, &st)) return;
    if (st.wYear < 1990 || st.wYear > 2200) return;
    snprintf(out, cap, "%04u-%02u-%02u %02u:%02u",
             (unsigned)st.wYear, (unsigned)st.wMonth, (unsigned)st.wDay,
             (unsigned)st.wHour, (unsigned)st.wMinute);
}

static const char *trigger_type_label(TASK_TRIGGER_TYPE2 t) {
    switch (t) {
    case TASK_TRIGGER_EVENT:                return "On event";
    case TASK_TRIGGER_TIME:                 return "One time";
    case TASK_TRIGGER_DAILY:                return "Daily";
    case TASK_TRIGGER_WEEKLY:               return "Weekly";
    case TASK_TRIGGER_MONTHLY:              return "Monthly";
    case TASK_TRIGGER_MONTHLYDOW:           return "Monthly";
    case TASK_TRIGGER_IDLE:                 return "On idle";
    case TASK_TRIGGER_REGISTRATION:         return "On creation";
    case TASK_TRIGGER_BOOT:                 return "At startup";
    case TASK_TRIGGER_LOGON:                return "At log on";
    case TASK_TRIGGER_SESSION_STATE_CHANGE: return "Session change";
    default:                                return "Custom";
    }
}

static void append_unique_token(char *buf, size_t cap, const char *tok) {
    if (!buf || cap == 0 || !tok || !tok[0]) return;
    if (winkit_str_contains_ci(buf, tok)) return;
    size_t len = strlen(buf);
    if (len > 0) {
        snprintf(buf + len, cap - len, ", %s", tok);
    } else {
        snprintf(buf, cap, "%s", tok);
    }
}

static void scan_task_folder_recursive(ITaskFolder *folder, int depth,
                                       sched_task_list *out, ver_cache *vc) {
    if (!folder || !out || depth > STARTUP_MAX_TASK_DEPTH || out->count >= STARTUP_MAX_TASKS) {
        return;
    }

    char folder_path[320] = "\\";
    BSTR bfpath = NULL;
    if (SUCCEEDED(ITaskFolder_get_Path(folder, &bfpath)) && bfpath) {
        bstr_to_utf8(bfpath, folder_path, sizeof folder_path);
        SysFreeString(bfpath);
    }

    IRegisteredTaskCollection *tasks = NULL;
    if (SUCCEEDED(ITaskFolder_GetTasks(folder, TASK_ENUM_HIDDEN, &tasks)) && tasks) {
        LONG count = 0;
        if (SUCCEEDED(IRegisteredTaskCollection_get_Count(tasks, &count)) && count > 0) {
            for (LONG i = 1; i <= count && out->count < STARTUP_MAX_TASKS; ++i) {
                VARIANT vidx;
                VariantInit(&vidx);
                vidx.vt = VT_I4;
                vidx.lVal = i;
                IRegisteredTask *rt = NULL;
                if (FAILED(IRegisteredTaskCollection_get_Item(tasks, vidx, &rt)) || !rt) {
                    continue;
                }

                sched_task_item item;
                memset(&item, 0, sizeof item);
                snprintf(item.folder_path, sizeof item.folder_path, "%s", folder_path);

                BSTR bname = NULL;
                if (SUCCEEDED(IRegisteredTask_get_Name(rt, &bname)) && bname) {
                    bstr_to_utf8(bname, item.name, sizeof item.name);
                    SysFreeString(bname);
                }
                BSTR bfull = NULL;
                if (SUCCEEDED(IRegisteredTask_get_Path(rt, &bfull)) && bfull) {
                    bstr_to_utf8(bfull, item.full_path, sizeof item.full_path);
                    SysFreeString(bfull);
                } else {
                    snprintf(item.full_path, sizeof item.full_path, "%s%s%s",
                             folder_path,
                             (strcmp(folder_path, "\\") == 0) ? "" : "\\",
                             item.name);
                }

                TASK_STATE st = TASK_STATE_UNKNOWN;
                if (SUCCEEDED(IRegisteredTask_get_State(rt, &st))) {
                    switch (st) {
                    case TASK_STATE_DISABLED: item.state = SCHED_STATE_DISABLED; break;
                    case TASK_STATE_QUEUED:   item.state = SCHED_STATE_QUEUED; break;
                    case TASK_STATE_READY:    item.state = SCHED_STATE_READY; break;
                    case TASK_STATE_RUNNING:  item.state = SCHED_STATE_RUNNING; break;
                    default:                  item.state = SCHED_STATE_UNKNOWN; break;
                    }
                }

                VARIANT_BOOL ven = VARIANT_TRUE;
                if (SUCCEEDED(IRegisteredTask_get_Enabled(rt, &ven))) {
                    item.enabled = (ven != VARIANT_FALSE);
                } else {
                    item.enabled = (item.state != SCHED_STATE_DISABLED);
                }
                if (!item.enabled) item.state = SCHED_STATE_DISABLED;

                DATE dlast = 0.0, dnext = 0.0;
                if (SUCCEEDED(IRegisteredTask_get_LastRunTime(rt, &dlast))) {
                    format_ole_date(dlast, item.last_run, sizeof item.last_run);
                }
                if (SUCCEEDED(IRegisteredTask_get_NextRunTime(rt, &dnext))) {
                    format_ole_date(dnext, item.next_run, sizeof item.next_run);
                }
                LONG lres = 0;
                if (SUCCEEDED(IRegisteredTask_get_LastTaskResult(rt, &lres))) {
                    item.last_result = (uint32_t)lres;
                }

                ITaskDefinition *def = NULL;
                if (SUCCEEDED(IRegisteredTask_get_Definition(rt, &def)) && def) {
                    IRegistrationInfo *rinfo = NULL;
                    if (SUCCEEDED(ITaskDefinition_get_RegistrationInfo(def, &rinfo)) && rinfo) {
                        BSTR bauth = NULL, bdesc = NULL;
                        if (SUCCEEDED(IRegistrationInfo_get_Author(rinfo, &bauth)) && bauth) {
                            bstr_to_utf8(bauth, item.author, sizeof item.author);
                            SysFreeString(bauth);
                        }
                        if (SUCCEEDED(IRegistrationInfo_get_Description(rinfo, &bdesc)) && bdesc) {
                            bstr_to_utf8(bdesc, item.description, sizeof item.description);
                            SysFreeString(bdesc);
                        }
                        IRegistrationInfo_Release(rinfo);
                    }

                    IPrincipal *princ = NULL;
                    if (SUCCEEDED(ITaskDefinition_get_Principal(def, &princ)) && princ) {
                        BSTR buser = NULL;
                        if (SUCCEEDED(IPrincipal_get_UserId(princ, &buser)) && buser) {
                            bstr_to_utf8(buser, item.run_as, sizeof item.run_as);
                            SysFreeString(buser);
                        }
                        TASK_RUNLEVEL_TYPE rl = TASK_RUNLEVEL_LUA;
                        if (SUCCEEDED(IPrincipal_get_RunLevel(princ, &rl))) {
                            item.highest_privileges = (rl == TASK_RUNLEVEL_HIGHEST);
                        }
                        IPrincipal_Release(princ);
                    }

                    ITaskSettings *tset = NULL;
                    if (SUCCEEDED(ITaskDefinition_get_Settings(def, &tset)) && tset) {
                        VARIANT_BOOL vhid = VARIANT_FALSE;
                        if (SUCCEEDED(ITaskSettings_get_Hidden(tset, &vhid))) {
                            item.hidden = (vhid != VARIANT_FALSE);
                        }
                        ITaskSettings_Release(tset);
                    }

                    ITriggerCollection *trigs = NULL;
                    if (SUCCEEDED(ITaskDefinition_get_Triggers(def, &trigs)) && trigs) {
                        LONG tc = 0;
                        if (SUCCEEDED(ITriggerCollection_get_Count(trigs, &tc))) {
                            for (LONG ti = 1; ti <= tc && ti <= 12; ++ti) {
                                ITrigger *tr = NULL;
                                if (SUCCEEDED(ITriggerCollection_get_Item(trigs, ti, &tr)) && tr) {
                                    TASK_TRIGGER_TYPE2 tt = TASK_TRIGGER_EVENT;
                                    if (SUCCEEDED(ITrigger_get_Type(tr, &tt))) {
                                        append_unique_token(item.triggers, sizeof item.triggers,
                                                            trigger_type_label(tt));
                                    }
                                    ITrigger_Release(tr);
                                }
                            }
                        }
                        ITriggerCollection_Release(trigs);
                    }

                    IActionCollection *acts = NULL;
                    if (SUCCEEDED(ITaskDefinition_get_Actions(def, &acts)) && acts) {
                        LONG ac = 0;
                        if (SUCCEEDED(IActionCollection_get_Count(acts, &ac))) {
                            for (LONG ai = 1; ai <= ac && !item.command[0]; ++ai) {
                                IAction *act = NULL;
                                if (SUCCEEDED(IActionCollection_get_Item(acts, ai, &act)) && act) {
                                    TASK_ACTION_TYPE at = TASK_ACTION_EXEC;
                                    if (SUCCEEDED(IAction_get_Type(act, &at))) {
                                        if (at == TASK_ACTION_EXEC) {
                                            IExecAction *ea = NULL;
                                            if (SUCCEEDED(IAction_QueryInterface(act, &IID_IExecAction,
                                                                                 (void **)&ea)) && ea) {
                                                BSTR bp = NULL, ba = NULL;
                                                if (SUCCEEDED(IExecAction_get_Path(ea, &bp)) && bp) {
                                                    bstr_to_utf8(bp, item.command, sizeof item.command);
                                                    SysFreeString(bp);
                                                }
                                                if (SUCCEEDED(IExecAction_get_Arguments(ea, &ba)) && ba) {
                                                    bstr_to_utf8(ba, item.arguments, sizeof item.arguments);
                                                    SysFreeString(ba);
                                                }
                                                IExecAction_Release(ea);
                                            }
                                        } else if (at == TASK_ACTION_COM_HANDLER) {
                                            snprintf(item.command, sizeof item.command, "COM Handler");
                                        }
                                    }
                                    IAction_Release(act);
                                }
                            }
                        }
                        IActionCollection_Release(acts);
                    }

                    ITaskDefinition_Release(def);
                }

                if (!item.triggers[0]) {
                    snprintf(item.triggers, sizeof item.triggers, "On demand");
                }
                if (item.command[0] && strcmp(item.command, "COM Handler") != 0) {
                    char raw_exe[512] = { 0 };
                    if (startup_extract_exe_path(item.command, raw_exe, sizeof raw_exe)) {
                        bool exists = false;
                        resolve_executable_path(raw_exe, item.target_path, sizeof item.target_path, &exists);
                        if (item.target_path[0]) {
                            ver_cache_lookup(vc, item.target_path, true, true,
                                             NULL, 0, NULL, 0, &exists,
                                             &item.sig_status, item.sig_signer, sizeof item.sig_signer);
                        }
                    }
                }

                item.is_microsoft =
                    winkit_str_starts_with_ci(item.folder_path, "\\Microsoft") ||
                    winkit_str_contains_ci(item.author, "Microsoft") ||
                    winkit_str_contains_ci(item.author, "$(@%SystemRoot%") ||
                    startup_is_microsoft_publisher(NULL, item.target_path);

                sched_task_list_push(out, &item);
                IRegisteredTask_Release(rt);
            }
        }
        IRegisteredTaskCollection_Release(tasks);
    }

    ITaskFolderCollection *subs = NULL;
    if (SUCCEEDED(ITaskFolder_GetFolders(folder, 0, &subs)) && subs) {
        LONG sc = 0;
        if (SUCCEEDED(ITaskFolderCollection_get_Count(subs, &sc)) && sc > 0) {
            for (LONG i = 1; i <= sc && out->count < STARTUP_MAX_TASKS; ++i) {
                VARIANT vidx;
                VariantInit(&vidx);
                vidx.vt = VT_I4;
                vidx.lVal = i;
                ITaskFolder *sub = NULL;
                if (SUCCEEDED(ITaskFolderCollection_get_Item(subs, vidx, &sub)) && sub) {
                    scan_task_folder_recursive(sub, depth + 1, out, vc);
                    ITaskFolder_Release(sub);
                }
            }
        }
        ITaskFolderCollection_Release(subs);
    }
}

static void perform_scan_tasks(startup_service *svc, ver_cache *vc) {
    sched_task_list list;
    sched_task_list_init(&list);
    char err[256] = { 0 };

    ITaskService *ts = NULL;
    HRESULT hr = CoCreateInstance(&CLSID_TaskScheduler, NULL, CLSCTX_INPROC_SERVER,
                                  &IID_ITaskService, (void **)&ts);
    if (FAILED(hr) || !ts) {
        snprintf(err, sizeof err, "Could not connect to Task Scheduler service (0x%08lX).",
                 (unsigned long)hr);
    } else {
        VARIANT empty;
        VariantInit(&empty);
        hr = ITaskService_Connect(ts, empty, empty, empty, empty);
        if (FAILED(hr)) {
            snprintf(err, sizeof err, "Task Scheduler connection failed (0x%08lX).",
                     (unsigned long)hr);
        } else {
            BSTR root_path = SysAllocString(L"\\");
            ITaskFolder *root = NULL;
            if (root_path && SUCCEEDED(ITaskService_GetFolder(ts, root_path, &root)) && root) {
                scan_task_folder_recursive(root, 0, &list, vc);
                ITaskFolder_Release(root);
            } else {
                snprintf(err, sizeof err, "Could not enumerate root Task Scheduler folder.");
            }
            if (root_path) SysFreeString(root_path);
        }
        ITaskService_Release(ts);
    }

    EnterCriticalSection(&svc->mu);
    sched_task_list_free(&svc->tasks);
    svc->tasks = list;
    svc->tasks_loaded = true;
    svc->tasks_busy = false;
    snprintf(svc->tasks_error, sizeof svc->tasks_error, "%s", err);
    svc->tasks_gen++;
    LeaveCriticalSection(&svc->mu);
}

/* ---------------- Windows Services Scanner ---------------- */

static win_service_state map_scm_state(DWORD s) {
    switch (s) {
    case SERVICE_STOPPED:          return SVC_STATE_STOPPED;
    case SERVICE_START_PENDING:    return SVC_STATE_START_PENDING;
    case SERVICE_STOP_PENDING:     return SVC_STATE_STOP_PENDING;
    case SERVICE_RUNNING:          return SVC_STATE_RUNNING;
    case SERVICE_CONTINUE_PENDING: return SVC_STATE_CONTINUE_PENDING;
    case SERVICE_PAUSE_PENDING:    return SVC_STATE_PAUSE_PENDING;
    case SERVICE_PAUSED:           return SVC_STATE_PAUSED;
    default:                       return SVC_STATE_UNKNOWN;
    }
}

static win_service_start_type map_scm_start_type(DWORD st, bool delayed) {
    switch (st) {
    case SERVICE_BOOT_START:   return SVC_START_BOOT;
    case SERVICE_SYSTEM_START: return SVC_START_SYSTEM;
    case SERVICE_AUTO_START:   return delayed ? SVC_START_AUTO_DELAYED : SVC_START_AUTO;
    case SERVICE_DEMAND_START: return SVC_START_MANUAL;
    case SERVICE_DISABLED:     return SVC_START_DISABLED;
    default:                   return SVC_START_UNKNOWN;
    }
}

static void read_service_reg_fallback(const wchar_t *wname, win_service_item *it) {
    wchar_t sub[320];
    swprintf(sub, sizeof sub / sizeof sub[0], L"SYSTEM\\CurrentControlSet\\Services\\%ls", wname);
    HKEY h = NULL;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, sub, 0, KEY_READ | KEY_WOW64_64KEY, &h) != ERROR_SUCCESS) {
        return;
    }
    DWORD start_val = 0, delayed = 0, type = 0, sz = sizeof start_val;
    if (it->start_type == SVC_START_UNKNOWN &&
        RegQueryValueExW(h, L"Start", NULL, &type, (LPBYTE)&start_val, &sz) == ERROR_SUCCESS &&
        type == REG_DWORD) {
        sz = sizeof delayed;
        bool is_delayed = (RegQueryValueExW(h, L"DelayedAutostart", NULL, &type,
                                            (LPBYTE)&delayed, &sz) == ERROR_SUCCESS &&
                           type == REG_DWORD && delayed != 0);
        it->start_type = map_scm_start_type(start_val, is_delayed);
    }
    if (!it->binary_path[0]) {
        wchar_t wimg[512] = { 0 };
        sz = sizeof wimg - sizeof(wchar_t);
        if (RegQueryValueExW(h, L"ImagePath", NULL, &type, (LPBYTE)wimg, &sz) == ERROR_SUCCESS &&
            (type == REG_SZ || type == REG_EXPAND_SZ)) {
            wide_to_utf8(wimg, it->binary_path, sizeof it->binary_path);
        }
    }
    if (!it->account[0]) {
        wchar_t wobj[160] = { 0 };
        sz = sizeof wobj - sizeof(wchar_t);
        if (RegQueryValueExW(h, L"ObjectName", NULL, &type, (LPBYTE)wobj, &sz) == ERROR_SUCCESS &&
            type == REG_SZ) {
            wide_to_utf8(wobj, it->account, sizeof it->account);
        }
    }
    RegCloseKey(h);
}

static void format_dependencies(const wchar_t *multi_sz, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!multi_sz || !multi_sz[0]) return;
    const wchar_t *p = multi_sz;
    while (*p) {
        char dep[128] = { 0 };
        wide_to_utf8(p, dep, sizeof dep);
        if (dep[0]) {
            size_t cur = strlen(out);
            if (cur > 0 && cur + 2 < cap) {
                snprintf(out + cur, cap - cur, ", %s", dep);
            } else {
                snprintf(out, cap, "%s", dep);
            }
        }
        p += wcslen(p) + 1;
    }
}

static void perform_scan_services(startup_service *svc, ver_cache *vc) {
    win_service_list list;
    win_service_list_init(&list);
    char err[256] = { 0 };

    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_ENUMERATE_SERVICE | SC_MANAGER_CONNECT);
    if (!scm) {
        format_win32_error(GetLastError(), err, sizeof err);
    } else {
        DWORD needed = 0, returned = 0, resume = 0;
        EnumServicesStatusExW(scm, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_STATE_ALL,
                              NULL, 0, &needed, &returned, &resume, NULL);
        if (needed > 0) {
            BYTE *buf = malloc(needed);
            if (buf) {
                resume = 0;
                if (EnumServicesStatusExW(scm, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_STATE_ALL,
                                          buf, needed, &needed, &returned, &resume, NULL)) {
                    const ENUM_SERVICE_STATUS_PROCESSW *arr =
                        (const ENUM_SERVICE_STATUS_PROCESSW *)buf;
                    BYTE cfg_buf[8192];
                    BYTE desc_buf[4096];

                    for (DWORD i = 0; i < returned; ++i) {
                        const ENUM_SERVICE_STATUS_PROCESSW *e = &arr[i];
                        win_service_item it;
                        memset(&it, 0, sizeof it);
                        wide_to_utf8(e->lpServiceName, it.name, sizeof it.name);
                        wide_to_utf8(e->lpDisplayName, it.display_name, sizeof it.display_name);
                        if (!it.display_name[0]) {
                            snprintf(it.display_name, sizeof it.display_name, "%s", it.name);
                        }
                        it.state = map_scm_state(e->ServiceStatusProcess.dwCurrentState);
                        it.pid = e->ServiceStatusProcess.dwProcessId;
                        it.controls_accepted = e->ServiceStatusProcess.dwControlsAccepted;
                        it.can_stop = (it.controls_accepted & SERVICE_ACCEPT_STOP) != 0;
                        it.start_type = SVC_START_UNKNOWN;
                        it.is_protected = startup_is_protected_service(it.name);

                        SC_HANDLE hsvc = OpenServiceW(scm, e->lpServiceName, SERVICE_QUERY_CONFIG);
                        if (hsvc) {
                            DWORD cneeded = 0;
                            if (QueryServiceConfigW(hsvc, (LPQUERY_SERVICE_CONFIGW)cfg_buf,
                                                    sizeof cfg_buf, &cneeded)) {
                                const QUERY_SERVICE_CONFIGW *q = (const QUERY_SERVICE_CONFIGW *)cfg_buf;
                                bool delayed = false;
                                if (q->dwStartType == SERVICE_AUTO_START) {
                                    SERVICE_DELAYED_AUTO_START_INFO dinfo;
                                    DWORD dneed = 0;
                                    memset(&dinfo, 0, sizeof dinfo);
                                    if (QueryServiceConfig2W(hsvc, SERVICE_CONFIG_DELAYED_AUTO_START_INFO,
                                                             (LPBYTE)&dinfo, sizeof dinfo, &dneed)) {
                                        delayed = (dinfo.fDelayedAutostart != FALSE);
                                    }
                                }
                                it.start_type = map_scm_start_type(q->dwStartType, delayed);
                                if (q->lpBinaryPathName) {
                                    wide_to_utf8(q->lpBinaryPathName, it.binary_path, sizeof it.binary_path);
                                }
                                if (q->lpServiceStartName) {
                                    wide_to_utf8(q->lpServiceStartName, it.account, sizeof it.account);
                                }
                                if (q->lpDependencies) {
                                    format_dependencies(q->lpDependencies, it.dependencies,
                                                        sizeof it.dependencies);
                                }
                            }
                            DWORD dneed = 0;
                            if (QueryServiceConfig2W(hsvc, SERVICE_CONFIG_DESCRIPTION,
                                                     desc_buf, sizeof desc_buf, &dneed)) {
                                const SERVICE_DESCRIPTIONW *sd = (const SERVICE_DESCRIPTIONW *)desc_buf;
                                if (sd->lpDescription) {
                                    wide_to_utf8(sd->lpDescription, it.description, sizeof it.description);
                                }
                            }
                            CloseServiceHandle(hsvc);
                        } else {
                            read_service_reg_fallback(e->lpServiceName, &it);
                        }

                        char raw_exe[512] = { 0 };
                        if (startup_extract_exe_path(it.binary_path, raw_exe, sizeof raw_exe)) {
                            bool exists = false;
                            resolve_executable_path(raw_exe, it.target_path, sizeof it.target_path, &exists);
                            if (it.target_path[0]) {
                                char fdesc[256] = { 0 };
                                ver_cache_lookup(vc, it.target_path, true, true,
                                                 it.publisher, sizeof it.publisher,
                                                 fdesc, sizeof fdesc, &exists,
                                                 &it.sig_status, it.sig_signer, sizeof it.sig_signer);
                            }
                        }
                        it.is_microsoft = it.is_protected ||
                                          startup_is_microsoft_publisher(it.publisher, it.target_path);

                        win_service_list_push(&list, &it);
                    }
                } else {
                    format_win32_error(GetLastError(), err, sizeof err);
                }
                free(buf);
            }
        }
        CloseServiceHandle(scm);
    }

    EnterCriticalSection(&svc->mu);
    win_service_list_free(&svc->services);
    svc->services = list;
    svc->services_loaded = true;
    svc->services_busy = false;
    snprintf(svc->services_error, sizeof svc->services_error, "%s", err);
    svc->services_gen++;
    LeaveCriticalSection(&svc->mu);
}

/* ---------------- Running Processes Scanner ---------------- */

static uint64_t filetime_to_u64(FILETIME ft) {
    ULARGE_INTEGER u;
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    return u.QuadPart;
}

static void proc_cpu_tracker_free(proc_cpu_tracker *t) {
    if (!t) return;
    free(t->entries);
    memset(t, 0, sizeof *t);
}

static const proc_cpu_entry *proc_cpu_tracker_find(const proc_cpu_tracker *t,
                                                   uint32_t pid, uint64_t create_100ns) {
    if (!t || !t->entries) return NULL;
    for (size_t i = 0; i < t->count; ++i) {
        if (t->entries[i].pid == pid && t->entries[i].create_100ns == create_100ns) {
            return &t->entries[i];
        }
    }
    return NULL;
}

static void proc_cpu_entries_push(proc_cpu_entry **arr, size_t *count, size_t *cap,
                                  const proc_cpu_entry *e) {
    if (*count >= *cap) {
        size_t next = *cap ? *cap * 2 : 256;
        proc_cpu_entry *grown = realloc(*arr, next * sizeof(proc_cpu_entry));
        if (!grown) return;
        *arr = grown;
        *cap = next;
    }
    (*arr)[(*count)++] = *e;
}

static void query_system_affinity_info(uint64_t *sys_mask_out, uint32_t *cpu_count_out) {
    DWORD_PTR proc_mask = 0, sys_mask = 0;
    uint64_t mask = 0;
    if (GetProcessAffinityMask(GetCurrentProcess(), &proc_mask, &sys_mask) && sys_mask != 0) {
        mask = (uint64_t)sys_mask;
    } else {
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        uint32_t n = (uint32_t)si.dwNumberOfProcessors;
        if (n >= 64u) mask = ~0ULL;
        else if (n > 0u) mask = (1ULL << n) - 1ULL;
        else mask = 1ULL;
    }
    if (sys_mask_out) *sys_mask_out = mask;
    if (cpu_count_out) *cpu_count_out = startup_affinity_mask_count_cores(mask);
}

static void perform_scan_processes(startup_service *svc, ver_cache *vc, proc_cpu_tracker *cpu) {
    win_process_list list;
    win_process_list_init(&list);
    char err[256] = { 0 };

    uint64_t default_sys_mask = 0;
    uint32_t logical_cpus = 0;
    query_system_affinity_info(&default_sys_mask, &logical_cpus);

    /* Snapshot current services list to cross-reference hosted services by PID */
    win_service_list svcs_snap;
    win_service_list_init(&svcs_snap);
    EnterCriticalSection(&svc->mu);
    win_service_list_copy(&svcs_snap, &svc->services);
    LeaveCriticalSection(&svc->mu);

    FILETIME ft_sys_idle, ft_sys_kernel, ft_sys_user;
    bool got_sys_times = GetSystemTimes(&ft_sys_idle, &ft_sys_kernel, &ft_sys_user) != FALSE;
    uint64_t sys_idle = got_sys_times ? filetime_to_u64(ft_sys_idle) : 0;
    uint64_t sys_kernel = got_sys_times ? filetime_to_u64(ft_sys_kernel) : 0;
    uint64_t sys_user = got_sys_times ? filetime_to_u64(ft_sys_user) : 0;

    uint64_t sys_total_delta = 0;
    uint64_t sys_idle_delta = 0;
    bool compute_new_delta = false;
    bool has_total_cpu = false;
    float total_cpu_pct = 0.0f;

    if (got_sys_times && cpu && cpu->has_baseline) {
        uint64_t dk = (sys_kernel >= cpu->prev_sys_kernel) ? (sys_kernel - cpu->prev_sys_kernel) : 0;
        uint64_t du = (sys_user >= cpu->prev_sys_user) ? (sys_user - cpu->prev_sys_user) : 0;
        uint64_t di = (sys_idle >= cpu->prev_sys_idle) ? (sys_idle - cpu->prev_sys_idle) : 0;
        sys_total_delta = dk + du;
        sys_idle_delta = di;
        /* Require at least 50ms of aggregate logical-CPU ticks for a stable percentage */
        if (sys_total_delta >= 500000ull) {
            compute_new_delta = true;
            uint64_t active = (sys_total_delta >= sys_idle_delta) ? (sys_total_delta - sys_idle_delta) : 0;
            total_cpu_pct = startup_compute_cpu_percent(active, sys_total_delta);
            has_total_cpu = true;
        }
    }

    proc_cpu_entry *next_entries = NULL;
    size_t next_count = 0, next_cap = 0;

    DWORD self_pid = GetCurrentProcessId();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        format_win32_error(GetLastError(), err, sizeof err);
    } else {
        PROCESSENTRY32W pe;
        memset(&pe, 0, sizeof pe);
        pe.dwSize = sizeof pe;
        if (Process32FirstW(snap, &pe)) {
            do {
                win_process_item it;
                memset(&it, 0, sizeof it);
                it.pid = pe.th32ProcessID;
                it.parent_pid = pe.th32ParentProcessID;
                it.thread_count = pe.cntThreads;
                wide_to_utf8(pe.szExeFile, it.name, sizeof it.name);
                if (!it.name[0] && it.pid == 0) {
                    snprintf(it.name, sizeof it.name, "System Idle Process");
                }
                it.is_self = (it.pid == self_pid);
                it.is_system_critical = startup_is_critical_process(it.pid, it.name);

                if (it.pid != 0) {
                    HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, it.pid);
                    if (hp) {
                        wchar_t wimg[1024] = { 0 };
                        DWORD wlen = (DWORD)(sizeof wimg / sizeof wimg[0]);
                        if (QueryFullProcessImageNameW(hp, 0, wimg, &wlen)) {
                            wide_to_utf8(wimg, it.image_path, sizeof it.image_path);
                        }
                        PROCESS_MEMORY_COUNTERS_EX pmc;
                        memset(&pmc, 0, sizeof pmc);
                        pmc.cb = sizeof pmc;
                        if (GetProcessMemoryInfo(hp, (PROCESS_MEMORY_COUNTERS *)&pmc, sizeof pmc)) {
                            it.working_set_bytes = (uint64_t)pmc.WorkingSetSize;
                            it.private_bytes = (uint64_t)pmc.PrivateUsage;
                        }
                        FILETIME ft_create, ft_exit, ft_kernel, ft_user;
                        if (GetProcessTimes(hp, &ft_create, &ft_exit, &ft_kernel, &ft_user)) {
                            uint64_t create_u64 = filetime_to_u64(ft_create);
                            uint64_t proc_u64 = filetime_to_u64(ft_kernel) + filetime_to_u64(ft_user);
                            it.cpu_time_ms = proc_u64 / 10000ull;

                            const proc_cpu_entry *prev = proc_cpu_tracker_find(cpu, it.pid, create_u64);
                            if (compute_new_delta) {
                                if (prev) {
                                    uint64_t dp = (proc_u64 >= prev->cpu_100ns)
                                        ? (proc_u64 - prev->cpu_100ns) : 0;
                                    it.cpu_percent = startup_compute_cpu_percent(dp, sys_total_delta);
                                } else {
                                    it.cpu_percent = 0.0f;
                                }
                                it.has_cpu_percent = true;
                            } else if (prev && prev->has_last_pct) {
                                it.cpu_percent = prev->last_pct;
                                it.has_cpu_percent = true;
                            }

                            if (!cpu || !cpu->has_baseline || compute_new_delta) {
                                proc_cpu_entry ne = {
                                    .pid = it.pid,
                                    .create_100ns = create_u64,
                                    .cpu_100ns = proc_u64,
                                    .last_pct = it.cpu_percent,
                                    .has_last_pct = it.has_cpu_percent,
                                };
                                proc_cpu_entries_push(&next_entries, &next_count, &next_cap, &ne);
                            }
                        }
                        it.priority_class = (uint32_t)GetPriorityClass(hp);
                        DWORD_PTR proc_aff = 0, sys_aff = 0;
                        if (GetProcessAffinityMask(hp, &proc_aff, &sys_aff)) {
                            it.affinity_mask = (uint64_t)proc_aff;
                            it.system_affinity_mask = (uint64_t)sys_aff;
                        }
                        CloseHandle(hp);
                    }
                }
                if (it.system_affinity_mask == 0) {
                    it.system_affinity_mask = default_sys_mask;
                }

                if (it.image_path[0]) {
                    bool exists = false;
                    ver_cache_lookup(vc, it.image_path, true, true,
                                     it.publisher, sizeof it.publisher,
                                     it.description, sizeof it.description, &exists,
                                     &it.sig_status, it.sig_signer, sizeof it.sig_signer);
                }

                if (it.pid > 4 && svcs_snap.count > 0) {
                    for (size_t s = 0; s < svcs_snap.count; ++s) {
                        if (svcs_snap.items[s].pid == it.pid &&
                            svcs_snap.items[s].state == SVC_STATE_RUNNING) {
                            it.hosted_service_count++;
                            if (svcs_snap.items[s].is_protected) {
                                it.is_system_critical = true;
                            }
                            size_t cur = strlen(it.hosted_services);
                            if (cur + 4 < sizeof it.hosted_services) {
                                if (cur > 0) {
                                    snprintf(it.hosted_services + cur,
                                             sizeof it.hosted_services - cur,
                                             ", %s", svcs_snap.items[s].name);
                                } else {
                                    snprintf(it.hosted_services, sizeof it.hosted_services,
                                             "%s", svcs_snap.items[s].name);
                                }
                            }
                        }
                    }
                }

                it.is_microsoft = it.is_system_critical ||
                                  startup_is_microsoft_publisher(it.publisher, it.image_path);

                win_process_list_push(&list, &it);
            } while (Process32NextW(snap, &pe));
        }
        CloseHandle(snap);
    }

    if (cpu && got_sys_times && (!cpu->has_baseline || compute_new_delta)) {
        free(cpu->entries);
        cpu->entries = next_entries;
        cpu->count = next_count;
        cpu->cap = next_cap;
        cpu->prev_sys_idle = sys_idle;
        cpu->prev_sys_kernel = sys_kernel;
        cpu->prev_sys_user = sys_user;
        cpu->has_baseline = true;
    } else {
        free(next_entries);
    }

    win_service_list_free(&svcs_snap);

    EnterCriticalSection(&svc->mu);
    win_process_list_free(&svc->processes);
    svc->processes = list;
    svc->processes_loaded = true;
    svc->processes_busy = false;
    snprintf(svc->processes_error, sizeof svc->processes_error, "%s", err);
    if (has_total_cpu) {
        svc->total_cpu_percent = total_cpu_pct;
        svc->has_cpu_sample = true;
    }
    svc->system_affinity_mask = default_sys_mask;
    svc->logical_cpu_count = logical_cpus;
    svc->processes_gen++;
    LeaveCriticalSection(&svc->mu);
}

/* ---------------- Mutation Executors ---------------- */

static void exec_toggle_startup(startup_service *svc, const startup_action *act) {
    char msg[256] = { 0 };
    bool ok = false;

    if (act->source == STARTUP_SRC_UWP) {
        wchar_t *wloc = utf8_to_wide_alloc(act->location);
        if (wloc) {
            wchar_t sub[768];
            swprintf(sub, sizeof sub / sizeof sub[0],
                     L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\AppModel\\SystemAppData\\%ls",
                     wloc);
            free(wloc);
            HKEY h = NULL;
            LONG r = RegOpenKeyExW(HKEY_CURRENT_USER, sub, 0, KEY_SET_VALUE, &h);
            if (r == ERROR_SUCCESS) {
                DWORD new_state = act->flag ? 2u : 1u;
                r = RegSetValueExW(h, L"State", 0, REG_DWORD, (const BYTE *)&new_state, sizeof new_state);
                RegCloseKey(h);
                ok = (r == ERROR_SUCCESS);
            }
            if (!ok) {
                char err[128];
                format_win32_error((DWORD)r, err, sizeof err);
                snprintf(msg, sizeof msg, "Could not update %s: %s", act->display_name, err);
            }
        }
    } else {
        const wchar_t *subkey = startup_approved_subkey_w(act->source);
        wchar_t *wval = utf8_to_wide_alloc(act->name);
        if (subkey && wval) {
            HKEY root = startup_source_is_machine(act->source) ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER;
            HKEY h = NULL;
            LONG r = RegCreateKeyExW(root, subkey, 0, NULL, 0,
                                     KEY_SET_VALUE | KEY_WOW64_64KEY, NULL, &h, NULL);
            if (r == ERROR_SUCCESS) {
                FILETIME ft;
                GetSystemTimeAsFileTime(&ft);
                uint64_t ft64 = ((uint64_t)ft.dwHighDateTime << 32) | (uint64_t)ft.dwLowDateTime;
                uint8_t blob[12];
                startup_approved_build(act->flag, ft64, blob);
                r = RegSetValueExW(h, wval, 0, REG_BINARY, blob, sizeof blob);
                RegCloseKey(h);
                ok = (r == ERROR_SUCCESS);
            }
            if (!ok) {
                char err[128];
                format_win32_error((DWORD)r, err, sizeof err);
                snprintf(msg, sizeof msg, "Could not update %s: %s", act->display_name, err);
            }
        }
        free(wval);
    }

    if (ok) {
        snprintf(msg, sizeof msg, "%s startup item \"%s\".",
                 act->flag ? "Enabled" : "Disabled", act->display_name);
        app_log_info("%s", msg);
        push_event(svc, STARTUP_EVENT_OK, msg);
    } else {
        if (!msg[0]) snprintf(msg, sizeof msg, "Failed to update startup item \"%s\".", act->display_name);
        app_log_warn("%s", msg);
        push_event(svc, STARTUP_EVENT_ERROR, msg);
    }
    winkit_history_record("Startup", "startup",
                          act->flag ? "Enable Startup Entry" : "Disable Startup Entry",
                          ok ? act->display_name : msg,
                          "Toggle back in Startup & Services > Startup", ok);
}

static void exec_add_startup(startup_service *svc, const startup_action *act) {
    char msg[256] = { 0 };
    bool machine = act->flag;
    HKEY root = machine ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER;
    static const wchar_t *k_run = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
    static const wchar_t *k_appr = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";

    wchar_t *wname = utf8_to_wide_alloc(act->name);
    wchar_t *wcmd = utf8_to_wide_alloc(act->command);
    bool ok = false;
    LONG r = ERROR_INVALID_PARAMETER;

    if (wname && wcmd) {
        HKEY h = NULL;
        r = RegCreateKeyExW(root, k_run, 0, NULL, 0, KEY_SET_VALUE | KEY_WOW64_64KEY, NULL, &h, NULL);
        if (r == ERROR_SUCCESS) {
            DWORD bytes = (DWORD)((wcslen(wcmd) + 1) * sizeof(wchar_t));
            r = RegSetValueExW(h, wname, 0, REG_SZ, (const BYTE *)wcmd, bytes);
            RegCloseKey(h);
            if (r == ERROR_SUCCESS) {
                ok = true;
                HKEY ha = NULL;
                if (RegCreateKeyExW(root, k_appr, 0, NULL, 0,
                                    KEY_SET_VALUE | KEY_WOW64_64KEY, NULL, &ha, NULL) == ERROR_SUCCESS) {
                    uint8_t blob[12];
                    startup_approved_build(true, 0, blob);
                    RegSetValueExW(ha, wname, 0, REG_BINARY, blob, sizeof blob);
                    RegCloseKey(ha);
                }
            }
        }
    }
    free(wname);
    free(wcmd);

    if (ok) {
        snprintf(msg, sizeof msg, "Added startup entry \"%s\" (%s).",
                 act->name, machine ? "All Users" : "Current User");
        app_log_info("%s", msg);
        push_event(svc, STARTUP_EVENT_OK, msg);
    } else {
        char err[128];
        format_win32_error((DWORD)r, err, sizeof err);
        snprintf(msg, sizeof msg, "Could not add startup entry \"%s\": %s", act->name, err);
        app_log_warn("%s", msg);
        push_event(svc, STARTUP_EVENT_ERROR, msg);
    }
    winkit_history_record("Startup", "startup", "Add Startup Entry",
                          msg, "Remove entry in Startup & Services > Startup", ok);
}

static void exec_delete_startup(startup_service *svc, const startup_action *act) {
    char msg[256] = { 0 };
    bool ok = false;
    DWORD err_code = ERROR_INVALID_PARAMETER;
    const char *hist_action = "Remove Startup Entry";
    const char *undo_hint = "Re-add entry in Startup & Services > Startup";

    if (act->source == STARTUP_SRC_WINLOGON) {
        snprintf(msg, sizeof msg, "Refused to remove protected Winlogon entry \"%s\".", act->display_name);
        app_log_warn("%s", msg);
        push_event(svc, STARTUP_EVENT_WARN, msg);
        winkit_history_record("Startup", "startup", hist_action, msg, "", false);
        return;
    }

    if (startup_source_is_folder(act->source)) {
        undo_hint = "Restore shortcut from Windows Recycle Bin";
        char full[1024];
        snprintf(full, sizeof full, "%s\\%s", act->location, act->name);
        wchar_t *wfull = utf8_to_wide_alloc(full);
        if (wfull) {
            size_t wlen = wcslen(wfull);
            wchar_t *double_nul = calloc(wlen + 2, sizeof(wchar_t));
            if (double_nul) {
                memcpy(double_nul, wfull, wlen * sizeof(wchar_t));
                SHFILEOPSTRUCTW op;
                memset(&op, 0, sizeof op);
                op.wFunc = FO_DELETE;
                op.pFrom = double_nul;
                op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT;
                int res = SHFileOperationW(&op);
                ok = (res == 0 && !op.fAnyOperationsAborted);
                if (!ok) err_code = (DWORD)res;
                free(double_nul);
            }
            free(wfull);
        }
    } else if (act->source == STARTUP_SRC_IFEO) {
        hist_action = "Remove IFEO Debugger";
        undo_hint = "Recreate Debugger value under Image File Execution Options if needed";
        if (act->name[0] && !strchr(act->name, '\\') && !strchr(act->name, '/')) {
            wchar_t *wexe = utf8_to_wide_alloc(act->name);
            if (wexe) {
                wchar_t sub[512];
                swprintf(sub, sizeof sub / sizeof sub[0],
                         L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Image File Execution Options\\%ls",
                         wexe);
                free(wexe);
                HKEY h = NULL;
                LONG r = RegOpenKeyExW(HKEY_LOCAL_MACHINE, sub, 0, KEY_SET_VALUE | KEY_WOW64_64KEY, &h);
                if (r == ERROR_SUCCESS) {
                    r = RegDeleteValueW(h, L"Debugger");
                    RegCloseKey(h);
                    ok = (r == ERROR_SUCCESS);
                    err_code = (DWORD)r;
                } else {
                    err_code = (DWORD)r;
                }
            }
        }
    } else if (act->source == STARTUP_SRC_BHO) {
        hist_action = "Remove Browser Helper Object";
        undo_hint = "Reinstall browser extension if needed";
        if (act->name[0] == '{' && !strchr(act->name, '\\') && !strchr(act->name, '/')) {
            REGSAM wow = winkit_str_contains_ci(act->location, "WOW6432Node")
                ? KEY_WOW64_32KEY : KEY_WOW64_64KEY;
            wchar_t *wclsid = utf8_to_wide_alloc(act->name);
            if (wclsid) {
                static const wchar_t *k_bho =
                    L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Browser Helper Objects";
                HKEY h = NULL;
                LONG r = RegOpenKeyExW(HKEY_LOCAL_MACHINE, k_bho, 0,
                                       DELETE | KEY_ENUMERATE_SUB_KEYS | KEY_QUERY_VALUE | KEY_SET_VALUE | wow,
                                       &h);
                if (r == ERROR_SUCCESS) {
                    r = RegDeleteTreeW(h, wclsid);
                    RegCloseKey(h);
                    ok = (r == ERROR_SUCCESS);
                    err_code = (DWORD)r;
                } else {
                    err_code = (DWORD)r;
                }
                free(wclsid);
            }
        }
    } else if (startup_source_is_registry(act->source)) {
        HKEY root = startup_source_is_machine(act->source) ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER;
        REGSAM wow = (act->source == STARTUP_SRC_HKLM_RUN32 || act->source == STARTUP_SRC_HKLM_RUN_ONCE32)
            ? KEY_WOW64_32KEY : KEY_WOW64_64KEY;
        const wchar_t *subkey = (act->source == STARTUP_SRC_HKCU_RUN_ONCE ||
                                 act->source == STARTUP_SRC_HKLM_RUN_ONCE ||
                                 act->source == STARTUP_SRC_HKLM_RUN_ONCE32)
            ? L"Software\\Microsoft\\Windows\\CurrentVersion\\RunOnce"
            : L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

        wchar_t *wval = utf8_to_wide_alloc(act->name);
        if (wval) {
            HKEY h = NULL;
            LONG r = RegOpenKeyExW(root, subkey, 0, KEY_SET_VALUE | wow, &h);
            if (r == ERROR_SUCCESS) {
                r = RegDeleteValueW(h, wval);
                RegCloseKey(h);
                ok = (r == ERROR_SUCCESS);
                err_code = (DWORD)r;
            } else {
                err_code = (DWORD)r;
            }

            if (ok) {
                const wchar_t *asub = startup_approved_subkey_w(act->source);
                if (asub) {
                    HKEY ha = NULL;
                    if (RegOpenKeyExW(root, asub, 0, KEY_SET_VALUE | KEY_WOW64_64KEY, &ha) == ERROR_SUCCESS) {
                        RegDeleteValueW(ha, wval);
                        RegCloseKey(ha);
                    }
                }
            }
            free(wval);
        }
    }

    if (ok) {
        snprintf(msg, sizeof msg, "Removed startup entry \"%s\".", act->display_name);
        app_log_info("%s", msg);
        push_event(svc, STARTUP_EVENT_OK, msg);
    } else {
        char err[128];
        format_win32_error(err_code, err, sizeof err);
        snprintf(msg, sizeof msg, "Could not remove \"%s\": %s", act->display_name, err);
        app_log_warn("%s", msg);
        push_event(svc, STARTUP_EVENT_ERROR, msg);
    }
    winkit_history_record("Startup", "startup", hist_action, msg, undo_hint, ok);
}

static bool open_task_by_full_path(ITaskService **ts_out, ITaskFolder **folder_out,
                                   IRegisteredTask **task_out, const char *full_path,
                                   HRESULT *hr_out) {
    *ts_out = NULL;
    if (folder_out) *folder_out = NULL;
    if (task_out) *task_out = NULL;

    ITaskService *ts = NULL;
    HRESULT hr = CoCreateInstance(&CLSID_TaskScheduler, NULL, CLSCTX_INPROC_SERVER,
                                  &IID_ITaskService, (void **)&ts);
    if (FAILED(hr) || !ts) {
        if (hr_out) *hr_out = hr;
        return false;
    }
    VARIANT empty;
    VariantInit(&empty);
    hr = ITaskService_Connect(ts, empty, empty, empty, empty);
    if (FAILED(hr)) {
        ITaskService_Release(ts);
        if (hr_out) *hr_out = hr;
        return false;
    }

    /* Split full_path into folder + task name */
    char fpath[320] = "\\";
    char tname[260] = { 0 };
    const char *last_slash = strrchr(full_path, '\\');
    if (last_slash) {
        if (last_slash == full_path) {
            snprintf(fpath, sizeof fpath, "\\");
        } else {
            size_t flen = (size_t)(last_slash - full_path);
            if (flen >= sizeof fpath) flen = sizeof fpath - 1;
            memcpy(fpath, full_path, flen);
            fpath[flen] = '\0';
        }
        snprintf(tname, sizeof tname, "%s", last_slash + 1);
    } else {
        snprintf(tname, sizeof tname, "%s", full_path);
    }

    wchar_t *wf = utf8_to_wide_alloc(fpath);
    wchar_t *wt = utf8_to_wide_alloc(tname);
    BSTR bf = wf ? SysAllocString(wf) : NULL;
    BSTR bt = wt ? SysAllocString(wt) : NULL;
    free(wf);
    free(wt);

    ITaskFolder *folder = NULL;
    hr = bf ? ITaskService_GetFolder(ts, bf, &folder) : E_OUTOFMEMORY;
    if (bf) SysFreeString(bf);
    if (FAILED(hr) || !folder) {
        if (bt) SysFreeString(bt);
        ITaskService_Release(ts);
        if (hr_out) *hr_out = hr;
        return false;
    }

    if (task_out) {
        IRegisteredTask *rt = NULL;
        hr = bt ? ITaskFolder_GetTask(folder, bt, &rt) : E_OUTOFMEMORY;
        if (bt) SysFreeString(bt);
        if (FAILED(hr) || !rt) {
            ITaskFolder_Release(folder);
            ITaskService_Release(ts);
            if (hr_out) *hr_out = hr;
            return false;
        }
        *task_out = rt;
    } else if (bt) {
        SysFreeString(bt);
    }

    *ts_out = ts;
    if (folder_out) *folder_out = folder;
    else ITaskFolder_Release(folder);
    if (hr_out) *hr_out = S_OK;
    return true;
}

static void exec_task_action(startup_service *svc, const startup_action *act) {
    char msg[256] = { 0 };
    HRESULT hr = E_FAIL;
    ITaskService *ts = NULL;
    ITaskFolder *folder = NULL;
    IRegisteredTask *rt = NULL;

    if (act->kind == ACT_TASK_DELETE) {
        if (open_task_by_full_path(&ts, &folder, NULL, act->full_path, &hr)) {
            wchar_t *wn = utf8_to_wide_alloc(act->name);
            BSTR bn = wn ? SysAllocString(wn) : NULL;
            free(wn);
            hr = bn ? ITaskFolder_DeleteTask(folder, bn, 0) : E_OUTOFMEMORY;
            if (bn) SysFreeString(bn);
            ITaskFolder_Release(folder);
            ITaskService_Release(ts);
        }
        if (SUCCEEDED(hr)) {
            snprintf(msg, sizeof msg, "Deleted scheduled task \"%s\".", act->name);
            app_log_info("%s", msg);
            push_event(svc, STARTUP_EVENT_OK, msg);
        } else {
            snprintf(msg, sizeof msg, "Could not delete task \"%s\" (0x%08lX).",
                     act->name, (unsigned long)hr);
            app_log_warn("%s", msg);
            push_event(svc, STARTUP_EVENT_ERROR, msg);
        }
        winkit_history_record("Startup", "startup", "Delete Scheduled Task",
                              SUCCEEDED(hr) ? act->full_path : msg, "", SUCCEEDED(hr));
        return;
    }

    if (open_task_by_full_path(&ts, NULL, &rt, act->full_path, &hr)) {
        if (act->kind == ACT_TASK_ENABLE) {
            hr = IRegisteredTask_put_Enabled(rt, act->flag ? VARIANT_TRUE : VARIANT_FALSE);
        } else if (act->kind == ACT_TASK_RUN) {
            VARIANT empty;
            VariantInit(&empty);
            IRunningTask *running = NULL;
            hr = IRegisteredTask_Run(rt, empty, &running);
            if (running) IRunningTask_Release(running);
        } else if (act->kind == ACT_TASK_STOP) {
            hr = IRegisteredTask_Stop(rt, 0);
        }
        IRegisteredTask_Release(rt);
        ITaskService_Release(ts);
    }

    const char *hist_action = (act->kind == ACT_TASK_ENABLE)
        ? (act->flag ? "Enable Scheduled Task" : "Disable Scheduled Task")
        : (act->kind == ACT_TASK_RUN) ? "Run Scheduled Task" : "Stop Scheduled Task";
    if (SUCCEEDED(hr)) {
        const char *verb = (act->kind == ACT_TASK_ENABLE) ? (act->flag ? "Enabled" : "Disabled")
                         : (act->kind == ACT_TASK_RUN)    ? "Started"
                                                          : "Stopped";
        snprintf(msg, sizeof msg, "%s scheduled task \"%s\".", verb, act->name);
        app_log_info("%s", msg);
        push_event(svc, STARTUP_EVENT_OK, msg);
    } else {
        snprintf(msg, sizeof msg, "Task action failed for \"%s\" (0x%08lX)%s.",
                 act->name, (unsigned long)hr,
                 (hr == E_ACCESSDENIED || hr == HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED))
                     ? " — Administrator privileges required" : "");
        app_log_warn("%s", msg);
        push_event(svc, STARTUP_EVENT_ERROR, msg);
    }
    winkit_history_record("Startup", "startup", hist_action,
                          SUCCEEDED(hr) ? act->full_path : msg,
                          act->kind == ACT_TASK_ENABLE
                              ? "Toggle back in Startup & Services > Tasks" : "",
                          SUCCEEDED(hr));
}

static bool wait_service_state(SC_HANDLE hsvc, DWORD target_state, DWORD timeout_ms) {
    ULONGLONG start = GetTickCount64();
    SERVICE_STATUS_PROCESS ssp;
    DWORD needed = 0;
    for (;;) {
        memset(&ssp, 0, sizeof ssp);
        if (!QueryServiceStatusEx(hsvc, SC_STATUS_PROCESS_INFO, (LPBYTE)&ssp, sizeof ssp, &needed)) {
            return false;
        }
        if (ssp.dwCurrentState == target_state) return true;
        if (GetTickCount64() - start >= timeout_ms) return false;
        Sleep(150);
    }
}

static void exec_win_service_action(startup_service *svc, const startup_action *act) {
    char msg[256] = { 0 };
    wchar_t *wsvc = utf8_to_wide_alloc(act->name);
    if (!wsvc) return;

    const char *hist_action = (act->kind == ACT_SVC_START)   ? "Start Windows Service"
                            : (act->kind == ACT_SVC_STOP)    ? "Stop Windows Service"
                            : (act->kind == ACT_SVC_RESTART) ? "Restart Windows Service"
                                                             : "Change Service Startup Type";
    const char *undo_hint = (act->kind == ACT_SVC_START)   ? "Stop service in Startup & Services > Services"
                          : (act->kind == ACT_SVC_STOP)    ? "Start service in Startup & Services > Services"
                          : (act->kind == ACT_SVC_SET_START_TYPE)
                                                           ? "Revert Startup Type in Startup & Services > Services"
                                                           : "";

    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (!scm) {
        char err[128];
        format_win32_error(GetLastError(), err, sizeof err);
        snprintf(msg, sizeof msg, "Could not open Service Control Manager: %s", err);
        push_event(svc, STARTUP_EVENT_ERROR, msg);
        winkit_history_record("Startup", "startup", hist_action, msg, "", false);
        free(wsvc);
        return;
    }

    DWORD access = SERVICE_QUERY_STATUS;
    if (act->kind == ACT_SVC_START) access |= SERVICE_START;
    else if (act->kind == ACT_SVC_STOP) access |= SERVICE_STOP;
    else if (act->kind == ACT_SVC_RESTART) access |= SERVICE_START | SERVICE_STOP;
    else if (act->kind == ACT_SVC_SET_START_TYPE) access |= SERVICE_CHANGE_CONFIG;

    SC_HANDLE hsvc = OpenServiceW(scm, wsvc, access);
    if (!hsvc) {
        DWORD err_code = GetLastError();
        char err[128];
        format_win32_error(err_code, err, sizeof err);
        snprintf(msg, sizeof msg, "Could not open service \"%s\": %s", act->display_name, err);
        push_event(svc, STARTUP_EVENT_ERROR, msg);
        winkit_history_record("Startup", "startup", hist_action, msg, "", false);
        CloseServiceHandle(scm);
        free(wsvc);
        return;
    }

    bool ok = false;
    DWORD err_code = ERROR_SUCCESS;

    if (act->kind == ACT_SVC_START) {
        if (StartServiceW(hsvc, 0, NULL)) {
            (void)wait_service_state(hsvc, SERVICE_RUNNING, 8000);
            ok = true;
        } else {
            err_code = GetLastError();
            if (err_code == ERROR_SERVICE_ALREADY_RUNNING) ok = true;
        }
        if (ok) snprintf(msg, sizeof msg, "Started service \"%s\".", act->display_name);
    } else if (act->kind == ACT_SVC_STOP) {
        SERVICE_STATUS ss;
        memset(&ss, 0, sizeof ss);
        if (ControlService(hsvc, SERVICE_CONTROL_STOP, &ss)) {
            (void)wait_service_state(hsvc, SERVICE_STOPPED, 10000);
            ok = true;
        } else {
            err_code = GetLastError();
            if (err_code == ERROR_SERVICE_NOT_ACTIVE) ok = true;
        }
        if (ok) snprintf(msg, sizeof msg, "Stopped service \"%s\".", act->display_name);
    } else if (act->kind == ACT_SVC_RESTART) {
        SERVICE_STATUS ss;
        memset(&ss, 0, sizeof ss);
        bool stop_ok = ControlService(hsvc, SERVICE_CONTROL_STOP, &ss) ||
                       GetLastError() == ERROR_SERVICE_NOT_ACTIVE;
        if (stop_ok) {
            (void)wait_service_state(hsvc, SERVICE_STOPPED, 10000);
            if (StartServiceW(hsvc, 0, NULL) || GetLastError() == ERROR_SERVICE_ALREADY_RUNNING) {
                (void)wait_service_state(hsvc, SERVICE_RUNNING, 8000);
                ok = true;
                snprintf(msg, sizeof msg, "Restarted service \"%s\".", act->display_name);
            } else {
                err_code = GetLastError();
            }
        } else {
            err_code = GetLastError();
        }
    } else if (act->kind == ACT_SVC_SET_START_TYPE) {
        DWORD win_start = SERVICE_NO_CHANGE;
        bool delayed = false;
        switch (act->start_type) {
        case SVC_START_AUTO:         win_start = SERVICE_AUTO_START; delayed = false; break;
        case SVC_START_AUTO_DELAYED: win_start = SERVICE_AUTO_START; delayed = true; break;
        case SVC_START_MANUAL:       win_start = SERVICE_DEMAND_START; delayed = false; break;
        case SVC_START_DISABLED:     win_start = SERVICE_DISABLED; delayed = false; break;
        default: break;
        }
        if (win_start != SERVICE_NO_CHANGE) {
            if (ChangeServiceConfigW(hsvc, SERVICE_NO_CHANGE, win_start, SERVICE_NO_CHANGE,
                                     NULL, NULL, NULL, NULL, NULL, NULL, NULL)) {
                if (win_start == SERVICE_AUTO_START) {
                    SERVICE_DELAYED_AUTO_START_INFO dinfo;
                    dinfo.fDelayedAutostart = delayed ? TRUE : FALSE;
                    (void)ChangeServiceConfig2W(hsvc, SERVICE_CONFIG_DELAYED_AUTO_START_INFO, &dinfo);
                }
                ok = true;
                snprintf(msg, sizeof msg, "Set \"%s\" startup type to %s.",
                         act->display_name, win_service_start_label(act->start_type));
            } else {
                err_code = GetLastError();
            }
        }
    }

    CloseServiceHandle(hsvc);
    CloseServiceHandle(scm);
    free(wsvc);

    if (ok) {
        app_log_info("%s", msg);
        push_event(svc, STARTUP_EVENT_OK, msg);
    } else {
        char err[128];
        format_win32_error(err_code, err, sizeof err);
        snprintf(msg, sizeof msg, "Service operation failed for \"%s\": %s", act->display_name, err);
        app_log_warn("%s", msg);
        push_event(svc, STARTUP_EVENT_ERROR, msg);
    }
    winkit_history_record("Startup", "startup", hist_action, msg, undo_hint, ok);
}

static void exec_process_kill(startup_service *svc, const startup_action *act) {
    char msg[256] = { 0 };
    if (act->pid == 0 || act->pid == 4 || act->pid == GetCurrentProcessId() ||
        startup_is_critical_process(act->pid, act->name)) {
        snprintf(msg, sizeof msg, "Refused to terminate protected system process \"%s\" (PID %u).",
                 act->name, act->pid);
        push_event(svc, STARTUP_EVENT_WARN, msg);
        winkit_history_record("Startup", "startup", "End Process", msg, "", false);
        return;
    }

    HANDLE hp = OpenProcess(PROCESS_TERMINATE, FALSE, act->pid);
    if (!hp) {
        char err[128];
        format_win32_error(GetLastError(), err, sizeof err);
        snprintf(msg, sizeof msg, "Could not end \"%s\" (PID %u): %s", act->name, act->pid, err);
        push_event(svc, STARTUP_EVENT_ERROR, msg);
        winkit_history_record("Startup", "startup", "End Process", msg, "", false);
        return;
    }
    BOOL ok = TerminateProcess(hp, 1);
    DWORD err_code = ok ? 0 : GetLastError();
    CloseHandle(hp);

    if (ok) {
        snprintf(msg, sizeof msg, "Ended process \"%s\" (PID %u).", act->name, act->pid);
        app_log_info("%s", msg);
        push_event(svc, STARTUP_EVENT_OK, msg);
    } else {
        char err[128];
        format_win32_error(err_code, err, sizeof err);
        snprintf(msg, sizeof msg, "Failed to end \"%s\" (PID %u): %s", act->name, act->pid, err);
        app_log_warn("%s", msg);
        push_event(svc, STARTUP_EVENT_ERROR, msg);
    }
    winkit_history_record("Startup", "startup", "End Process", msg,
                          "Restart the closed application if needed", ok != FALSE);
}

static void exec_process_kill_tree(startup_service *svc, const startup_action *act) {
    char msg[256] = { 0 };
    DWORD self_pid = GetCurrentProcessId();
    if (act->pid == 0 || act->pid == 4 || act->pid == self_pid ||
        startup_is_critical_process(act->pid, act->name)) {
        snprintf(msg, sizeof msg, "Refused to terminate protected process tree \"%s\" (PID %u).",
                 act->name, act->pid);
        push_event(svc, STARTUP_EVENT_WARN, msg);
        winkit_history_record("Startup", "startup", "Kill Process Tree", msg, "", false);
        return;
    }

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        char err[128];
        format_win32_error(GetLastError(), err, sizeof err);
        snprintf(msg, sizeof msg, "Could not snapshot process tree for \"%s\": %s", act->name, err);
        push_event(svc, STARTUP_EVENT_ERROR, msg);
        winkit_history_record("Startup", "startup", "Kill Process Tree", msg, "", false);
        return;
    }

    startup_pid_node *nodes = NULL;
    size_t node_count = 0, node_cap = 0;
    PROCESSENTRY32W pe;
    memset(&pe, 0, sizeof pe);
    pe.dwSize = sizeof pe;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (node_count >= node_cap) {
                size_t next_cap = node_cap ? node_cap * 2 : 256;
                startup_pid_node *grown = realloc(nodes, next_cap * sizeof(startup_pid_node));
                if (!grown) break;
                nodes = grown;
                node_cap = next_cap;
            }
            startup_pid_node *n = &nodes[node_count++];
            memset(n, 0, sizeof *n);
            n->pid = pe.th32ProcessID;
            n->parent_pid = pe.th32ParentProcessID;
            wide_to_utf8(pe.szExeFile, n->name, sizeof n->name);
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);

    uint32_t *pids = node_count > 0 ? malloc(node_count * sizeof(uint32_t)) : NULL;
    size_t kill_count = pids
        ? startup_collect_descendant_pids(nodes, node_count, act->pid, self_pid, pids, node_count)
        : 0;

    if (kill_count == 0) {
        free(pids);
        free(nodes);
        snprintf(msg, sizeof msg, "Process \"%s\" (PID %u) is protected or no longer running.",
                 act->name, act->pid);
        push_event(svc, STARTUP_EVENT_WARN, msg);
        winkit_history_record("Startup", "startup", "Kill Process Tree", msg, "", false);
        return;
    }

    size_t killed = 0;
    size_t failed = 0;
    DWORD last_err = ERROR_SUCCESS;
    for (size_t i = 0; i < kill_count; ++i) {
        uint32_t target_pid = pids[i];
        if (target_pid == 0 || target_pid == 4 || target_pid == self_pid) continue;
        HANDLE hp = OpenProcess(PROCESS_TERMINATE, FALSE, target_pid);
        if (!hp) {
            DWORD e = GetLastError();
            if (e != ERROR_INVALID_PARAMETER) {
                failed++;
                last_err = e;
            }
            continue;
        }
        if (TerminateProcess(hp, 1)) {
            killed++;
        } else {
            failed++;
            last_err = GetLastError();
        }
        CloseHandle(hp);
    }

    free(pids);
    free(nodes);

    bool ok = (killed > 0 && failed == 0);
    if (ok) {
        snprintf(msg, sizeof msg, "Ended process tree for \"%s\" (PID %u, %zu process%s).",
                 act->name, act->pid, killed, killed == 1 ? "" : "es");
        app_log_info("%s", msg);
        push_event(svc, STARTUP_EVENT_OK, msg);
    } else if (killed > 0) {
        snprintf(msg, sizeof msg, "Partially ended tree for \"%s\" (%zu ended, %zu failed).",
                 act->name, killed, failed);
        app_log_warn("%s", msg);
        push_event(svc, STARTUP_EVENT_WARN, msg);
    } else {
        char err[128];
        format_win32_error(last_err, err, sizeof err);
        snprintf(msg, sizeof msg, "Could not end process tree for \"%s\" (PID %u): %s",
                 act->name, act->pid, err);
        app_log_warn("%s", msg);
        push_event(svc, STARTUP_EVENT_ERROR, msg);
    }
    winkit_history_record("Startup", "startup", "Kill Process Tree", msg,
                          "Restart the closed application if needed", ok);
}

static void exec_process_set_priority(startup_service *svc, const startup_action *act) {
    char msg[256] = { 0 };
    if (act->pid <= 4 || !startup_priority_class_is_allowed(act->priority_class)) {
        snprintf(msg, sizeof msg, "Refused to set priority for \"%s\" (PID %u).", act->name, act->pid);
        push_event(svc, STARTUP_EVENT_WARN, msg);
        winkit_history_record("Startup", "startup", "Set Process Priority", msg, "", false);
        return;
    }

    HANDLE hp = OpenProcess(PROCESS_SET_INFORMATION, FALSE, act->pid);
    if (!hp) {
        char err[128];
        format_win32_error(GetLastError(), err, sizeof err);
        snprintf(msg, sizeof msg, "Could not change priority for \"%s\" (PID %u): %s",
                 act->name, act->pid, err);
        push_event(svc, STARTUP_EVENT_ERROR, msg);
        winkit_history_record("Startup", "startup", "Set Process Priority", msg, "", false);
        return;
    }

    BOOL ok = SetPriorityClass(hp, (DWORD)act->priority_class);
    DWORD err_code = ok ? 0 : GetLastError();
    CloseHandle(hp);

    if (ok) {
        snprintf(msg, sizeof msg, "Set priority of \"%s\" (PID %u) to %s.",
                 act->name, act->pid, startup_priority_class_label(act->priority_class));
        app_log_info("%s", msg);
        push_event(svc, STARTUP_EVENT_OK, msg);
    } else {
        char err[128];
        format_win32_error(err_code, err, sizeof err);
        snprintf(msg, sizeof msg, "Failed to set priority for \"%s\" (PID %u): %s",
                 act->name, act->pid, err);
        app_log_warn("%s", msg);
        push_event(svc, STARTUP_EVENT_ERROR, msg);
    }
    winkit_history_record("Startup", "startup", "Set Process Priority", msg,
                          "Reset priority to Normal in Startup & Services > Processes", ok != FALSE);
}

static void exec_process_set_affinity(startup_service *svc, const startup_action *act) {
    char msg[256] = { 0 };
    if (act->pid <= 4 || act->affinity_mask == 0) {
        snprintf(msg, sizeof msg, "Invalid CPU affinity request for \"%s\" (PID %u).",
                 act->name, act->pid);
        push_event(svc, STARTUP_EVENT_WARN, msg);
        winkit_history_record("Startup", "startup", "Set CPU Affinity", msg, "", false);
        return;
    }

    HANDLE hp = OpenProcess(PROCESS_SET_INFORMATION | PROCESS_QUERY_LIMITED_INFORMATION,
                            FALSE, act->pid);
    if (!hp) {
        char err[128];
        format_win32_error(GetLastError(), err, sizeof err);
        snprintf(msg, sizeof msg, "Could not change CPU affinity for \"%s\" (PID %u): %s",
                 act->name, act->pid, err);
        push_event(svc, STARTUP_EVENT_ERROR, msg);
        winkit_history_record("Startup", "startup", "Set CPU Affinity", msg, "", false);
        return;
    }

    DWORD_PTR cur_mask = 0, sys_mask = 0;
    uint64_t valid_sys_mask = 0;
    if (GetProcessAffinityMask(hp, &cur_mask, &sys_mask) && sys_mask != 0) {
        valid_sys_mask = (uint64_t)sys_mask;
    } else {
        query_system_affinity_info(&valid_sys_mask, NULL);
    }

    if (!startup_affinity_mask_is_valid(act->affinity_mask, valid_sys_mask)) {
        CloseHandle(hp);
        snprintf(msg, sizeof msg,
                 "Invalid CPU affinity mask (0x%llX) for \"%s\" (available: 0x%llX).",
                 (unsigned long long)act->affinity_mask, act->name,
                 (unsigned long long)valid_sys_mask);
        push_event(svc, STARTUP_EVENT_ERROR, msg);
        winkit_history_record("Startup", "startup", "Set CPU Affinity", msg, "", false);
        return;
    }

    BOOL ok = SetProcessAffinityMask(hp, (DWORD_PTR)act->affinity_mask);
    DWORD err_code = ok ? 0 : GetLastError();
    CloseHandle(hp);

    if (ok) {
        char aff_buf[64];
        startup_format_affinity_mask(act->affinity_mask, valid_sys_mask, aff_buf, sizeof aff_buf);
        snprintf(msg, sizeof msg, "Set CPU affinity of \"%s\" (PID %u) to %s.",
                 act->name, act->pid, aff_buf);
        app_log_info("%s", msg);
        push_event(svc, STARTUP_EVENT_OK, msg);
    } else {
        char err[128];
        format_win32_error(err_code, err, sizeof err);
        snprintf(msg, sizeof msg, "Failed to set CPU affinity for \"%s\" (PID %u): %s",
                 act->name, act->pid, err);
        app_log_warn("%s", msg);
        push_event(svc, STARTUP_EVENT_ERROR, msg);
    }
    winkit_history_record("Startup", "startup", "Set CPU Affinity", msg,
                          "Reset to All Cores in Startup & Services > Processes", ok != FALSE);
}

/* ---------------- Worker Thread ---------------- */

static DWORD WINAPI worker_thread_proc(LPVOID param) {
    startup_service *svc = (startup_service *)param;
    HRESULT hr_co = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    bool did_co = SUCCEEDED(hr_co);

    ver_cache vc;
    ver_cache_init(&vc);

    proc_cpu_tracker cpu_tracker;
    memset(&cpu_tracker, 0, sizeof cpu_tracker);

    for (;;) {
        startup_action act;
        memset(&act, 0, sizeof act);
        bool has_action = false;
        bool do_startup = false, do_tasks = false, do_services = false, do_processes = false;

        EnterCriticalSection(&svc->mu);
        if (svc->shutdown) {
            LeaveCriticalSection(&svc->mu);
            break;
        }
        if (svc->action_count > 0) {
            act = svc->actions[svc->action_head];
            svc->action_head = (svc->action_head + 1) % STARTUP_ACTION_CAP;
            svc->action_count--;
            svc->action_busy = true;
            snprintf(svc->active_action_label, sizeof svc->active_action_label, "%s", act.label);
            has_action = true;
        } else if (svc->scan_startup_req) {
            svc->scan_startup_req = false;
            svc->startup_busy = true;
            do_startup = true;
        } else if (svc->scan_services_req) {
            svc->scan_services_req = false;
            svc->services_busy = true;
            do_services = true;
        } else if (svc->scan_tasks_req) {
            svc->scan_tasks_req = false;
            svc->tasks_busy = true;
            do_tasks = true;
        } else if (svc->scan_processes_req) {
            svc->scan_processes_req = false;
            svc->processes_busy = true;
            do_processes = true;
        }
        LeaveCriticalSection(&svc->mu);

        if (has_action) {
            switch (act.kind) {
            case ACT_TOGGLE_STARTUP:
                exec_toggle_startup(svc, &act);
                EnterCriticalSection(&svc->mu);
                svc->scan_startup_req = true;
                LeaveCriticalSection(&svc->mu);
                break;
            case ACT_ADD_STARTUP:
                exec_add_startup(svc, &act);
                EnterCriticalSection(&svc->mu);
                svc->scan_startup_req = true;
                LeaveCriticalSection(&svc->mu);
                break;
            case ACT_DELETE_STARTUP:
                exec_delete_startup(svc, &act);
                EnterCriticalSection(&svc->mu);
                svc->scan_startup_req = true;
                LeaveCriticalSection(&svc->mu);
                break;
            case ACT_TASK_ENABLE:
            case ACT_TASK_RUN:
            case ACT_TASK_STOP:
            case ACT_TASK_DELETE:
                exec_task_action(svc, &act);
                EnterCriticalSection(&svc->mu);
                svc->scan_tasks_req = true;
                LeaveCriticalSection(&svc->mu);
                break;
            case ACT_SVC_START:
            case ACT_SVC_STOP:
            case ACT_SVC_RESTART:
            case ACT_SVC_SET_START_TYPE:
                exec_win_service_action(svc, &act);
                EnterCriticalSection(&svc->mu);
                svc->scan_services_req = true;
                if (svc->processes_loaded) svc->scan_processes_req = true;
                LeaveCriticalSection(&svc->mu);
                break;
            case ACT_PROC_KILL:
                exec_process_kill(svc, &act);
                Sleep(150);
                EnterCriticalSection(&svc->mu);
                svc->scan_processes_req = true;
                LeaveCriticalSection(&svc->mu);
                break;
            case ACT_PROC_KILL_TREE:
                exec_process_kill_tree(svc, &act);
                Sleep(150);
                EnterCriticalSection(&svc->mu);
                svc->scan_processes_req = true;
                LeaveCriticalSection(&svc->mu);
                break;
            case ACT_PROC_SET_PRIORITY:
                exec_process_set_priority(svc, &act);
                EnterCriticalSection(&svc->mu);
                svc->scan_processes_req = true;
                LeaveCriticalSection(&svc->mu);
                break;
            case ACT_PROC_SET_AFFINITY:
                exec_process_set_affinity(svc, &act);
                EnterCriticalSection(&svc->mu);
                svc->scan_processes_req = true;
                LeaveCriticalSection(&svc->mu);
                break;
            default:
                break;
            }

            EnterCriticalSection(&svc->mu);
            svc->action_busy = false;
            svc->active_action_label[0] = '\0';
            LeaveCriticalSection(&svc->mu);
            continue;
        }

        if (do_startup) {
            perform_scan_startup(svc, &vc);
            continue;
        }
        if (do_services) {
            perform_scan_services(svc, &vc);
            continue;
        }
        if (do_tasks) {
            perform_scan_tasks(svc, &vc);
            continue;
        }
        if (do_processes) {
            perform_scan_processes(svc, &vc, &cpu_tracker);
            continue;
        }

        WaitForSingleObject(svc->ev_work, 500);
    }

    proc_cpu_tracker_free(&cpu_tracker);
    ver_cache_free(&vc);
    if (did_co) CoUninitialize();
    return 0;
}

/* ---------------- Public Lifecycle & API ---------------- */

startup_service *startup_service_create(void) {
    startup_service *svc = calloc(1, sizeof *svc);
    if (!svc) return NULL;
    InitializeCriticalSection(&svc->mu);
    svc->is_admin = app_is_process_elevated();
    query_system_affinity_info(&svc->system_affinity_mask, &svc->logical_cpu_count);
    startup_item_list_init(&svc->startups);
    sched_task_list_init(&svc->tasks);
    win_service_list_init(&svc->services);
    win_process_list_init(&svc->processes);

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

void startup_service_destroy(startup_service *svc) {
    if (!svc) return;
    EnterCriticalSection(&svc->mu);
    svc->shutdown = true;
    LeaveCriticalSection(&svc->mu);
    if (svc->ev_work) SetEvent(svc->ev_work);
    if (svc->th_worker) {
        WaitForSingleObject(svc->th_worker, 5000);
        CloseHandle(svc->th_worker);
    }
    if (svc->ev_work) CloseHandle(svc->ev_work);

    startup_item_list_free(&svc->startups);
    sched_task_list_free(&svc->tasks);
    win_service_list_free(&svc->services);
    win_process_list_free(&svc->processes);
    DeleteCriticalSection(&svc->mu);
    free(svc);
}

void startup_service_get_status(startup_service *svc, startup_service_status *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (!svc) return;
    EnterCriticalSection(&svc->mu);
    out->is_admin = svc->is_admin;
    out->startup_busy = svc->startup_busy || svc->scan_startup_req;
    out->startup_loaded = svc->startup_loaded;
    out->startup_gen = svc->startup_gen;
    snprintf(out->startup_error, sizeof out->startup_error, "%s", svc->startup_error);

    out->tasks_busy = svc->tasks_busy || svc->scan_tasks_req;
    out->tasks_loaded = svc->tasks_loaded;
    out->tasks_gen = svc->tasks_gen;
    snprintf(out->tasks_error, sizeof out->tasks_error, "%s", svc->tasks_error);

    out->services_busy = svc->services_busy || svc->scan_services_req;
    out->services_loaded = svc->services_loaded;
    out->services_gen = svc->services_gen;
    snprintf(out->services_error, sizeof out->services_error, "%s", svc->services_error);

    out->processes_busy = svc->processes_busy || svc->scan_processes_req;
    out->processes_loaded = svc->processes_loaded;
    out->processes_gen = svc->processes_gen;
    snprintf(out->processes_error, sizeof out->processes_error, "%s", svc->processes_error);
    out->total_cpu_percent = svc->total_cpu_percent;
    out->has_cpu_sample = svc->has_cpu_sample;
    out->system_affinity_mask = svc->system_affinity_mask;
    out->logical_cpu_count = svc->logical_cpu_count;

    out->action_busy = svc->action_busy;
    out->queued_actions = svc->action_count;
    snprintf(out->active_action_label, sizeof out->active_action_label, "%s",
             svc->active_action_label);
    LeaveCriticalSection(&svc->mu);
}

bool startup_service_is_busy(startup_service *svc) {
    if (!svc) return false;
    startup_service_status st;
    startup_service_get_status(svc, &st);
    return st.startup_busy || st.tasks_busy || st.services_busy ||
           st.processes_busy || st.action_busy || st.queued_actions > 0;
}

void startup_service_request_scan_startup(startup_service *svc) {
    if (!svc) return;
    EnterCriticalSection(&svc->mu);
    svc->scan_startup_req = true;
    LeaveCriticalSection(&svc->mu);
    SetEvent(svc->ev_work);
}

void startup_service_request_scan_tasks(startup_service *svc) {
    if (!svc) return;
    EnterCriticalSection(&svc->mu);
    svc->scan_tasks_req = true;
    LeaveCriticalSection(&svc->mu);
    SetEvent(svc->ev_work);
}

void startup_service_request_scan_services(startup_service *svc) {
    if (!svc) return;
    EnterCriticalSection(&svc->mu);
    svc->scan_services_req = true;
    LeaveCriticalSection(&svc->mu);
    SetEvent(svc->ev_work);
}

void startup_service_request_scan_processes(startup_service *svc) {
    if (!svc) return;
    EnterCriticalSection(&svc->mu);
    svc->scan_processes_req = true;
    LeaveCriticalSection(&svc->mu);
    SetEvent(svc->ev_work);
}

void startup_service_request_scan_all(startup_service *svc) {
    if (!svc) return;
    EnterCriticalSection(&svc->mu);
    svc->scan_startup_req = true;
    svc->scan_services_req = true;
    svc->scan_tasks_req = true;
    svc->scan_processes_req = true;
    LeaveCriticalSection(&svc->mu);
    SetEvent(svc->ev_work);
}

bool startup_service_copy_startups(startup_service *svc, startup_item_list *out) {
    if (!svc || !out) return false;
    EnterCriticalSection(&svc->mu);
    bool ok = startup_item_list_copy(out, &svc->startups);
    LeaveCriticalSection(&svc->mu);
    return ok;
}

bool startup_service_copy_tasks(startup_service *svc, sched_task_list *out) {
    if (!svc || !out) return false;
    EnterCriticalSection(&svc->mu);
    bool ok = sched_task_list_copy(out, &svc->tasks);
    LeaveCriticalSection(&svc->mu);
    return ok;
}

bool startup_service_copy_services(startup_service *svc, win_service_list *out) {
    if (!svc || !out) return false;
    EnterCriticalSection(&svc->mu);
    bool ok = win_service_list_copy(out, &svc->services);
    LeaveCriticalSection(&svc->mu);
    return ok;
}

bool startup_service_copy_processes(startup_service *svc, win_process_list *out) {
    if (!svc || !out) return false;
    EnterCriticalSection(&svc->mu);
    bool ok = win_process_list_copy(out, &svc->processes);
    LeaveCriticalSection(&svc->mu);
    return ok;
}

bool startup_service_pop_event(startup_service *svc, startup_event *out) {
    if (!svc || !out) return false;
    EnterCriticalSection(&svc->mu);
    if (svc->event_count == 0) {
        LeaveCriticalSection(&svc->mu);
        return false;
    }
    *out = svc->events[svc->event_head];
    svc->event_head = (svc->event_head + 1) % STARTUP_EVENT_CAP;
    svc->event_count--;
    LeaveCriticalSection(&svc->mu);
    return true;
}

static bool enqueue_action(startup_service *svc, const startup_action *act) {
    if (!svc || !act) return false;
    EnterCriticalSection(&svc->mu);
    if (svc->action_count >= STARTUP_ACTION_CAP) {
        LeaveCriticalSection(&svc->mu);
        return false;
    }
    size_t idx = (svc->action_head + svc->action_count) % STARTUP_ACTION_CAP;
    svc->actions[idx] = *act;
    svc->action_count++;
    LeaveCriticalSection(&svc->mu);
    SetEvent(svc->ev_work);
    return true;
}

bool startup_service_set_startup_enabled(startup_service *svc, const startup_item *item, bool enabled) {
    if (!svc || !item || !item->can_toggle) return false;
    startup_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_TOGGLE_STARTUP;
    act.source = item->source;
    act.flag = enabled;
    snprintf(act.name, sizeof act.name, "%s", item->value_name);
    snprintf(act.display_name, sizeof act.display_name, "%s", item->name);
    snprintf(act.location, sizeof act.location, "%s", item->location);
    snprintf(act.label, sizeof act.label, "%s %s", enabled ? "Enabling" : "Disabling", item->name);
    return enqueue_action(svc, &act);
}

bool startup_service_add_startup_entry(startup_service *svc, const char *name,
                                       const char *command, bool machine_scope) {
    if (!svc || !name || !name[0] || !command || !command[0]) return false;
    startup_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_ADD_STARTUP;
    act.flag = machine_scope;
    snprintf(act.name, sizeof act.name, "%s", name);
    snprintf(act.display_name, sizeof act.display_name, "%s", name);
    snprintf(act.command, sizeof act.command, "%s", command);
    snprintf(act.label, sizeof act.label, "Adding startup entry %s", name);
    return enqueue_action(svc, &act);
}

bool startup_service_delete_startup_entry(startup_service *svc, const startup_item *item) {
    if (!svc || !item || !item->can_delete) return false;
    startup_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_DELETE_STARTUP;
    act.source = item->source;
    snprintf(act.name, sizeof act.name, "%s", item->value_name);
    snprintf(act.display_name, sizeof act.display_name, "%s", item->name);
    snprintf(act.location, sizeof act.location, "%s", item->location);
    snprintf(act.label, sizeof act.label, "Removing %s", item->name);
    return enqueue_action(svc, &act);
}

bool startup_service_set_task_enabled(startup_service *svc, const char *full_path,
                                      const char *name, bool enabled) {
    if (!svc || !full_path || !full_path[0]) return false;
    startup_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_TASK_ENABLE;
    act.flag = enabled;
    snprintf(act.full_path, sizeof act.full_path, "%s", full_path);
    snprintf(act.name, sizeof act.name, "%s", (name && name[0]) ? name : full_path);
    snprintf(act.label, sizeof act.label, "%s task %s",
             enabled ? "Enabling" : "Disabling", act.name);
    return enqueue_action(svc, &act);
}

bool startup_service_run_task(startup_service *svc, const char *full_path, const char *name) {
    if (!svc || !full_path || !full_path[0]) return false;
    startup_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_TASK_RUN;
    snprintf(act.full_path, sizeof act.full_path, "%s", full_path);
    snprintf(act.name, sizeof act.name, "%s", (name && name[0]) ? name : full_path);
    snprintf(act.label, sizeof act.label, "Running task %s", act.name);
    return enqueue_action(svc, &act);
}

bool startup_service_stop_task(startup_service *svc, const char *full_path, const char *name) {
    if (!svc || !full_path || !full_path[0]) return false;
    startup_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_TASK_STOP;
    snprintf(act.full_path, sizeof act.full_path, "%s", full_path);
    snprintf(act.name, sizeof act.name, "%s", (name && name[0]) ? name : full_path);
    snprintf(act.label, sizeof act.label, "Stopping task %s", act.name);
    return enqueue_action(svc, &act);
}

bool startup_service_delete_task(startup_service *svc, const char *folder_path,
                                 const char *name, const char *full_path) {
    if (!svc || !full_path || !full_path[0] || !name || !name[0]) return false;
    startup_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_TASK_DELETE;
    snprintf(act.location, sizeof act.location, "%s", folder_path ? folder_path : "\\");
    snprintf(act.name, sizeof act.name, "%s", name);
    snprintf(act.full_path, sizeof act.full_path, "%s", full_path);
    snprintf(act.label, sizeof act.label, "Deleting task %s", name);
    return enqueue_action(svc, &act);
}

bool startup_service_start_win_service(startup_service *svc, const char *service_name,
                                       const char *display_name) {
    if (!svc || !service_name || !service_name[0]) return false;
    startup_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_SVC_START;
    snprintf(act.name, sizeof act.name, "%s", service_name);
    snprintf(act.display_name, sizeof act.display_name, "%s",
             (display_name && display_name[0]) ? display_name : service_name);
    snprintf(act.label, sizeof act.label, "Starting %s", act.display_name);
    return enqueue_action(svc, &act);
}

bool startup_service_stop_win_service(startup_service *svc, const char *service_name,
                                      const char *display_name) {
    if (!svc || !service_name || !service_name[0]) return false;
    startup_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_SVC_STOP;
    snprintf(act.name, sizeof act.name, "%s", service_name);
    snprintf(act.display_name, sizeof act.display_name, "%s",
             (display_name && display_name[0]) ? display_name : service_name);
    snprintf(act.label, sizeof act.label, "Stopping %s", act.display_name);
    return enqueue_action(svc, &act);
}

bool startup_service_restart_win_service(startup_service *svc, const char *service_name,
                                         const char *display_name) {
    if (!svc || !service_name || !service_name[0]) return false;
    startup_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_SVC_RESTART;
    snprintf(act.name, sizeof act.name, "%s", service_name);
    snprintf(act.display_name, sizeof act.display_name, "%s",
             (display_name && display_name[0]) ? display_name : service_name);
    snprintf(act.label, sizeof act.label, "Restarting %s", act.display_name);
    return enqueue_action(svc, &act);
}

bool startup_service_set_win_service_start_type(startup_service *svc, const char *service_name,
                                                const char *display_name,
                                                win_service_start_type start_type) {
    if (!svc || !service_name || !service_name[0]) return false;
    startup_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_SVC_SET_START_TYPE;
    act.start_type = start_type;
    snprintf(act.name, sizeof act.name, "%s", service_name);
    snprintf(act.display_name, sizeof act.display_name, "%s",
             (display_name && display_name[0]) ? display_name : service_name);
    snprintf(act.label, sizeof act.label, "Updating %s startup type", act.display_name);
    return enqueue_action(svc, &act);
}

bool startup_service_terminate_process(startup_service *svc, uint32_t pid, const char *name) {
    if (!svc || pid <= 4) return false;
    startup_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_PROC_KILL;
    act.pid = pid;
    snprintf(act.name, sizeof act.name, "%s", (name && name[0]) ? name : "process");
    snprintf(act.label, sizeof act.label, "Ending %s (PID %u)", act.name, pid);
    return enqueue_action(svc, &act);
}

bool startup_service_kill_process_tree(startup_service *svc, uint32_t pid, const char *name) {
    if (!svc || pid <= 4) return false;
    startup_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_PROC_KILL_TREE;
    act.pid = pid;
    snprintf(act.name, sizeof act.name, "%s", (name && name[0]) ? name : "process");
    snprintf(act.label, sizeof act.label, "Ending process tree %s (PID %u)", act.name, pid);
    return enqueue_action(svc, &act);
}

bool startup_service_set_process_priority(startup_service *svc, uint32_t pid, const char *name,
                                          uint32_t priority_class) {
    if (!svc || pid <= 4 || !startup_priority_class_is_allowed(priority_class)) return false;
    startup_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_PROC_SET_PRIORITY;
    act.pid = pid;
    act.priority_class = priority_class;
    snprintf(act.name, sizeof act.name, "%s", (name && name[0]) ? name : "process");
    snprintf(act.label, sizeof act.label, "Setting %s priority to %s",
             act.name, startup_priority_class_label(priority_class));
    return enqueue_action(svc, &act);
}

bool startup_service_set_process_affinity(startup_service *svc, uint32_t pid, const char *name,
                                          uint64_t affinity_mask) {
    if (!svc || pid <= 4 || affinity_mask == 0) return false;
    startup_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_PROC_SET_AFFINITY;
    act.pid = pid;
    act.affinity_mask = affinity_mask;
    snprintf(act.name, sizeof act.name, "%s", (name && name[0]) ? name : "process");
    snprintf(act.label, sizeof act.label, "Updating CPU affinity for %s (PID %u)", act.name, pid);
    return enqueue_action(svc, &act);
}

/* ---------------- Shell & File Helpers ---------------- */

bool startup_service_reveal_in_explorer(const char *file_path) {
    if (!file_path || !file_path[0]) return false;
    wchar_t *wpath = utf8_to_wide_alloc(file_path);
    if (!wpath) return false;
    wchar_t params[1200];
    DWORD attrs = GetFileAttributesW(wpath);
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY)) {
        swprintf(params, sizeof params / sizeof params[0], L"\"%ls\"", wpath);
    } else {
        swprintf(params, sizeof params / sizeof params[0], L"/select,\"%ls\"", wpath);
    }
    free(wpath);
    HINSTANCE res = ShellExecuteW(NULL, L"open", L"explorer.exe", params, NULL, SW_SHOWNORMAL);
    return (INT_PTR)res > 32;
}

bool startup_service_launch_mmc(const char *tool_name) {
    if (!tool_name || !tool_name[0]) return false;
    /* Restrict to safe built-in Windows management consoles */
    if (!winkit_str_eq_ci(tool_name, "taskschd.msc") &&
        !winkit_str_eq_ci(tool_name, "services.msc") &&
        !winkit_str_eq_ci(tool_name, "taskmgr.exe")) {
        return false;
    }
    wchar_t *wtool = utf8_to_wide_alloc(tool_name);
    if (!wtool) return false;
    HINSTANCE res = ShellExecuteW(NULL, L"open", wtool, NULL, NULL, SW_SHOWNORMAL);
    free(wtool);
    return (INT_PTR)res > 32;
}

bool startup_service_write_utf8_file(const char *path, const char *content) {
    if (!path || !path[0] || !content) return false;
    wchar_t *wpath = utf8_to_wide_alloc(path);
    if (!wpath) return false;
    FILE *f = _wfopen(wpath, L"wb");
    free(wpath);
    if (!f) return false;
    size_t len = strlen(content);
    bool ok = fwrite(content, 1, len, f) == len;
    if (fclose(f) != 0) ok = false;
    return ok;
}
