#define COBJMACROS
#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0600
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif

#include <windows.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <winver.h>

#include "ctxmenu_service.h"
#include "app_log.h"
#include "platform.h"
#include "winkit_common.h"
#include "winkit_history.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    CTXMENU_EVENT_CAP = 32,
    CTXMENU_ACTION_CAP = 32,
    CTXMENU_VER_CACHE_CAP = 512,
    CTXMENU_BLOCKED_CAP = 512,
    CTXMENU_MAX_APPX_BYTES = 2 * 1024 * 1024,
};

#define CLASSIC_CLSID_SUBKEY_W L"Software\\Classes\\CLSID\\{86ca1aa0-34aa-4e8b-a509-50c905bae2a2}"
#define CLASSIC_INPROC_SUBKEY_W L"Software\\Classes\\CLSID\\{86ca1aa0-34aa-4e8b-a509-50c905bae2a2}\\InprocServer32"
#define BLOCKED_HKCU_SUBKEY_W L"Software\\Microsoft\\Windows\\CurrentVersion\\Shell Extensions\\Blocked"
#define BLOCKED_HKLM_SUBKEY_W L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Shell Extensions\\Blocked"

typedef enum {
    ACT_NONE = 0,
    ACT_SET_CLASSIC_MENU,
    ACT_VERB_ENABLE,
    ACT_VERB_EXTENDED,
    ACT_VERB_ADD,
    ACT_SUBMENU_ADD,
    ACT_SUBITEM_ADD,
    ACT_SUBITEM_ENABLE,
    ACT_SUBITEM_DELETE,
    ACT_VERB_DELETE,
    ACT_EXT_ENABLE,
    ACT_SENDTO_ENABLE,
    ACT_SENDTO_ADD,
    ACT_SENDTO_DELETE,
    ACT_SHELLNEW_ENABLE,
    ACT_SHELLNEW_ADD,
    ACT_SHELLNEW_DELETE,
    ACT_RESTART_EXPLORER,
} ctxmenu_action_kind;

typedef struct {
    ctxmenu_action_kind kind;
    char label[160];
    char name[260];
    char key_name[192];
    char subkey[384];
    char clsid[64];
    char command[1024];
    char icon_path[512];
    char position[32];
    char extra[768];
    ctxmenu_target target;
    ctxmenu_hive hive;
    bool flag;
    bool flag2;
    bool flag3;
    ctxmenu_subitem_draft *subitems;
    size_t subitem_count;
} ctxmenu_action;

typedef struct {
    char path_lower[512];
    char company[160];
    char description[256];
    bool exists;
} ver_cache_entry;

typedef struct {
    ver_cache_entry *entries;
    size_t count;
    size_t cap;
} ver_cache;

typedef struct {
    char clsid[64];
    char comment[192];
} blocked_entry;

struct ctxmenu_service {
    CRITICAL_SECTION mu;
    bool shutdown;
    bool is_admin;
    bool is_windows11;
    bool classic_menu_enabled;
    bool explorer_restart_recommended;
    char disabled_sendto_dir[1024];

    HANDLE ev_work;
    HANDLE th_worker;

    bool scan_verbs_req;
    bool scan_exts_req;
    bool scan_sendto_req;
    bool scan_shellnew_req;

    bool verbs_busy;
    bool verbs_loaded;
    uint64_t verbs_gen;
    char verbs_error[256];

    bool exts_busy;
    bool exts_loaded;
    uint64_t exts_gen;
    char exts_error[256];

    bool sendto_busy;
    bool sendto_loaded;
    uint64_t sendto_gen;
    char sendto_error[256];

    bool shellnew_busy;
    bool shellnew_loaded;
    uint64_t shellnew_gen;
    char shellnew_error[256];

    ctxmenu_verb_list verbs;
    ctxmenu_subitem_list subitems;
    ctxmenu_ext_list exts;
    ctxmenu_sendto_list sendto;
    ctxmenu_shellnew_list shellnew;

    ctxmenu_action actions[CTXMENU_ACTION_CAP];
    size_t action_head;
    size_t action_count;
    bool action_busy;
    char active_action_label[160];

    ctxmenu_event events[CTXMENU_EVENT_CAP];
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

static void wide_to_utf8(const wchar_t *w, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!w || !w[0]) return;
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL);
    if (n <= 0) out[0] = '\0';
    else out[cap - 1] = '\0';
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

static void push_event(ctxmenu_service *svc, ctxmenu_event_level level, const char *msg) {
    if (!svc || !msg) return;
    EnterCriticalSection(&svc->mu);
    if (svc->event_count >= CTXMENU_EVENT_CAP) {
        svc->event_head = (svc->event_head + 1) % CTXMENU_EVENT_CAP;
        svc->event_count--;
    }
    size_t idx = (svc->event_head + svc->event_count) % CTXMENU_EVENT_CAP;
    svc->events[idx].level = level;
    snprintf(svc->events[idx].message, sizeof svc->events[idx].message, "%s", msg);
    svc->event_count++;
    LeaveCriticalSection(&svc->mu);
    winkit_history_record("Context Menu", "context-menu", msg, "", "",
                          level != CTXMENU_EVENT_ERROR);
}

static HKEY hive_to_hkey(ctxmenu_hive hive) {
    return hive == CTXMENU_HIVE_HKLM ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER;
}

static bool reg_read_string_val(HKEY h, const wchar_t *val_name, char *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = '\0';
    DWORD type = 0;
    DWORD cb = 0;
    LONG r = RegQueryValueExW(h, val_name, NULL, &type, NULL, &cb);
    if (r != ERROR_SUCCESS) return false;
    if (type != REG_SZ && type != REG_EXPAND_SZ) return false;
    if (cb == 0) return true;
    if (cb > 64 * 1024) return false;
    wchar_t *wbuf = calloc((cb / sizeof(wchar_t)) + 2, sizeof(wchar_t));
    if (!wbuf) return false;
    DWORD cb2 = cb;
    r = RegQueryValueExW(h, val_name, NULL, &type, (LPBYTE)wbuf, &cb2);
    if (r != ERROR_SUCCESS) {
        free(wbuf);
        return false;
    }
    wide_to_utf8(wbuf, out, cap);
    free(wbuf);
    return true;
}

static bool reg_value_exists(HKEY h, const wchar_t *val_name) {
    DWORD type = 0;
    DWORD cb = 0;
    return RegQueryValueExW(h, val_name, NULL, &type, NULL, &cb) == ERROR_SUCCESS;
}

static void resolve_indirect_label(const char *raw, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!raw || !raw[0]) return;

    char expanded[512] = { 0 };
    if (raw[0] == '@') {
        wchar_t *wraw = utf8_to_wide_alloc(raw);
        if (wraw) {
            wchar_t wout[512] = { 0 };
            if (SUCCEEDED(SHLoadIndirectString(wraw, wout, (UINT)(sizeof wout / sizeof wout[0]), NULL)) &&
                wout[0]) {
                wide_to_utf8(wout, expanded, sizeof expanded);
            }
            free(wraw);
        }
    }
    ctxmenu_strip_mnemonic(expanded[0] ? expanded : raw, out, cap);
}

static bool detect_is_windows11(void) {
    HKEY h = NULL;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion",
                      0, KEY_READ | KEY_WOW64_64KEY, &h) != ERROR_SUCCESS) {
        return false;
    }
    char build[64] = { 0 };
    reg_read_string_val(h, L"CurrentBuildNumber", build, sizeof build);
    RegCloseKey(h);
    return atoi(build) >= 22000;
}

static bool detect_classic_context_menu(void) {
    HKEY h = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, CLASSIC_INPROC_SUBKEY_W,
                      0, KEY_READ | KEY_WOW64_64KEY, &h) != ERROR_SUCCESS) {
        return false;
    }
    DWORD type = 0;
    wchar_t buf[64] = { 0 };
    DWORD cb = sizeof buf;
    LONG r = RegQueryValueExW(h, L"", NULL, &type, (LPBYTE)buf, &cb);
    RegCloseKey(h);
    return r == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ) && buf[0] == L'\0';
}

static bool ensure_dir_recursive_w(const wchar_t *dir) {
    if (!dir || !dir[0]) return false;
    DWORD attr = GetFileAttributesW(dir);
    if (attr != INVALID_FILE_ATTRIBUTES) return (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;

    wchar_t copy[1024] = { 0 };
    wcsncpy(copy, dir, (sizeof copy / sizeof copy[0]) - 1);
    wchar_t *slash = wcsrchr(copy, L'\\');
    if (slash && slash != copy && !(slash == copy + 2 && copy[1] == L':')) {
        *slash = L'\0';
        if (!ensure_dir_recursive_w(copy)) return false;
    }
    if (CreateDirectoryW(dir, NULL)) return true;
    return GetLastError() == ERROR_ALREADY_EXISTS;
}

/* ---------------- Version Info Cache & File Path Resolver ---------------- */

static void ver_cache_init(ver_cache *c) {
    c->entries = calloc(CTXMENU_VER_CACHE_CAP, sizeof(ver_cache_entry));
    c->count = 0;
    c->cap = c->entries ? CTXMENU_VER_CACHE_CAP : 0;
}

static void ver_cache_free(ver_cache *c) {
    free(c->entries);
    c->entries = NULL;
    c->count = 0;
    c->cap = 0;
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

static bool resolve_file_path(const char *raw_path, char *resolved_out, size_t resolved_cap,
                              bool *exists_out) {
    if (resolved_out && resolved_cap) resolved_out[0] = '\0';
    if (exists_out) *exists_out = false;
    if (!raw_path || !raw_path[0]) return false;

    /* Strip trailing ",iconIndex" if an icon or dll spec was passed */
    char clean[512];
    snprintf(clean, sizeof clean, "%s", raw_path);
    trim_inplace(clean);
    size_t clen = strlen(clean);
    if (clen >= 2 && clean[0] == '"' && clean[clen - 1] == '"') {
        clean[clen - 1] = '\0';
        memmove(clean, clean + 1, clen - 1);
    }
    if (!clean[0]) return false;

    wchar_t *wraw = utf8_to_wide_alloc(clean);
    if (!wraw) return false;

    wchar_t expanded[1024] = { 0 };
    DWORD n = ExpandEnvironmentStringsW(wraw, expanded, (DWORD)(sizeof expanded / sizeof expanded[0]));
    free(wraw);
    if (n == 0 || n >= sizeof expanded / sizeof expanded[0]) return false;

    DWORD attrs = GetFileAttributesW(expanded);
    if (attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY)) {
        wide_to_utf8(expanded, resolved_out, resolved_cap);
        if (exists_out) *exists_out = true;
        return true;
    }

    if (!wcschr(expanded, L'\\') && !wcschr(expanded, L'/')) {
        wchar_t found[1024] = { 0 };
        DWORD sn = SearchPathW(NULL, expanded, L".exe",
                               (DWORD)(sizeof found / sizeof found[0]), found, NULL);
        if (sn > 0 && sn < sizeof found / sizeof found[0]) {
            wide_to_utf8(found, resolved_out, resolved_cap);
            if (exists_out) *exists_out = true;
            return true;
        }
    }

    wide_to_utf8(expanded, resolved_out, resolved_cap);
    return true;
}

static void lookup_version_cached(ver_cache *vc, const char *path,
                                  char *company_out, size_t company_cap,
                                  char *desc_out, size_t desc_cap,
                                  bool *exists_out) {
    if (company_out && company_cap) company_out[0] = '\0';
    if (desc_out && desc_cap) desc_out[0] = '\0';
    if (exists_out) *exists_out = false;
    if (!path || !path[0]) return;

    char lower[512];
    size_t i = 0;
    for (; path[i] && i + 1 < sizeof lower; ++i) {
        lower[i] = (char)tolower((unsigned char)path[i]);
    }
    lower[i] = '\0';

    if (vc && vc->entries) {
        for (size_t idx = 0; idx < vc->count; ++idx) {
            if (strcmp(vc->entries[idx].path_lower, lower) == 0) {
                if (company_out && company_cap) snprintf(company_out, company_cap, "%s", vc->entries[idx].company);
                if (desc_out && desc_cap) snprintf(desc_out, desc_cap, "%s", vc->entries[idx].description);
                if (exists_out) *exists_out = vc->entries[idx].exists;
                return;
            }
        }
    }

    wchar_t *wpath = utf8_to_wide_alloc(path);
    bool exists = false;
    char comp[160] = { 0 };
    char desc[256] = { 0 };
    if (wpath) {
        DWORD attr = GetFileAttributesW(wpath);
        exists = (attr != INVALID_FILE_ATTRIBUTES) && !(attr & FILE_ATTRIBUTE_DIRECTORY);
        if (exists) {
            query_file_version_info(wpath, comp, sizeof comp, desc, sizeof desc);
        }
        free(wpath);
    }

    if (vc && vc->entries && vc->count < vc->cap) {
        ver_cache_entry *e = &vc->entries[vc->count++];
        snprintf(e->path_lower, sizeof e->path_lower, "%s", lower);
        snprintf(e->company, sizeof e->company, "%s", comp);
        snprintf(e->description, sizeof e->description, "%s", desc);
        e->exists = exists;
    }

    if (company_out && company_cap) snprintf(company_out, company_cap, "%s", comp);
    if (desc_out && desc_cap) snprintf(desc_out, desc_cap, "%s", desc);
    if (exists_out) *exists_out = exists;
}

static bool resolve_shortcut_lnk(const wchar_t *lnk_path, char *target_out, size_t target_cap,
                                 char *args_out, size_t args_cap) {
    if (target_out && target_cap) target_out[0] = '\0';
    if (args_out && args_cap) args_out[0] = '\0';

    IShellLinkW *psl = NULL;
    HRESULT hr = CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER,
                                  &IID_IShellLinkW, (void **)&psl);
    if (FAILED(hr) || !psl) return false;

    IPersistFile *ppf = NULL;
    hr = IShellLinkW_QueryInterface(psl, &IID_IPersistFile, (void **)&ppf);
    bool ok = false;
    if (SUCCEEDED(hr) && ppf) {
        if (SUCCEEDED(IPersistFile_Load(ppf, lnk_path, STGM_READ))) {
            wchar_t wtarget[MAX_PATH] = { 0 };
            wchar_t wargs[512] = { 0 };
            if (SUCCEEDED(IShellLinkW_GetPath(psl, wtarget, MAX_PATH, NULL, SLGP_RAWPATH)) && wtarget[0]) {
                wide_to_utf8(wtarget, target_out, target_cap);
                ok = true;
            }
            if (SUCCEEDED(IShellLinkW_GetArguments(psl, wargs, (int)(sizeof wargs / sizeof wargs[0]))) && wargs[0]) {
                wide_to_utf8(wargs, args_out, args_cap);
            }
        }
        IPersistFile_Release(ppf);
    }
    IShellLinkW_Release(psl);
    return ok;
}

static bool create_shortcut_lnk(const wchar_t *lnk_path, const wchar_t *target_path,
                                const wchar_t *args, char *err_out, size_t err_cap) {
    IShellLinkW *psl = NULL;
    HRESULT hr = CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER,
                                  &IID_IShellLinkW, (void **)&psl);
    if (FAILED(hr) || !psl) {
        snprintf(err_out, err_cap, "Could not create IShellLinkW (0x%08lX).", (unsigned long)hr);
        return false;
    }

    IShellLinkW_SetPath(psl, target_path);
    if (args && args[0]) IShellLinkW_SetArguments(psl, args);

    /* Set working directory to target parent folder if target is a file */
    DWORD attr = GetFileAttributesW(target_path);
    if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        wchar_t wdir[MAX_PATH] = { 0 };
        wcsncpy(wdir, target_path, MAX_PATH - 1);
        wchar_t *slash = wcsrchr(wdir, L'\\');
        if (slash) {
            if (slash == wdir + 2 && wdir[1] == L':') slash[1] = L'\0';
            else *slash = L'\0';
            IShellLinkW_SetWorkingDirectory(psl, wdir);
        }
    }

    IPersistFile *ppf = NULL;
    hr = IShellLinkW_QueryInterface(psl, &IID_IPersistFile, (void **)&ppf);
    bool ok = false;
    if (SUCCEEDED(hr) && ppf) {
        hr = IPersistFile_Save(ppf, lnk_path, TRUE);
        ok = SUCCEEDED(hr);
        if (!ok) snprintf(err_out, err_cap, "Could not save shortcut file (0x%08lX).", (unsigned long)hr);
        IPersistFile_Release(ppf);
    } else {
        snprintf(err_out, err_cap, "Could not query IPersistFile (0x%08lX).", (unsigned long)hr);
    }
    IShellLinkW_Release(psl);
    return ok;
}

/* ---------------- Scanner 0: Shell Verbs ---------------- */

static size_t scan_local_subitems(HKEY hverb, const ctxmenu_verb_item *parent,
                                  ctxmenu_subitem_list *sub_out, ver_cache *vc) {
    HKEY hsub_shell = NULL;
    if (RegOpenKeyExW(hverb, L"shell", 0, KEY_READ | KEY_WOW64_64KEY, &hsub_shell) != ERROR_SUCCESS) {
        return 0;
    }

    size_t count = 0;
    wchar_t wchild[256];
    for (DWORD idx = 0; ; ++idx) {
        DWORD clen = (DWORD)(sizeof wchild / sizeof wchild[0]);
        LONG r = RegEnumKeyExW(hsub_shell, idx, wchild, &clen, NULL, NULL, NULL, NULL);
        if (r == ERROR_NO_MORE_ITEMS) break;
        if (r != ERROR_SUCCESS) continue;

        HKEY hchild = NULL;
        if (RegOpenKeyExW(hsub_shell, wchild, 0, KEY_READ | KEY_WOW64_64KEY, &hchild) != ERROR_SUCCESS) {
            continue;
        }

        ctxmenu_subitem sub;
        memset(&sub, 0, sizeof sub);
        sub.hive = parent->hive;
        sub.needs_admin = parent->needs_admin;
        snprintf(sub.parent_id, sizeof sub.parent_id, "%s", parent->id);
        wide_to_utf8(wchild, sub.key_name, sizeof sub.key_name);
        snprintf(sub.id, sizeof sub.id, "%s::%s", parent->id, sub.key_name);
        snprintf(sub.subkey_path, sizeof sub.subkey_path, "%s\\shell\\%s",
                 parent->subkey_path, sub.key_name);
        snprintf(sub.reg_path, sizeof sub.reg_path, "%s\\%s",
                 ctxmenu_hive_label(parent->hive), sub.subkey_path);

        char mui[256] = { 0 }, def_val[256] = { 0 };
        reg_read_string_val(hchild, L"MUIVerb", mui, sizeof mui);
        reg_read_string_val(hchild, L"", def_val, sizeof def_val);
        const char *lsrc = mui[0] ? mui : (def_val[0] ? def_val : sub.key_name);
        resolve_indirect_label(lsrc, sub.display_name, sizeof sub.display_name);
        if (!sub.display_name[0]) snprintf(sub.display_name, sizeof sub.display_name, "%s", sub.key_name);

        reg_read_string_val(hchild, L"Icon", sub.icon_path, sizeof sub.icon_path);
        sub.enabled = !reg_value_exists(hchild, L"LegacyDisable");

        HKEY hcmd = NULL;
        if (RegOpenKeyExW(hchild, L"command", 0, KEY_READ | KEY_WOW64_64KEY, &hcmd) == ERROR_SUCCESS) {
            reg_read_string_val(hcmd, L"", sub.command, sizeof sub.command);
            RegCloseKey(hcmd);
        }
        RegCloseKey(hchild);

        char raw_exe[512] = { 0 };
        if (sub.command[0] && ctxmenu_extract_exe_path(sub.command, raw_exe, sizeof raw_exe)) {
            bool exists = false;
            resolve_file_path(raw_exe, sub.target_path, sizeof sub.target_path, &exists);
            if (sub.target_path[0]) {
                bool v_exists = false;
                lookup_version_cached(vc, sub.target_path, NULL, 0, NULL, 0, &v_exists);
                sub.target_missing = !(exists || v_exists);
            }
        }

        if (sub_out) ctxmenu_subitem_list_push(sub_out, &sub);
        count++;
    }

    RegCloseKey(hsub_shell);
    return count;
}

static void scan_shell_verbs_scope(ctxmenu_verb_list *out, ctxmenu_subitem_list *sub_out,
                                   ver_cache *vc, ctxmenu_hive hive, ctxmenu_target target) {
    HKEY root = hive_to_hkey(hive);
    const char *base_classes = (hive == CTXMENU_HIVE_HKLM) ? "SOFTWARE\\Classes" : "Software\\Classes";
    const char *prefix = ctxmenu_target_reg_prefix(target);

    char shell_subkey[256];
    snprintf(shell_subkey, sizeof shell_subkey, "%s\\%s\\shell", base_classes, prefix);
    wchar_t *wshell = utf8_to_wide_alloc(shell_subkey);
    if (!wshell) return;

    HKEY hshell = NULL;
    if (RegOpenKeyExW(root, wshell, 0, KEY_READ | KEY_WOW64_64KEY, &hshell) != ERROR_SUCCESS) {
        free(wshell);
        return;
    }
    free(wshell);

    wchar_t wname[256];
    for (DWORD idx = 0; ; ++idx) {
        DWORD nlen = (DWORD)(sizeof wname / sizeof wname[0]);
        LONG r = RegEnumKeyExW(hshell, idx, wname, &nlen, NULL, NULL, NULL, NULL);
        if (r == ERROR_NO_MORE_ITEMS) break;
        if (r != ERROR_SUCCESS) continue;

        HKEY hverb = NULL;
        if (RegOpenKeyExW(hshell, wname, 0, KEY_READ | KEY_WOW64_64KEY, &hverb) != ERROR_SUCCESS) {
            continue;
        }

        ctxmenu_verb_item item;
        memset(&item, 0, sizeof item);
        item.target = target;
        item.hive = hive;
        item.needs_admin = (hive == CTXMENU_HIVE_HKLM);

        wide_to_utf8(wname, item.key_name, sizeof item.key_name);
        snprintf(item.id, sizeof item.id, "%s:%s:%s",
                 hive == CTXMENU_HIVE_HKLM ? "hklm" : "hkcu", prefix, item.key_name);
        snprintf(item.subkey_path, sizeof item.subkey_path, "%s\\%s", shell_subkey, item.key_name);
        snprintf(item.reg_path, sizeof item.reg_path, "%s\\%s",
                 ctxmenu_hive_label(hive), item.subkey_path);

        char mui_verb[256] = { 0 };
        char def_val[256] = { 0 };
        reg_read_string_val(hverb, L"MUIVerb", mui_verb, sizeof mui_verb);
        reg_read_string_val(hverb, L"", def_val, sizeof def_val);
        const char *label_src = mui_verb[0] ? mui_verb : (def_val[0] ? def_val : item.key_name);
        snprintf(item.raw_label, sizeof item.raw_label, "%s", label_src);
        resolve_indirect_label(label_src, item.display_name, sizeof item.display_name);
        if (!item.display_name[0]) {
            snprintf(item.display_name, sizeof item.display_name, "%s", item.key_name);
        }

        reg_read_string_val(hverb, L"Icon", item.icon_path, sizeof item.icon_path);
        reg_read_string_val(hverb, L"Position", item.position, sizeof item.position);
        item.enabled = !reg_value_exists(hverb, L"LegacyDisable");
        item.extended_shift = reg_value_exists(hverb, L"Extended");
        item.programmatic_only = reg_value_exists(hverb, L"ProgrammaticAccessOnly");
        char subcmds_val[256] = { 0 };
        bool has_subcmds_val = reg_read_string_val(hverb, L"SubCommands", subcmds_val, sizeof subcmds_val);
        item.subitem_count = scan_local_subitems(hverb, &item, sub_out, vc);
        item.is_local_submenu = (item.subitem_count > 0) || (has_subcmds_val && subcmds_val[0] == '\0');
        item.has_subcommands = has_subcmds_val ||
                               reg_value_exists(hverb, L"ExtendedSubCommandsKey") ||
                               item.subitem_count > 0;
        item.is_protected = ctxmenu_is_protected_verb(item.key_name);

        char deleg[64] = { 0 };
        reg_read_string_val(hverb, L"DelegateExecute", deleg, sizeof deleg);

        HKEY hcmd = NULL;
        if (RegOpenKeyExW(hverb, L"command", 0, KEY_READ | KEY_WOW64_64KEY, &hcmd) == ERROR_SUCCESS) {
            reg_read_string_val(hcmd, L"", item.command, sizeof item.command);
            if (!deleg[0]) {
                reg_read_string_val(hcmd, L"DelegateExecute", deleg, sizeof deleg);
            }
            RegCloseKey(hcmd);
        }
        RegCloseKey(hverb);

        if (deleg[0]) {
            char norm_d[64] = { 0 };
            if (ctxmenu_normalize_clsid(deleg, norm_d, sizeof norm_d, NULL)) {
                snprintf(item.delegate_clsid, sizeof item.delegate_clsid, "%s", norm_d);
            } else {
                snprintf(item.delegate_clsid, sizeof item.delegate_clsid, "%s", deleg);
            }
        }

        char raw_exe[512] = { 0 };
        if (item.command[0] && ctxmenu_extract_exe_path(item.command, raw_exe, sizeof raw_exe)) {
            bool exists = false;
            resolve_file_path(raw_exe, item.target_path, sizeof item.target_path, &exists);
            if (item.target_path[0]) {
                bool v_exists = false;
                lookup_version_cached(vc, item.target_path,
                                      item.publisher, sizeof item.publisher,
                                      item.description, sizeof item.description,
                                      &v_exists);
                item.target_missing = !(exists || v_exists);
            }
        } else if (!item.command[0]) {
            if (item.subitem_count > 0) {
                snprintf(item.command, sizeof item.command, "Submenu (%zu %s)",
                         item.subitem_count, item.subitem_count == 1 ? "item" : "items");
            } else if (item.is_local_submenu) {
                snprintf(item.command, sizeof item.command, "Submenu (empty)");
            } else if (item.has_subcommands) {
                snprintf(item.command, sizeof item.command, "[Cascading Submenu]");
            } else if (item.delegate_clsid[0]) {
                snprintf(item.command, sizeof item.command, "[DelegateExecute %s]", item.delegate_clsid);
            }
        }

        item.is_microsoft = ctxmenu_is_microsoft_publisher(
            item.publisher,
            item.target_path[0] ? item.target_path : item.raw_label);

        ctxmenu_verb_list_push(out, &item);
    }

    RegCloseKey(hshell);
}

static void scan_all_shell_verbs(ctxmenu_verb_list *out, ctxmenu_subitem_list *sub_out) {
    ctxmenu_verb_list_init(out);
    ctxmenu_subitem_list_init(sub_out);
    ver_cache vc;
    ver_cache_init(&vc);

    static const ctxmenu_target verb_targets[] = {
        CTXMENU_TARGET_FILES,
        CTXMENU_TARGET_ALL_FS,
        CTXMENU_TARGET_FOLDER,
        CTXMENU_TARGET_FOLDER_BG,
        CTXMENU_TARGET_DESKTOP_BG,
        CTXMENU_TARGET_DRIVE,
        CTXMENU_TARGET_VIRTUAL_FOLDER,
    };
    for (size_t i = 0; i < sizeof verb_targets / sizeof verb_targets[0]; ++i) {
        scan_shell_verbs_scope(out, sub_out, &vc, CTXMENU_HIVE_HKCU, verb_targets[i]);
        scan_shell_verbs_scope(out, sub_out, &vc, CTXMENU_HIVE_HKLM, verb_targets[i]);
    }
    ver_cache_free(&vc);
}

/* ---------------- Scanner 1: Shell Extensions (COM + Win11 Packaged + Blocked) ---------------- */

static size_t load_blocked_clsids(HKEY root, const wchar_t *subkey,
                                  blocked_entry *out, size_t cap) {
    HKEY h = NULL;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ | KEY_WOW64_64KEY, &h) != ERROR_SUCCESS) {
        return 0;
    }
    size_t count = 0;
    wchar_t vname[128];
    BYTE data[512];
    for (DWORD idx = 0; count < cap; ++idx) {
        DWORD vlen = (DWORD)(sizeof vname / sizeof vname[0]);
        DWORD dlen = sizeof data;
        DWORD type = 0;
        LONG r = RegEnumValueW(h, idx, vname, &vlen, NULL, &type, data, &dlen);
        if (r == ERROR_NO_MORE_ITEMS) break;
        if (r != ERROR_SUCCESS) continue;

        char raw_clsid[128] = { 0 };
        wide_to_utf8(vname, raw_clsid, sizeof raw_clsid);
        char norm[64] = { 0 };
        if (!ctxmenu_normalize_clsid(raw_clsid, norm, sizeof norm, NULL)) continue;

        snprintf(out[count].clsid, sizeof out[count].clsid, "%s", norm);
        out[count].comment[0] = '\0';
        if ((type == REG_SZ || type == REG_EXPAND_SZ) && dlen >= sizeof(wchar_t)) {
            ((wchar_t *)data)[(dlen / sizeof(wchar_t)) - 1] = L'\0';
            wide_to_utf8((const wchar_t *)data, out[count].comment, sizeof out[count].comment);
            trim_inplace(out[count].comment);
        }
        count++;
    }
    RegCloseKey(h);
    return count;
}

static const blocked_entry *find_blocked(const blocked_entry *list, size_t count, const char *clsid) {
    for (size_t i = 0; i < count; ++i) {
        if (winkit_str_eq_ci(list[i].clsid, clsid)) return &list[i];
    }
    return NULL;
}

static ctxmenu_ext_item *find_ext_by_clsid(ctxmenu_ext_list *list, const char *clsid) {
    for (size_t i = 0; i < list->count; ++i) {
        if (winkit_str_eq_ci(list->items[i].clsid, clsid)) return &list->items[i];
    }
    return NULL;
}

static void append_unique_token(char *buf, size_t cap, const char *sep, const char *tok) {
    if (!buf || cap == 0 || !tok || !tok[0]) return;
    if (winkit_str_contains_ci(buf, tok)) return;
    size_t len = strlen(buf);
    if (len + 1 >= cap) return;
    snprintf(buf + len, cap - len, "%s%s", len > 0 ? sep : "", tok);
}

static void resolve_com_clsid_metadata(const char *clsid, char *com_name_out, size_t com_name_cap,
                                       char *dll_out, size_t dll_cap) {
    if (com_name_out && com_name_cap) com_name_out[0] = '\0';
    if (dll_out && dll_cap) dll_out[0] = '\0';
    if (!clsid || !clsid[0]) return;

    struct { HKEY root; const char *base; REGSAM view; } probes[] = {
        { HKEY_CURRENT_USER,  "Software\\Classes\\CLSID", KEY_WOW64_64KEY },
        { HKEY_LOCAL_MACHINE, "SOFTWARE\\Classes\\CLSID", KEY_WOW64_64KEY },
        { HKEY_LOCAL_MACHINE, "SOFTWARE\\Classes\\CLSID", KEY_WOW64_32KEY },
    };

    for (size_t i = 0; i < sizeof probes / sizeof probes[0]; ++i) {
        char path[192];
        snprintf(path, sizeof path, "%s\\%s", probes[i].base, clsid);
        wchar_t *wpath = utf8_to_wide_alloc(path);
        if (!wpath) continue;
        HKEY h = NULL;
        LONG r = RegOpenKeyExW(probes[i].root, wpath, 0, KEY_READ | probes[i].view, &h);
        free(wpath);
        if (r != ERROR_SUCCESS) continue;

        if (com_name_out && com_name_cap && !com_name_out[0]) {
            char tmp[192] = { 0 };
            if (reg_read_string_val(h, L"", tmp, sizeof tmp) && tmp[0]) {
                resolve_indirect_label(tmp, com_name_out, com_name_cap);
            }
        }
        if (dll_out && dll_cap && !dll_out[0]) {
            HKEY hsrv = NULL;
            if (RegOpenKeyExW(h, L"InprocServer32", 0, KEY_READ | probes[i].view, &hsrv) == ERROR_SUCCESS ||
                RegOpenKeyExW(h, L"LocalServer32", 0, KEY_READ | probes[i].view, &hsrv) == ERROR_SUCCESS) {
                reg_read_string_val(hsrv, L"", dll_out, dll_cap);
                RegCloseKey(hsrv);
            }
        }
        RegCloseKey(h);
        if ((!com_name_out || com_name_out[0]) && (!dll_out || dll_out[0])) break;
    }
}

static void populate_ext_metadata(ctxmenu_ext_item *e, ver_cache *vc,
                                  const blocked_entry *hkcu_blk, size_t hkcu_cnt,
                                  const blocked_entry *hklm_blk, size_t hklm_cnt,
                                  const char *fallback_name) {
    const blocked_entry *bu = find_blocked(hkcu_blk, hkcu_cnt, e->clsid);
    const blocked_entry *bm = find_blocked(hklm_blk, hklm_cnt, e->clsid);
    e->blocked_hkcu = (bu != NULL);
    e->blocked_hklm = (bm != NULL);
    e->enabled = !e->blocked_hkcu && !e->blocked_hklm && !e->disabled_by_dash;

    const char *known_name = NULL, *known_pub = NULL, *known_desc = NULL;
    bool core_shell = false;
    bool is_known = ctxmenu_lookup_known_clsid(e->clsid, &known_name, &known_pub, &known_desc, &core_shell);
    if (is_known) {
        e->is_core_shell = core_shell;
    }

    char com_name[192] = { 0 };
    char raw_dll[512] = { 0 };
    resolve_com_clsid_metadata(e->clsid, com_name, sizeof com_name, raw_dll, sizeof raw_dll);

    if (!e->dll_path[0] && raw_dll[0]) {
        bool exists = false;
        resolve_file_path(raw_dll, e->dll_path, sizeof e->dll_path, &exists);
        e->dll_missing = !exists;
    }

    if (e->dll_path[0]) {
        char comp[160] = { 0 }, desc[256] = { 0 };
        bool exists = false;
        lookup_version_cached(vc, e->dll_path, comp, sizeof comp, desc, sizeof desc, &exists);
        e->dll_missing = !exists;
        if (!e->publisher[0] && comp[0]) snprintf(e->publisher, sizeof e->publisher, "%s", comp);
        if (!e->description[0] && desc[0]) snprintf(e->description, sizeof e->description, "%s", desc);
    }

    if (is_known) {
        if (!e->name[0] || winkit_str_eq_ci(e->name, e->clsid)) {
            snprintf(e->name, sizeof e->name, "%s", known_name);
        }
        if (!e->publisher[0] && known_pub) snprintf(e->publisher, sizeof e->publisher, "%s", known_pub);
        if (!e->description[0] && known_desc) snprintf(e->description, sizeof e->description, "%s", known_desc);
    }

    if (!e->name[0]) {
        if (fallback_name && fallback_name[0] && !winkit_str_eq_ci(fallback_name, e->clsid)) {
            snprintf(e->name, sizeof e->name, "%s", fallback_name);
        } else if (com_name[0]) {
            snprintf(e->name, sizeof e->name, "%s", com_name);
        } else if (bu && bu->comment[0]) {
            snprintf(e->name, sizeof e->name, "%s", bu->comment);
        } else if (bm && bm->comment[0]) {
            snprintf(e->name, sizeof e->name, "%s", bm->comment);
        } else if (e->description[0]) {
            snprintf(e->name, sizeof e->name, "%s", e->description);
        } else {
            snprintf(e->name, sizeof e->name, "%s", e->clsid);
        }
    }

    e->is_microsoft = ctxmenu_is_microsoft_publisher(
        e->publisher, e->dll_path[0] ? e->dll_path : e->package_name);
}

static void scan_shellex_scope(ctxmenu_ext_list *out, ver_cache *vc,
                               const blocked_entry *hkcu_blk, size_t hkcu_cnt,
                               const blocked_entry *hklm_blk, size_t hklm_cnt,
                               ctxmenu_hive hive, ctxmenu_target target) {
    HKEY root = hive_to_hkey(hive);
    const char *base_classes = (hive == CTXMENU_HIVE_HKLM) ? "SOFTWARE\\Classes" : "Software\\Classes";
    const char *prefix = ctxmenu_target_reg_prefix(target);

    char subkey[256];
    snprintf(subkey, sizeof subkey, "%s\\%s\\shellex\\ContextMenuHandlers", base_classes, prefix);
    wchar_t *wsub = utf8_to_wide_alloc(subkey);
    if (!wsub) return;

    HKEY hkey = NULL;
    if (RegOpenKeyExW(root, wsub, 0, KEY_READ | KEY_WOW64_64KEY, &hkey) != ERROR_SUCCESS) {
        free(wsub);
        return;
    }
    free(wsub);

    wchar_t wname[256];
    for (DWORD idx = 0; ; ++idx) {
        DWORD nlen = (DWORD)(sizeof wname / sizeof wname[0]);
        LONG r = RegEnumKeyExW(hkey, idx, wname, &nlen, NULL, NULL, NULL, NULL);
        if (r == ERROR_NO_MORE_ITEMS) break;
        if (r != ERROR_SUCCESS) continue;

        char key_name[192] = { 0 };
        wide_to_utf8(wname, key_name, sizeof key_name);

        char def_val[192] = { 0 };
        HKEY hitem = NULL;
        if (RegOpenKeyExW(hkey, wname, 0, KEY_READ | KEY_WOW64_64KEY, &hitem) == ERROR_SUCCESS) {
            reg_read_string_val(hitem, L"", def_val, sizeof def_val);
            RegCloseKey(hitem);
        }

        char clsid[64] = { 0 };
        bool dashed = false;
        bool valid = false;
        if (def_val[0]) {
            valid = ctxmenu_normalize_clsid(def_val, clsid, sizeof clsid, &dashed);
        }
        if (!valid) {
            valid = ctxmenu_normalize_clsid(key_name, clsid, sizeof clsid, &dashed);
        }
        if (!valid) continue;

        char full_reg[384];
        snprintf(full_reg, sizeof full_reg, "%s\\%s\\%s", ctxmenu_hive_label(hive), subkey, key_name);

        ctxmenu_ext_item *existing = find_ext_by_clsid(out, clsid);
        if (existing) {
            existing->targets_mask |= (1u << target);
            append_unique_token(existing->key_names, sizeof existing->key_names, ", ", key_name);
            append_unique_token(existing->reg_locations, sizeof existing->reg_locations, "\n", full_reg);
            if (dashed) existing->disabled_by_dash = true;
            if (hive == CTXMENU_HIVE_HKLM) existing->is_hklm_reg = true;
            existing->enabled = !existing->blocked_hkcu && !existing->blocked_hklm && !existing->disabled_by_dash;
        } else {
            ctxmenu_ext_item item;
            memset(&item, 0, sizeof item);
            snprintf(item.id, sizeof item.id, "%s", clsid);
            snprintf(item.clsid, sizeof item.clsid, "%s", clsid);
            snprintf(item.key_names, sizeof item.key_names, "%s", key_name);
            snprintf(item.reg_locations, sizeof item.reg_locations, "%s", full_reg);
            item.targets_mask = (1u << target);
            item.kind = CTXMENU_EXT_CLASSIC_COM;
            item.disabled_by_dash = dashed;
            item.is_hklm_reg = (hive == CTXMENU_HIVE_HKLM);

            const char *fallback = winkit_str_eq_ci(key_name, clsid) ? NULL : key_name;
            populate_ext_metadata(&item, vc, hkcu_blk, hkcu_cnt, hklm_blk, hklm_cnt, fallback);
            ctxmenu_ext_list_push(out, &item);
        }
    }

    RegCloseKey(hkey);
}

static char *read_file_capped_utf8(const wchar_t *wpath, size_t max_bytes) {
    HANDLE hf = CreateFileW(wpath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hf == INVALID_HANDLE_VALUE) return NULL;
    LARGE_INTEGER sz = { 0 };
    if (!GetFileSizeEx(hf, &sz) || sz.QuadPart <= 0 || (uint64_t)sz.QuadPart > max_bytes) {
        CloseHandle(hf);
        return NULL;
    }
    size_t len = (size_t)sz.QuadPart;
    char *buf = malloc(len + 1);
    if (!buf) {
        CloseHandle(hf);
        return NULL;
    }
    DWORD got = 0;
    BOOL ok = ReadFile(hf, buf, (DWORD)len, &got, NULL);
    CloseHandle(hf);
    if (!ok) {
        free(buf);
        return NULL;
    }
    buf[got] = '\0';
    return buf;
}

static void scan_win11_packaged_exts(ctxmenu_ext_list *out, ver_cache *vc,
                                     const blocked_entry *hkcu_blk, size_t hkcu_cnt,
                                     const blocked_entry *hklm_blk, size_t hklm_cnt) {
    HKEY hpkgs = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\AppModel\\Repository\\Packages",
                      0, KEY_READ | KEY_WOW64_64KEY, &hpkgs) != ERROR_SUCCESS) {
        return;
    }

    wchar_t wpname[256];
    for (DWORD idx = 0; ; ++idx) {
        DWORD nlen = (DWORD)(sizeof wpname / sizeof wpname[0]);
        LONG r = RegEnumKeyExW(hpkgs, idx, wpname, &nlen, NULL, NULL, NULL, NULL);
        if (r == ERROR_NO_MORE_ITEMS) break;
        if (r != ERROR_SUCCESS) continue;

        HKEY hpk = NULL;
        if (RegOpenKeyExW(hpkgs, wpname, 0, KEY_READ | KEY_WOW64_64KEY, &hpk) != ERROR_SUCCESS) {
            continue;
        }
        char root_dir[512] = { 0 };
        reg_read_string_val(hpk, L"PackageRootFolder", root_dir, sizeof root_dir);
        RegCloseKey(hpk);
        if (!root_dir[0]) continue;

        char manifest_utf8[600];
        snprintf(manifest_utf8, sizeof manifest_utf8, "%s\\AppxManifest.xml", root_dir);
        wchar_t *wmanifest = utf8_to_wide_alloc(manifest_utf8);
        if (!wmanifest) continue;
        char *xml = read_file_capped_utf8(wmanifest, CTXMENU_MAX_APPX_BYTES);
        free(wmanifest);
        if (!xml) continue;

        if (!winkit_str_contains_ci(xml, "FileExplorerContextMenus")) {
            free(xml);
            continue;
        }

        ctxmenu_appx_verb parsed[32];
        size_t pcnt = ctxmenu_parse_appx_context_menus(xml, parsed, 32);
        free(xml);
        if (pcnt == 0) continue;

        char pkg_full[256] = { 0 };
        wide_to_utf8(wpname, pkg_full, sizeof pkg_full);

        for (size_t i = 0; i < pcnt; ++i) {
            const ctxmenu_appx_verb *av = &parsed[i];
            uint32_t tbit = ctxmenu_target_bit_from_type(av->item_type);

            ctxmenu_ext_item *existing = find_ext_by_clsid(out, av->clsid);
            if (existing) {
                existing->targets_mask |= tbit;
                if (!tbit && av->item_type[0]) {
                    append_unique_token(existing->custom_types, sizeof existing->custom_types, ", ", av->item_type);
                }
                if (av->verb_id[0]) {
                    append_unique_token(existing->key_names, sizeof existing->key_names, ", ", av->verb_id);
                }
                if (!existing->package_name[0]) {
                    snprintf(existing->package_name, sizeof existing->package_name, "%s", pkg_full);
                }
                continue;
            }

            ctxmenu_ext_item item;
            memset(&item, 0, sizeof item);
            snprintf(item.id, sizeof item.id, "%s", av->clsid);
            snprintf(item.clsid, sizeof item.clsid, "%s", av->clsid);
            snprintf(item.key_names, sizeof item.key_names, "%s", av->verb_id);
            snprintf(item.package_name, sizeof item.package_name, "%s", pkg_full);
            snprintf(item.reg_locations, sizeof item.reg_locations, "MSIX Package: %s", pkg_full);
            item.targets_mask = tbit;
            if (!tbit && av->item_type[0]) {
                snprintf(item.custom_types, sizeof item.custom_types, "%s", av->item_type);
            }
            item.kind = CTXMENU_EXT_WIN11_PACKAGED;
            if (av->publisher[0]) snprintf(item.publisher, sizeof item.publisher, "%s", av->publisher);
            if (av->dll_rel_path[0]) {
                char full_dll[512];
                snprintf(full_dll, sizeof full_dll, "%s\\%s", root_dir, av->dll_rel_path);
                bool exists = false;
                resolve_file_path(full_dll, item.dll_path, sizeof item.dll_path, &exists);
                item.dll_missing = !exists;
            }

            char fallback[192] = { 0 };
            if (av->identity_name[0] && av->verb_id[0]) {
                snprintf(fallback, sizeof fallback, "%s (%s)", av->identity_name, av->verb_id);
            } else if (av->verb_id[0]) {
                snprintf(fallback, sizeof fallback, "%s", av->verb_id);
            } else {
                snprintf(fallback, sizeof fallback, "%s", av->identity_name);
            }

            populate_ext_metadata(&item, vc, hkcu_blk, hkcu_cnt, hklm_blk, hklm_cnt, fallback);
            ctxmenu_ext_list_push(out, &item);
        }
    }

    RegCloseKey(hpkgs);
}

static void scan_all_shell_exts(ctxmenu_ext_list *out) {
    ctxmenu_ext_list_init(out);
    ver_cache vc;
    ver_cache_init(&vc);

    blocked_entry *hkcu_blk = calloc(CTXMENU_BLOCKED_CAP, sizeof(blocked_entry));
    blocked_entry *hklm_blk = calloc(CTXMENU_BLOCKED_CAP, sizeof(blocked_entry));
    size_t hkcu_cnt = hkcu_blk ? load_blocked_clsids(HKEY_CURRENT_USER, BLOCKED_HKCU_SUBKEY_W, hkcu_blk, CTXMENU_BLOCKED_CAP) : 0;
    size_t hklm_cnt = hklm_blk ? load_blocked_clsids(HKEY_LOCAL_MACHINE, BLOCKED_HKLM_SUBKEY_W, hklm_blk, CTXMENU_BLOCKED_CAP) : 0;

    for (int t = 0; t < CTXMENU_TARGET_COUNT; ++t) {
        scan_shellex_scope(out, &vc, hkcu_blk, hkcu_cnt, hklm_blk, hklm_cnt,
                           CTXMENU_HIVE_HKCU, (ctxmenu_target)t);
        scan_shellex_scope(out, &vc, hkcu_blk, hkcu_cnt, hklm_blk, hklm_cnt,
                           CTXMENU_HIVE_HKLM, (ctxmenu_target)t);
    }

    scan_win11_packaged_exts(out, &vc, hkcu_blk, hkcu_cnt, hklm_blk, hklm_cnt);

    /* Include any manually blocked CLSIDs not already discovered above so users can unblock them */
    for (int pass = 0; pass < 2; ++pass) {
        const blocked_entry *list = (pass == 0) ? hkcu_blk : hklm_blk;
        size_t cnt = (pass == 0) ? hkcu_cnt : hklm_cnt;
        const char *hive_str = (pass == 0) ? "HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Shell Extensions\\Blocked"
                                           : "HKLM\\SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Shell Extensions\\Blocked";
        for (size_t i = 0; i < cnt; ++i) {
            if (find_ext_by_clsid(out, list[i].clsid)) continue;
            ctxmenu_ext_item item;
            memset(&item, 0, sizeof item);
            snprintf(item.id, sizeof item.id, "%s", list[i].clsid);
            snprintf(item.clsid, sizeof item.clsid, "%s", list[i].clsid);
            snprintf(item.reg_locations, sizeof item.reg_locations, "%s", hive_str);
            item.kind = CTXMENU_EXT_BLOCKED_ONLY;
            populate_ext_metadata(&item, &vc, hkcu_blk, hkcu_cnt, hklm_blk, hklm_cnt,
                                  list[i].comment[0] ? list[i].comment : NULL);
            ctxmenu_ext_list_push(out, &item);
        }
    }

    free(hkcu_blk);
    free(hklm_blk);
    ver_cache_free(&vc);
}

/* ---------------- Scanner 2: Send To ---------------- */

static bool get_sendto_dir_w(wchar_t *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = L'\0';
    PWSTR path = NULL;
    if (SUCCEEDED(SHGetKnownFolderPath(&FOLDERID_SendTo, 0, NULL, &path)) && path) {
        wcsncpy(out, path, cap - 1);
        out[cap - 1] = L'\0';
        CoTaskMemFree(path);
        return out[0] != L'\0';
    }
    return false;
}

static void strip_sendto_display_ext(const char *file_name, char *out, size_t cap) {
    snprintf(out, cap, "%s", file_name ? file_name : "");
    char *dot = strrchr(out, '.');
    if (dot && dot != out) {
        if (winkit_str_eq_ci(dot, ".lnk") ||
            winkit_str_eq_ci(dot, ".DeskLink") ||
            winkit_str_eq_ci(dot, ".MAPIMail") ||
            winkit_str_eq_ci(dot, ".ZFSendToTarget") ||
            winkit_str_eq_ci(dot, ".mydocs")) {
            *dot = '\0';
        }
    }
}

static void scan_sendto_folder(ctxmenu_sendto_list *out, ver_cache *vc,
                               const wchar_t *dir_w, bool enabled) {
    if (!dir_w || !dir_w[0]) return;
    wchar_t pattern[1024];
    swprintf(pattern, sizeof pattern / sizeof pattern[0], L"%ls\\*", dir_w);

    WIN32_FIND_DATAW fd;
    HANDLE hf = FindFirstFileW(pattern, &fd);
    if (hf == INVALID_HANDLE_VALUE) return;

    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        if (_wcsicmp(fd.cFileName, L"desktop.ini") == 0) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;

        ctxmenu_sendto_item item;
        memset(&item, 0, sizeof item);
        wide_to_utf8(fd.cFileName, item.file_name, sizeof item.file_name);
        snprintf(item.id, sizeof item.id, "%s", item.file_name);
        strip_sendto_display_ext(item.file_name, item.display_name, sizeof item.display_name);

        wchar_t full_w[1024];
        swprintf(full_w, sizeof full_w / sizeof full_w[0], L"%ls\\%ls", dir_w, fd.cFileName);
        wide_to_utf8(full_w, item.full_path, sizeof item.full_path);

        item.enabled = enabled;
        item.is_shortcut = winkit_str_ends_with_ci(item.file_name, ".lnk");
        item.is_builtin = ctxmenu_is_builtin_sendto(item.file_name);

        if (item.is_shortcut) {
            char raw_target[512] = { 0 };
            if (resolve_shortcut_lnk(full_w, raw_target, sizeof raw_target,
                                     item.arguments, sizeof item.arguments) && raw_target[0]) {
                wchar_t *wt = utf8_to_wide_alloc(raw_target);
                if (wt) {
                    wchar_t exp[1024] = { 0 };
                    if (ExpandEnvironmentStringsW(wt, exp, (DWORD)(sizeof exp / sizeof exp[0])) > 0) {
                        wide_to_utf8(exp, item.target_path, sizeof item.target_path);
                        DWORD a = GetFileAttributesW(exp);
                        if (a == INVALID_FILE_ATTRIBUTES) {
                            item.target_missing = true;
                        } else if (!(a & FILE_ATTRIBUTE_DIRECTORY)) {
                            bool ex = false;
                            lookup_version_cached(vc, item.target_path,
                                                  item.publisher, sizeof item.publisher,
                                                  item.description, sizeof item.description, &ex);
                        }
                    }
                    free(wt);
                }
            }
        } else if (winkit_str_ends_with_ci(item.file_name, ".DeskLink")) {
            snprintf(item.target_path, sizeof item.target_path, "Windows Shell: Desktop Shortcut Handler");
            snprintf(item.publisher, sizeof item.publisher, "Microsoft Corporation");
        } else if (winkit_str_ends_with_ci(item.file_name, ".ZFSendToTarget")) {
            snprintf(item.target_path, sizeof item.target_path, "Windows Shell: Compressed Folder Handler");
            snprintf(item.publisher, sizeof item.publisher, "Microsoft Corporation");
        } else if (winkit_str_ends_with_ci(item.file_name, ".MAPIMail")) {
            snprintf(item.target_path, sizeof item.target_path, "Windows Shell: Default Mail Client (MAPI)");
            snprintf(item.publisher, sizeof item.publisher, "Microsoft Corporation");
        } else if (winkit_str_ends_with_ci(item.file_name, ".mydocs")) {
            snprintf(item.target_path, sizeof item.target_path, "Windows Shell: Documents Folder Target");
            snprintf(item.publisher, sizeof item.publisher, "Microsoft Corporation");
        }

        ctxmenu_sendto_list_push(out, &item);
    } while (FindNextFileW(hf, &fd));

    FindClose(hf);
}

static void scan_all_sendto(ctxmenu_service *svc, ctxmenu_sendto_list *out) {
    ctxmenu_sendto_list_init(out);
    ver_cache vc;
    ver_cache_init(&vc);

    wchar_t active_w[1024] = { 0 };
    if (get_sendto_dir_w(active_w, sizeof active_w / sizeof active_w[0])) {
        scan_sendto_folder(out, &vc, active_w, true);
    }
    if (svc->disabled_sendto_dir[0]) {
        wchar_t *dis_w = utf8_to_wide_alloc(svc->disabled_sendto_dir);
        if (dis_w) {
            scan_sendto_folder(out, &vc, dis_w, false);
            free(dis_w);
        }
    }
    ver_cache_free(&vc);
}

/* ---------------- Scanner 3: New Menu (ShellNew) ---------------- */

static void resolve_progid_friendly_name(const char *prog_id, const char *ext,
                                         char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (prog_id && prog_id[0]) {
        wchar_t *wp = utf8_to_wide_alloc(prog_id);
        if (wp) {
            HKEY h = NULL;
            if (RegOpenKeyExW(HKEY_CLASSES_ROOT, wp, 0, KEY_READ | KEY_WOW64_64KEY, &h) == ERROR_SUCCESS) {
                char ftype[256] = { 0 };
                if (reg_read_string_val(h, L"FriendlyTypeName", ftype, sizeof ftype) && ftype[0]) {
                    resolve_indirect_label(ftype, out, cap);
                }
                if (!out[0] && reg_read_string_val(h, L"", ftype, sizeof ftype) && ftype[0]) {
                    resolve_indirect_label(ftype, out, cap);
                }
                RegCloseKey(h);
            }
            free(wp);
        }
    }
    if (!out[0] && ext && ext[0]) {
        char up[64] = { 0 };
        size_t w = 0;
        for (const char *p = (ext[0] == '.') ? ext + 1 : ext; *p && w + 1 < sizeof up; ++p) {
            up[w++] = (char)toupper((unsigned char)*p);
        }
        snprintf(out, cap, "%s File", up[0] ? up : ext);
    }
}

static bool inspect_shellnew_key(HKEY hsn, ctxmenu_shellnew_item *item, const char *prog_id) {
    char val[512] = { 0 };
    bool has_mechanism = false;

    if (reg_read_string_val(hsn, L"FileName", val, sizeof val) && val[0]) {
        snprintf(item->handler_kind, sizeof item->handler_kind, "Template File");
        snprintf(item->detail, sizeof item->detail, "%s", val);
        has_mechanism = true;
    } else if (reg_read_string_val(hsn, L"Command", val, sizeof val) && val[0]) {
        snprintf(item->handler_kind, sizeof item->handler_kind, "Command");
        snprintf(item->detail, sizeof item->detail, "%s", val);
        has_mechanism = true;
    } else if (reg_value_exists(hsn, L"NullFile")) {
        snprintf(item->handler_kind, sizeof item->handler_kind, "Empty File");
        if (reg_read_string_val(hsn, L"Handler", val, sizeof val) && val[0]) {
            snprintf(item->detail, sizeof item->detail, "Handler %s", val);
        } else {
            snprintf(item->detail, sizeof item->detail, "Creates a blank %s file", item->extension);
        }
        has_mechanism = true;
    } else if (reg_value_exists(hsn, L"Data")) {
        snprintf(item->handler_kind, sizeof item->handler_kind, "Binary Data");
        snprintf(item->detail, sizeof item->detail, "Embedded binary template data");
        has_mechanism = true;
    } else if (reg_value_exists(hsn, L"Directory")) {
        snprintf(item->handler_kind, sizeof item->handler_kind, "Folder");
        snprintf(item->detail, sizeof item->detail, "Creates a new directory");
        has_mechanism = true;
    } else if (reg_read_string_val(hsn, L"Handler", val, sizeof val) && val[0]) {
        snprintf(item->handler_kind, sizeof item->handler_kind, "COM Handler");
        snprintf(item->detail, sizeof item->detail, "%s", val);
        has_mechanism = true;
    }

    if (!has_mechanism) return false;

    char menu_text[256] = { 0 };
    if (reg_read_string_val(hsn, L"MenuText", menu_text, sizeof menu_text) && menu_text[0]) {
        resolve_indirect_label(menu_text, item->display_name, sizeof item->display_name);
    }
    if (!item->display_name[0] &&
        reg_read_string_val(hsn, L"ItemName", menu_text, sizeof menu_text) && menu_text[0]) {
        resolve_indirect_label(menu_text, item->display_name, sizeof item->display_name);
    }
    if (!item->display_name[0]) {
        resolve_progid_friendly_name(prog_id, item->extension, item->display_name, sizeof item->display_name);
    }
    return true;
}

static void scan_shellnew_hive(ctxmenu_shellnew_list *out, ctxmenu_hive hive) {
    HKEY root = hive_to_hkey(hive);
    const wchar_t *wbase = (hive == CTXMENU_HIVE_HKLM) ? L"SOFTWARE\\Classes" : L"Software\\Classes";
    const char *base_a = (hive == CTXMENU_HIVE_HKLM) ? "SOFTWARE\\Classes" : "Software\\Classes";

    HKEY hcls = NULL;
    if (RegOpenKeyExW(root, wbase, 0, KEY_READ | KEY_WOW64_64KEY, &hcls) != ERROR_SUCCESS) {
        return;
    }

    wchar_t wext[128];
    for (DWORD idx = 0; ; ++idx) {
        DWORD elen = (DWORD)(sizeof wext / sizeof wext[0]);
        LONG r = RegEnumKeyExW(hcls, idx, wext, &elen, NULL, NULL, NULL, NULL);
        if (r == ERROR_NO_MORE_ITEMS) break;
        if (r != ERROR_SUCCESS) continue;
        if (wext[0] != L'.') continue;

        HKEY hext = NULL;
        if (RegOpenKeyExW(hcls, wext, 0, KEY_READ | KEY_WOW64_64KEY, &hext) != ERROR_SUCCESS) {
            continue;
        }

        char ext_a[64] = { 0 };
        wide_to_utf8(wext, ext_a, sizeof ext_a);
        char prog_id[160] = { 0 };
        reg_read_string_val(hext, L"", prog_id, sizeof prog_id);

        wchar_t wsub[192];
        for (DWORD sidx = 0; ; ++sidx) {
            DWORD slen = (DWORD)(sizeof wsub / sizeof wsub[0]);
            LONG sr = RegEnumKeyExW(hext, sidx, wsub, &slen, NULL, NULL, NULL, NULL);
            if (sr == ERROR_NO_MORE_ITEMS) break;
            if (sr != ERROR_SUCCESS) continue;

            char sub_a[192] = { 0 };
            wide_to_utf8(wsub, sub_a, sizeof sub_a);

            bool is_en = winkit_str_eq_ci(sub_a, "ShellNew");
            bool is_dis = ctxmenu_is_disabled_shellnew_key(sub_a);

            if (is_en || is_dis) {
                HKEY hsn = NULL;
                if (RegOpenKeyExW(hext, wsub, 0, KEY_READ | KEY_WOW64_64KEY, &hsn) == ERROR_SUCCESS) {
                    ctxmenu_shellnew_item item;
                    memset(&item, 0, sizeof item);
                    snprintf(item.extension, sizeof item.extension, "%s", ext_a);
                    snprintf(item.prog_id, sizeof item.prog_id, "%s", prog_id);
                    snprintf(item.parent_subkey, sizeof item.parent_subkey, "%s\\%s", base_a, ext_a);
                    snprintf(item.key_name, sizeof item.key_name, "%s", sub_a);
                    snprintf(item.reg_path, sizeof item.reg_path, "%s\\%s\\%s",
                             ctxmenu_hive_label(hive), item.parent_subkey, item.key_name);
                    snprintf(item.id, sizeof item.id, "%s:%s",
                             hive == CTXMENU_HIVE_HKLM ? "hklm" : "hkcu", item.parent_subkey);
                    item.hive = hive;
                    item.enabled = is_en;
                    item.needs_admin = (hive == CTXMENU_HIVE_HKLM);
                    item.is_protected = ctxmenu_is_protected_shellnew_ext(ext_a);

                    if (inspect_shellnew_key(hsn, &item, prog_id)) {
                        ctxmenu_shellnew_list_push(out, &item);
                    }
                    RegCloseKey(hsn);
                }
            } else if (!winkit_str_eq_ci(sub_a, "OpenWithProgids") &&
                       !winkit_str_eq_ci(sub_a, "OpenWithList") &&
                       !winkit_str_eq_ci(sub_a, "PersistentHandler") &&
                       !winkit_str_eq_ci(sub_a, "shellex")) {
                /* Check nested .<ext>\<ProgID>\ShellNew (or disabled variant) */
                HKEY hnested = NULL;
                if (RegOpenKeyExW(hext, wsub, 0, KEY_READ | KEY_WOW64_64KEY, &hnested) == ERROR_SUCCESS) {
                    static const wchar_t *const cand_w[] = {
                        L"ShellNew", L"ShellNew-", L"ShellNew.disabled", L"_ShellNew"
                    };
                    for (size_t ci = 0; ci < sizeof cand_w / sizeof cand_w[0]; ++ci) {
                        HKEY hsn = NULL;
                        if (RegOpenKeyExW(hnested, cand_w[ci], 0, KEY_READ | KEY_WOW64_64KEY, &hsn) == ERROR_SUCCESS) {
                            char sn_key[64] = { 0 };
                            wide_to_utf8(cand_w[ci], sn_key, sizeof sn_key);

                            ctxmenu_shellnew_item item;
                            memset(&item, 0, sizeof item);
                            snprintf(item.extension, sizeof item.extension, "%s", ext_a);
                            snprintf(item.prog_id, sizeof item.prog_id, "%s", sub_a);
                            snprintf(item.parent_subkey, sizeof item.parent_subkey, "%s\\%s\\%s",
                                     base_a, ext_a, sub_a);
                            snprintf(item.key_name, sizeof item.key_name, "%s", sn_key);
                            snprintf(item.reg_path, sizeof item.reg_path, "%s\\%s\\%s",
                                     ctxmenu_hive_label(hive), item.parent_subkey, item.key_name);
                            snprintf(item.id, sizeof item.id, "%s:%s",
                                     hive == CTXMENU_HIVE_HKLM ? "hklm" : "hkcu", item.parent_subkey);
                            item.hive = hive;
                            item.enabled = (ci == 0);
                            item.needs_admin = (hive == CTXMENU_HIVE_HKLM);
                            item.is_protected = ctxmenu_is_protected_shellnew_ext(ext_a);

                            if (inspect_shellnew_key(hsn, &item, sub_a)) {
                                ctxmenu_shellnew_list_push(out, &item);
                            }
                            RegCloseKey(hsn);
                            break;
                        }
                    }
                    RegCloseKey(hnested);
                }
            }
        }
        RegCloseKey(hext);
    }

    RegCloseKey(hcls);
}

static void scan_all_shellnew(ctxmenu_shellnew_list *out) {
    ctxmenu_shellnew_list_init(out);
    scan_shellnew_hive(out, CTXMENU_HIVE_HKCU);
    scan_shellnew_hive(out, CTXMENU_HIVE_HKLM);
}

/* ---------------- Action Execution Helpers ---------------- */

static void notify_shell_changed(void) {
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL);
}

static bool run_hidden_command(const char *cmd_line) {
    wchar_t *wcmd = utf8_to_wide_alloc(cmd_line);
    if (!wcmd) return false;
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    memset(&pi, 0, sizeof pi);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    BOOL ok = CreateProcessW(NULL, wcmd, NULL, NULL, FALSE,
                             CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    free(wcmd);
    if (!ok) return false;
    WaitForSingleObject(pi.hProcess, 8000);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return true;
}

static bool reg_set_sz_val(HKEY h, const wchar_t *name, const char *utf8_val) {
    wchar_t *w = utf8_to_wide_alloc(utf8_val ? utf8_val : "");
    if (!w) return false;
    LONG r = RegSetValueExW(h, name, 0, REG_SZ, (const BYTE *)w,
                            (DWORD)((wcslen(w) + 1) * sizeof(wchar_t)));
    free(w);
    return r == ERROR_SUCCESS;
}

static void execute_action(ctxmenu_service *svc, const ctxmenu_action *act) {
    char msg[256] = { 0 };
    char err[192] = { 0 };
    bool rescan_verbs = false;
    bool rescan_exts = false;
    bool rescan_sendto = false;
    bool rescan_shellnew = false;
    bool suggest_explorer = false;

    switch (act->kind) {
    case ACT_SET_CLASSIC_MENU: {
        bool ok = false;
        if (act->flag) {
            HKEY h = NULL;
            LONG r = RegCreateKeyExW(HKEY_CURRENT_USER, CLASSIC_INPROC_SUBKEY_W,
                                     0, NULL, 0, KEY_SET_VALUE | KEY_WOW64_64KEY, NULL, &h, NULL);
            if (r == ERROR_SUCCESS) {
                const wchar_t empty[1] = { L'\0' };
                r = RegSetValueExW(h, L"", 0, REG_SZ, (const BYTE *)empty, sizeof empty);
                RegCloseKey(h);
                ok = (r == ERROR_SUCCESS);
            }
            if (!ok) format_win32_error((DWORD)r, err, sizeof err);
        } else {
            LONG r = RegDeleteTreeW(HKEY_CURRENT_USER, CLASSIC_CLSID_SUBKEY_W);
            ok = (r == ERROR_SUCCESS || r == ERROR_FILE_NOT_FOUND);
            if (!ok) format_win32_error((DWORD)r, err, sizeof err);
        }
        bool live = detect_classic_context_menu();
        EnterCriticalSection(&svc->mu);
        svc->classic_menu_enabled = live;
        if (ok) svc->explorer_restart_recommended = true;
        LeaveCriticalSection(&svc->mu);

        if (ok) {
            snprintf(msg, sizeof msg, "%s. Restart Explorer to apply.",
                     act->flag ? "Switched to Classic full context menu"
                               : "Restored Windows 11 modern context menu");
            push_event(svc, CTXMENU_EVENT_OK, msg);
        } else {
            snprintf(msg, sizeof msg, "Could not update context menu style: %s", err);
            push_event(svc, CTXMENU_EVENT_ERROR, msg);
        }
        break;
    }

    case ACT_VERB_ENABLE: {
        wchar_t *wsub = utf8_to_wide_alloc(act->subkey);
        HKEY h = NULL;
        LONG r = wsub ? RegOpenKeyExW(hive_to_hkey(act->hive), wsub, 0,
                                      KEY_SET_VALUE | KEY_WOW64_64KEY, &h)
                      : ERROR_INVALID_PARAMETER;
        free(wsub);
        if (r == ERROR_SUCCESS) {
            if (act->flag) {
                r = RegDeleteValueW(h, L"LegacyDisable");
                if (r == ERROR_FILE_NOT_FOUND) r = ERROR_SUCCESS;
            } else {
                const wchar_t empty[1] = { L'\0' };
                r = RegSetValueExW(h, L"LegacyDisable", 0, REG_SZ, (const BYTE *)empty, sizeof empty);
            }
            RegCloseKey(h);
        }
        if (r == ERROR_SUCCESS) {
            notify_shell_changed();
            snprintf(msg, sizeof msg, "%s \"%s\".", act->flag ? "Enabled" : "Disabled", act->name);
            push_event(svc, CTXMENU_EVENT_OK, msg);
            rescan_verbs = true;
        } else {
            format_win32_error((DWORD)r, err, sizeof err);
            snprintf(msg, sizeof msg, "Could not %s \"%s\": %s",
                     act->flag ? "enable" : "disable", act->name, err);
            push_event(svc, CTXMENU_EVENT_ERROR, msg);
        }
        break;
    }

    case ACT_VERB_EXTENDED: {
        wchar_t *wsub = utf8_to_wide_alloc(act->subkey);
        HKEY h = NULL;
        LONG r = wsub ? RegOpenKeyExW(hive_to_hkey(act->hive), wsub, 0,
                                      KEY_SET_VALUE | KEY_WOW64_64KEY, &h)
                      : ERROR_INVALID_PARAMETER;
        free(wsub);
        if (r == ERROR_SUCCESS) {
            if (act->flag) {
                const wchar_t empty[1] = { L'\0' };
                r = RegSetValueExW(h, L"Extended", 0, REG_SZ, (const BYTE *)empty, sizeof empty);
            } else {
                r = RegDeleteValueW(h, L"Extended");
                if (r == ERROR_FILE_NOT_FOUND) r = ERROR_SUCCESS;
            }
            RegCloseKey(h);
        }
        if (r == ERROR_SUCCESS) {
            notify_shell_changed();
            snprintf(msg, sizeof msg, "%s Shift-only mode for \"%s\".",
                     act->flag ? "Enabled" : "Disabled", act->name);
            push_event(svc, CTXMENU_EVENT_OK, msg);
            rescan_verbs = true;
        } else {
            format_win32_error((DWORD)r, err, sizeof err);
            snprintf(msg, sizeof msg, "Could not update Shift-only mode: %s", err);
            push_event(svc, CTXMENU_EVENT_ERROR, msg);
        }
        break;
    }

    case ACT_VERB_ADD: {
        wchar_t *wsub = utf8_to_wide_alloc(act->subkey);
        HKEY hverb = NULL;
        LONG r = wsub ? RegCreateKeyExW(hive_to_hkey(act->hive), wsub, 0, NULL, 0,
                                        KEY_SET_VALUE | KEY_CREATE_SUB_KEY | KEY_WOW64_64KEY,
                                        NULL, &hverb, NULL)
                      : ERROR_INVALID_PARAMETER;
        free(wsub);
        bool ok = false;
        if (r == ERROR_SUCCESS) {
            ok = reg_set_sz_val(hverb, L"", act->name) &&
                 reg_set_sz_val(hverb, L"MUIVerb", act->name);
            if (ok && act->icon_path[0]) ok = reg_set_sz_val(hverb, L"Icon", act->icon_path);
            if (ok && act->position[0]) ok = reg_set_sz_val(hverb, L"Position", act->position);
            if (ok && act->flag) ok = reg_set_sz_val(hverb, L"Extended", "");
            if (ok) {
                HKEY hcmd = NULL;
                r = RegCreateKeyExW(hverb, L"command", 0, NULL, 0,
                                    KEY_SET_VALUE | KEY_WOW64_64KEY, NULL, &hcmd, NULL);
                if (r == ERROR_SUCCESS) {
                    ok = reg_set_sz_val(hcmd, L"", act->command);
                    RegCloseKey(hcmd);
                } else {
                    ok = false;
                }
            }
            RegCloseKey(hverb);
        }
        if (ok) {
            notify_shell_changed();
            snprintf(msg, sizeof msg, "Added \"%s\" to %s context menu.",
                     act->name, ctxmenu_target_short_label(act->target));
            push_event(svc, CTXMENU_EVENT_OK, msg);
            rescan_verbs = true;
        } else {
            if (r != ERROR_SUCCESS) format_win32_error((DWORD)r, err, sizeof err);
            else snprintf(err, sizeof err, "Registry write failed");
            snprintf(msg, sizeof msg, "Could not add \"%s\": %s", act->name, err);
            push_event(svc, CTXMENU_EVENT_ERROR, msg);
        }
        break;
    }

    case ACT_SUBMENU_ADD: {
        wchar_t *wsub = utf8_to_wide_alloc(act->subkey);
        HKEY hparent = NULL;
        LONG r = wsub ? RegCreateKeyExW(hive_to_hkey(act->hive), wsub, 0, NULL, 0,
                                        KEY_SET_VALUE | KEY_CREATE_SUB_KEY | KEY_WOW64_64KEY,
                                        NULL, &hparent, NULL)
                      : ERROR_INVALID_PARAMETER;
        free(wsub);
        bool ok = false;
        size_t added = 0;
        if (r == ERROR_SUCCESS) {
            /* Windows cascading submenu rule: MUIVerb + SubCommands="" and NO (Default) or command subkey */
            RegDeleteValueW(hparent, L"");
            ok = reg_set_sz_val(hparent, L"MUIVerb", act->name) &&
                 reg_set_sz_val(hparent, L"SubCommands", "");
            if (ok && act->icon_path[0]) ok = reg_set_sz_val(hparent, L"Icon", act->icon_path);
            if (ok && act->position[0]) ok = reg_set_sz_val(hparent, L"Position", act->position);
            if (ok && act->flag) ok = reg_set_sz_val(hparent, L"Extended", "");

            if (ok) {
                HKEY hshell = NULL;
                r = RegCreateKeyExW(hparent, L"shell", 0, NULL, 0,
                                    KEY_CREATE_SUB_KEY | KEY_SET_VALUE | KEY_WOW64_64KEY,
                                    NULL, &hshell, NULL);
                if (r == ERROR_SUCCESS) {
                    for (size_t i = 0; i < act->subitem_count && ok; ++i) {
                        const ctxmenu_subitem_draft *d = &act->subitems[i];
                        char ckey[160] = { 0 };
                        if (!ctxmenu_format_subitem_key(i + 1, d->label, ckey, sizeof ckey)) continue;
                        wchar_t *wckey = utf8_to_wide_alloc(ckey);
                        if (!wckey) { ok = false; break; }
                        HKEY hchild = NULL;
                        r = RegCreateKeyExW(hshell, wckey, 0, NULL, 0,
                                            KEY_SET_VALUE | KEY_CREATE_SUB_KEY | KEY_WOW64_64KEY,
                                            NULL, &hchild, NULL);
                        free(wckey);
                        if (r != ERROR_SUCCESS) { ok = false; break; }

                        ok = reg_set_sz_val(hchild, L"MUIVerb", d->label);
                        if (ok && d->icon_path[0]) ok = reg_set_sz_val(hchild, L"Icon", d->icon_path);
                        if (ok) {
                            HKEY hcmd = NULL;
                            r = RegCreateKeyExW(hchild, L"command", 0, NULL, 0,
                                                KEY_SET_VALUE | KEY_WOW64_64KEY, NULL, &hcmd, NULL);
                            if (r == ERROR_SUCCESS) {
                                ok = reg_set_sz_val(hcmd, L"", d->command);
                                RegCloseKey(hcmd);
                            } else {
                                ok = false;
                            }
                        }
                        RegCloseKey(hchild);
                        if (ok) added++;
                    }
                    RegCloseKey(hshell);
                } else {
                    ok = false;
                }
            }
            RegCloseKey(hparent);
        }
        if (ok) {
            notify_shell_changed();
            snprintf(msg, sizeof msg, "Created submenu \"%s\" (%zu %s) in %s context menu.",
                     act->name, added, added == 1 ? "item" : "items",
                     ctxmenu_target_short_label(act->target));
            push_event(svc, CTXMENU_EVENT_OK, msg);
            rescan_verbs = true;
        } else {
            if (r != ERROR_SUCCESS) format_win32_error((DWORD)r, err, sizeof err);
            else snprintf(err, sizeof err, "Registry write failed");
            snprintf(msg, sizeof msg, "Could not create submenu \"%s\": %s", act->name, err);
            push_event(svc, CTXMENU_EVENT_ERROR, msg);
        }
        break;
    }

    case ACT_SUBITEM_ADD: {
        wchar_t *wparent = utf8_to_wide_alloc(act->subkey);
        HKEY hparent = NULL;
        LONG r = wparent ? RegOpenKeyExW(hive_to_hkey(act->hive), wparent, 0,
                                         KEY_READ | KEY_SET_VALUE | KEY_CREATE_SUB_KEY | KEY_WOW64_64KEY,
                                         &hparent)
                         : ERROR_INVALID_PARAMETER;
        free(wparent);
        bool ok = false;
        if (r == ERROR_SUCCESS) {
            if (!reg_value_exists(hparent, L"SubCommands")) {
                reg_set_sz_val(hparent, L"SubCommands", "");
            }
            HKEY hshell = NULL;
            r = RegCreateKeyExW(hparent, L"shell", 0, NULL, 0,
                                KEY_READ | KEY_CREATE_SUB_KEY | KEY_SET_VALUE | KEY_WOW64_64KEY,
                                NULL, &hshell, NULL);
            if (r == ERROR_SUCCESS) {
                DWORD sub_cnt = 0;
                RegQueryInfoKeyW(hshell, NULL, NULL, NULL, &sub_cnt, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
                size_t next_idx = (size_t)sub_cnt + 1;
                char ckey[160] = { 0 };
                wchar_t *wckey = NULL;
                for (size_t attempt = 0; attempt < 64; ++attempt) {
                    if (!ctxmenu_format_subitem_key(next_idx + attempt, act->name, ckey, sizeof ckey)) break;
                    wchar_t *cand = utf8_to_wide_alloc(ckey);
                    if (!cand) break;
                    HKEY hprobe = NULL;
                    if (RegOpenKeyExW(hshell, cand, 0, KEY_READ | KEY_WOW64_64KEY, &hprobe) == ERROR_SUCCESS) {
                        RegCloseKey(hprobe);
                        free(cand);
                        continue;
                    }
                    wckey = cand;
                    break;
                }
                if (wckey) {
                    HKEY hchild = NULL;
                    r = RegCreateKeyExW(hshell, wckey, 0, NULL, 0,
                                        KEY_SET_VALUE | KEY_CREATE_SUB_KEY | KEY_WOW64_64KEY,
                                        NULL, &hchild, NULL);
                    free(wckey);
                    if (r == ERROR_SUCCESS) {
                        ok = reg_set_sz_val(hchild, L"MUIVerb", act->name);
                        if (ok && act->icon_path[0]) ok = reg_set_sz_val(hchild, L"Icon", act->icon_path);
                        if (ok) {
                            HKEY hcmd = NULL;
                            r = RegCreateKeyExW(hchild, L"command", 0, NULL, 0,
                                                KEY_SET_VALUE | KEY_WOW64_64KEY, NULL, &hcmd, NULL);
                            if (r == ERROR_SUCCESS) {
                                ok = reg_set_sz_val(hcmd, L"", act->command);
                                RegCloseKey(hcmd);
                            } else {
                                ok = false;
                            }
                        }
                        RegCloseKey(hchild);
                    }
                }
                RegCloseKey(hshell);
            }
            RegCloseKey(hparent);
        }
        if (ok) {
            notify_shell_changed();
            snprintf(msg, sizeof msg, "Added \"%s\" to submenu.", act->name);
            push_event(svc, CTXMENU_EVENT_OK, msg);
            rescan_verbs = true;
        } else {
            if (r != ERROR_SUCCESS) format_win32_error((DWORD)r, err, sizeof err);
            else snprintf(err, sizeof err, "Registry write failed");
            snprintf(msg, sizeof msg, "Could not add submenu item \"%s\": %s", act->name, err);
            push_event(svc, CTXMENU_EVENT_ERROR, msg);
        }
        break;
    }

    case ACT_SUBITEM_ENABLE: {
        wchar_t *wsub = utf8_to_wide_alloc(act->subkey);
        HKEY h = NULL;
        LONG r = wsub ? RegOpenKeyExW(hive_to_hkey(act->hive), wsub, 0,
                                      KEY_SET_VALUE | KEY_WOW64_64KEY, &h)
                      : ERROR_INVALID_PARAMETER;
        free(wsub);
        if (r == ERROR_SUCCESS) {
            if (act->flag) {
                r = RegDeleteValueW(h, L"LegacyDisable");
                if (r == ERROR_FILE_NOT_FOUND) r = ERROR_SUCCESS;
            } else {
                const wchar_t empty[1] = { L'\0' };
                r = RegSetValueExW(h, L"LegacyDisable", 0, REG_SZ, (const BYTE *)empty, sizeof empty);
            }
            RegCloseKey(h);
        }
        if (r == ERROR_SUCCESS) {
            notify_shell_changed();
            snprintf(msg, sizeof msg, "%s submenu item \"%s\".",
                     act->flag ? "Enabled" : "Disabled", act->name);
            push_event(svc, CTXMENU_EVENT_OK, msg);
            rescan_verbs = true;
        } else {
            format_win32_error((DWORD)r, err, sizeof err);
            snprintf(msg, sizeof msg, "Could not update submenu item: %s", err);
            push_event(svc, CTXMENU_EVENT_ERROR, msg);
        }
        break;
    }

    case ACT_SUBITEM_DELETE: {
        wchar_t *wsub = utf8_to_wide_alloc(act->subkey);
        LONG r = wsub ? RegDeleteTreeW(hive_to_hkey(act->hive), wsub) : ERROR_INVALID_PARAMETER;
        free(wsub);
        if (r == ERROR_SUCCESS || r == ERROR_FILE_NOT_FOUND) {
            notify_shell_changed();
            snprintf(msg, sizeof msg, "Deleted submenu item \"%s\".", act->name);
            push_event(svc, CTXMENU_EVENT_OK, msg);
            rescan_verbs = true;
        } else {
            format_win32_error((DWORD)r, err, sizeof err);
            snprintf(msg, sizeof msg, "Could not delete submenu item: %s", err);
            push_event(svc, CTXMENU_EVENT_ERROR, msg);
        }
        break;
    }

    case ACT_VERB_DELETE: {
        if (ctxmenu_is_protected_verb(act->key_name)) {
            push_event(svc, CTXMENU_EVENT_WARN, "Protected system verb cannot be deleted.");
            break;
        }
        wchar_t *wsub = utf8_to_wide_alloc(act->subkey);
        LONG r = wsub ? RegDeleteTreeW(hive_to_hkey(act->hive), wsub) : ERROR_INVALID_PARAMETER;
        free(wsub);
        if (r == ERROR_SUCCESS || r == ERROR_FILE_NOT_FOUND) {
            notify_shell_changed();
            snprintf(msg, sizeof msg, "Deleted \"%s\".", act->name);
            push_event(svc, CTXMENU_EVENT_OK, msg);
            rescan_verbs = true;
        } else {
            format_win32_error((DWORD)r, err, sizeof err);
            snprintf(msg, sizeof msg, "Could not delete \"%s\": %s", act->name, err);
            push_event(svc, CTXMENU_EVENT_ERROR, msg);
        }
        break;
    }

    case ACT_EXT_ENABLE: {
        wchar_t *wclsid = utf8_to_wide_alloc(act->clsid);
        if (!wclsid) break;
        bool ok = true;
        LONG r = ERROR_SUCCESS;

        if (!act->flag) {
            /* Disable safely via HKCU\...\Shell Extensions\Blocked (no admin required) */
            HKEY h = NULL;
            r = RegCreateKeyExW(HKEY_CURRENT_USER, BLOCKED_HKCU_SUBKEY_W, 0, NULL, 0,
                                KEY_SET_VALUE | KEY_WOW64_64KEY, NULL, &h, NULL);
            if (r == ERROR_SUCCESS) {
                ok = reg_set_sz_val(h, wclsid, act->name);
                RegCloseKey(h);
            } else {
                ok = false;
            }
        } else {
            /* Enable: remove from HKCU Blocked, HKLM Blocked (if flagged), and un-dash classic keys */
            HKEY hu = NULL;
            if (RegOpenKeyExW(HKEY_CURRENT_USER, BLOCKED_HKCU_SUBKEY_W, 0,
                              KEY_SET_VALUE | KEY_WOW64_64KEY, &hu) == ERROR_SUCCESS) {
                LONG du = RegDeleteValueW(hu, wclsid);
                if (du != ERROR_SUCCESS && du != ERROR_FILE_NOT_FOUND) {
                    r = du;
                    ok = false;
                }
                RegCloseKey(hu);
            }
            if (ok && act->flag2) {
                /* Blocked in HKLM */
                HKEY hm = NULL;
                LONG om = RegOpenKeyExW(HKEY_LOCAL_MACHINE, BLOCKED_HKLM_SUBKEY_W, 0,
                                        KEY_SET_VALUE | KEY_WOW64_64KEY, &hm);
                if (om == ERROR_SUCCESS) {
                    LONG dm = RegDeleteValueW(hm, wclsid);
                    if (dm != ERROR_SUCCESS && dm != ERROR_FILE_NOT_FOUND) {
                        r = dm;
                        ok = false;
                    }
                    RegCloseKey(hm);
                } else if (om != ERROR_FILE_NOT_FOUND) {
                    r = om;
                    ok = false;
                }
            }
            if (ok && act->flag3 && act->extra[0]) {
                /* Strip legacy '-' disable prefix from classic shellex handler (Default) values */
                char copy[768];
                snprintf(copy, sizeof copy, "%s", act->extra);
                char *line = copy;
                while (line && *line) {
                    char *nl = strchr(line, '\n');
                    if (nl) *nl = '\0';
                    HKEY hroot = NULL;
                    const char *sub = NULL;
                    if (winkit_str_starts_with_ci(line, "HKCU\\")) {
                        hroot = HKEY_CURRENT_USER;
                        sub = line + 5;
                    } else if (winkit_str_starts_with_ci(line, "HKLM\\")) {
                        hroot = HKEY_LOCAL_MACHINE;
                        sub = line + 5;
                    }
                    if (hroot && sub) {
                        wchar_t *wsub = utf8_to_wide_alloc(sub);
                        if (wsub) {
                            HKEY hh = NULL;
                            if (RegOpenKeyExW(hroot, wsub, 0, KEY_READ | KEY_SET_VALUE | KEY_WOW64_64KEY, &hh) == ERROR_SUCCESS) {
                                char cur[128] = { 0 };
                                if (reg_read_string_val(hh, L"", cur, sizeof cur) && cur[0] == '-') {
                                    reg_set_sz_val(hh, L"", cur + 1);
                                }
                                RegCloseKey(hh);
                            }
                            free(wsub);
                        }
                    }
                    line = nl ? nl + 1 : NULL;
                }
            }
        }
        free(wclsid);

        if (ok) {
            notify_shell_changed();
            suggest_explorer = true;
            snprintf(msg, sizeof msg, "%s \"%s\". Restart Explorer to apply.",
                     act->flag ? "Enabled" : "Blocked", act->name);
            push_event(svc, CTXMENU_EVENT_OK, msg);
            rescan_exts = true;
        } else {
            format_win32_error((DWORD)r, err, sizeof err);
            snprintf(msg, sizeof msg, "Could not %s \"%s\": %s",
                     act->flag ? "enable" : "block", act->name, err);
            push_event(svc, CTXMENU_EVENT_ERROR, msg);
        }
        break;
    }

    case ACT_SENDTO_ENABLE: {
        wchar_t active_dir[1024] = { 0 };
        if (!get_sendto_dir_w(active_dir, sizeof active_dir / sizeof active_dir[0])) {
            push_event(svc, CTXMENU_EVENT_ERROR, "Could not locate Windows SendTo folder.");
            break;
        }
        wchar_t *dis_dir = utf8_to_wide_alloc(svc->disabled_sendto_dir);
        wchar_t *wfname = utf8_to_wide_alloc(act->key_name);
        if (!dis_dir || !wfname) {
            free(dis_dir);
            free(wfname);
            break;
        }
        if (!act->flag) ensure_dir_recursive_w(dis_dir);

        wchar_t src[1024], dst[1024];
        if (act->flag) {
            swprintf(src, sizeof src / sizeof src[0], L"%ls\\%ls", dis_dir, wfname);
            swprintf(dst, sizeof dst / sizeof dst[0], L"%ls\\%ls", active_dir, wfname);
        } else {
            swprintf(src, sizeof src / sizeof src[0], L"%ls\\%ls", active_dir, wfname);
            swprintf(dst, sizeof dst / sizeof dst[0], L"%ls\\%ls", dis_dir, wfname);
        }

        BOOL moved = MoveFileExW(src, dst, MOVEFILE_COPY_ALLOWED | MOVEFILE_REPLACE_EXISTING);
        DWORD dw = moved ? 0 : GetLastError();
        free(dis_dir);
        free(wfname);

        if (moved) {
            notify_shell_changed();
            snprintf(msg, sizeof msg, "%s Send To item \"%s\".",
                     act->flag ? "Enabled" : "Disabled", act->name);
            push_event(svc, CTXMENU_EVENT_OK, msg);
            rescan_sendto = true;
        } else {
            format_win32_error(dw, err, sizeof err);
            snprintf(msg, sizeof msg, "Could not move \"%s\": %s", act->name, err);
            push_event(svc, CTXMENU_EVENT_ERROR, msg);
        }
        break;
    }

    case ACT_SENDTO_ADD: {
        wchar_t active_dir[1024] = { 0 };
        if (!get_sendto_dir_w(active_dir, sizeof active_dir / sizeof active_dir[0])) {
            push_event(svc, CTXMENU_EVENT_ERROR, "Could not locate Windows SendTo folder.");
            break;
        }
        char safe_name[192] = { 0 };
        if (!ctxmenu_sanitize_key_name(act->name, safe_name, sizeof safe_name)) {
            push_event(svc, CTXMENU_EVENT_ERROR, "Invalid shortcut name.");
            break;
        }
        wchar_t *wname = utf8_to_wide_alloc(safe_name);
        wchar_t *wtarget = utf8_to_wide_alloc(act->command);
        wchar_t *wargs = utf8_to_wide_alloc(act->extra);
        if (!wname || !wtarget) {
            free(wname); free(wtarget); free(wargs);
            break;
        }
        wchar_t lnk_path[1024];
        swprintf(lnk_path, sizeof lnk_path / sizeof lnk_path[0], L"%ls\\%ls.lnk", active_dir, wname);

        bool ok = create_shortcut_lnk(lnk_path, wtarget, wargs ? wargs : L"", err, sizeof err);
        free(wname); free(wtarget); free(wargs);

        if (ok) {
            notify_shell_changed();
            snprintf(msg, sizeof msg, "Added \"%s\" to Send To menu.", safe_name);
            push_event(svc, CTXMENU_EVENT_OK, msg);
            rescan_sendto = true;
        } else {
            snprintf(msg, sizeof msg, "Could not add Send To shortcut: %s", err);
            push_event(svc, CTXMENU_EVENT_ERROR, msg);
        }
        break;
    }

    case ACT_SENDTO_DELETE: {
        wchar_t *wpath = utf8_to_wide_alloc(act->subkey);
        BOOL ok = wpath ? DeleteFileW(wpath) : FALSE;
        DWORD dw = ok ? 0 : GetLastError();
        free(wpath);
        if (ok || dw == ERROR_FILE_NOT_FOUND) {
            notify_shell_changed();
            snprintf(msg, sizeof msg, "Deleted Send To item \"%s\".", act->name);
            push_event(svc, CTXMENU_EVENT_OK, msg);
            rescan_sendto = true;
        } else {
            format_win32_error(dw, err, sizeof err);
            snprintf(msg, sizeof msg, "Could not delete \"%s\": %s", act->name, err);
            push_event(svc, CTXMENU_EVENT_ERROR, msg);
        }
        break;
    }

    case ACT_SHELLNEW_ENABLE: {
        wchar_t *wparent = utf8_to_wide_alloc(act->subkey);
        wchar_t *wold = utf8_to_wide_alloc(act->key_name);
        const wchar_t *wnew = act->flag ? L"ShellNew" : L"ShellNew-";
        HKEY hp = NULL;
        LONG r = (wparent && wold)
            ? RegOpenKeyExW(hive_to_hkey(act->hive), wparent, 0,
                            KEY_READ | KEY_WRITE | DELETE | KEY_WOW64_64KEY, &hp)
            : ERROR_INVALID_PARAMETER;
        if (r == ERROR_SUCCESS) {
            r = RegRenameKey(hp, wold, wnew);
            RegCloseKey(hp);
        }
        free(wparent);
        free(wold);
        if (r == ERROR_SUCCESS) {
            notify_shell_changed();
            snprintf(msg, sizeof msg, "%s New > \"%s\" (%s).",
                     act->flag ? "Enabled" : "Disabled", act->name, act->extra);
            push_event(svc, CTXMENU_EVENT_OK, msg);
            rescan_shellnew = true;
        } else {
            format_win32_error((DWORD)r, err, sizeof err);
            snprintf(msg, sizeof msg, "Could not %s \"%s\": %s",
                     act->flag ? "enable" : "disable", act->extra, err);
            push_event(svc, CTXMENU_EVENT_ERROR, msg);
        }
        break;
    }

    case ACT_SHELLNEW_ADD: {
        char ext_norm[64] = { 0 };
        if (!ctxmenu_normalize_extension(act->key_name, ext_norm, sizeof ext_norm)) {
            push_event(svc, CTXMENU_EVENT_ERROR, "Invalid file extension.");
            break;
        }
        const char *base_a = (act->hive == CTXMENU_HIVE_HKLM) ? "SOFTWARE\\Classes" : "Software\\Classes";
        char ext_sub[256];
        char sn_sub[320];
        snprintf(ext_sub, sizeof ext_sub, "%s\\%s", base_a, ext_norm);
        snprintf(sn_sub, sizeof sn_sub, "%s\\ShellNew", ext_sub);

        /* Ensure extension has a ProgID if user gave a friendly name and none exists yet */
        wchar_t *wext = utf8_to_wide_alloc(ext_sub);
        wchar_t *wsn = utf8_to_wide_alloc(sn_sub);
        HKEY hsn = NULL;
        LONG r = wsn ? RegCreateKeyExW(hive_to_hkey(act->hive), wsn, 0, NULL, 0,
                                       KEY_SET_VALUE | KEY_WOW64_64KEY, NULL, &hsn, NULL)
                     : ERROR_INVALID_PARAMETER;
        bool ok = false;
        if (r == ERROR_SUCCESS) {
            ok = reg_set_sz_val(hsn, L"NullFile", "");
            if (ok && act->name[0]) {
                reg_set_sz_val(hsn, L"ItemName", act->name);
            }
            RegCloseKey(hsn);

            /* If extension itself has no (Default) ProgID anywhere, assign a clean WinKit ProgID so Explorer displays it */
            if (ok && wext) {
                HKEY he = NULL;
                if (RegOpenKeyExW(hive_to_hkey(act->hive), wext, 0,
                                  KEY_READ | KEY_SET_VALUE | KEY_WOW64_64KEY, &he) == ERROR_SUCCESS) {
                    char cur_pid[128] = { 0 };
                    reg_read_string_val(he, L"", cur_pid, sizeof cur_pid);
                    if (!cur_pid[0]) {
                        char hkcr_pid[128] = { 0 };
                        wchar_t *we_only = utf8_to_wide_alloc(ext_norm);
                        if (we_only) {
                            HKEY hcr = NULL;
                            if (RegOpenKeyExW(HKEY_CLASSES_ROOT, we_only, 0, KEY_READ | KEY_WOW64_64KEY, &hcr) == ERROR_SUCCESS) {
                                reg_read_string_val(hcr, L"", hkcr_pid, sizeof hkcr_pid);
                                RegCloseKey(hcr);
                            }
                            free(we_only);
                        }
                        if (!hkcr_pid[0]) {
                            char pid[128];
                            snprintf(pid, sizeof pid, "WinKit.%sfile", ext_norm + 1);
                            reg_set_sz_val(he, L"", pid);
                            char pid_sub[256];
                            snprintf(pid_sub, sizeof pid_sub, "%s\\%s", base_a, pid);
                            wchar_t *wpid = utf8_to_wide_alloc(pid_sub);
                            if (wpid) {
                                HKEY hp = NULL;
                                if (RegCreateKeyExW(hive_to_hkey(act->hive), wpid, 0, NULL, 0,
                                                    KEY_SET_VALUE | KEY_WOW64_64KEY, NULL, &hp, NULL) == ERROR_SUCCESS) {
                                    reg_set_sz_val(hp, L"", act->name[0] ? act->name : ext_norm);
                                    RegCloseKey(hp);
                                }
                                free(wpid);
                            }
                        }
                    }
                    RegCloseKey(he);
                }
            }
        }
        free(wext);
        free(wsn);

        if (ok) {
            notify_shell_changed();
            snprintf(msg, sizeof msg, "Added %s to the New context submenu.", ext_norm);
            push_event(svc, CTXMENU_EVENT_OK, msg);
            rescan_shellnew = true;
        } else {
            format_win32_error((DWORD)r, err, sizeof err);
            snprintf(msg, sizeof msg, "Could not add %s to New menu: %s", ext_norm, err);
            push_event(svc, CTXMENU_EVENT_ERROR, msg);
        }
        break;
    }

    case ACT_SHELLNEW_DELETE: {
        if (ctxmenu_is_protected_shellnew_ext(act->extra)) {
            push_event(svc, CTXMENU_EVENT_WARN, "Protected Windows New menu entry cannot be deleted.");
            break;
        }
        char full_sub[384];
        snprintf(full_sub, sizeof full_sub, "%s\\%s", act->subkey, act->key_name);
        wchar_t *wfull = utf8_to_wide_alloc(full_sub);
        LONG r = wfull ? RegDeleteTreeW(hive_to_hkey(act->hive), wfull) : ERROR_INVALID_PARAMETER;
        free(wfull);
        if (r == ERROR_SUCCESS || r == ERROR_FILE_NOT_FOUND) {
            notify_shell_changed();
            snprintf(msg, sizeof msg, "Removed %s from New menu.", act->extra);
            push_event(svc, CTXMENU_EVENT_OK, msg);
            rescan_shellnew = true;
        } else {
            format_win32_error((DWORD)r, err, sizeof err);
            snprintf(msg, sizeof msg, "Could not remove %s: %s", act->extra, err);
            push_event(svc, CTXMENU_EVENT_ERROR, msg);
        }
        break;
    }

    case ACT_RESTART_EXPLORER: {
        run_hidden_command("taskkill.exe /F /IM explorer.exe");
        Sleep(350);
        HINSTANCE res = ShellExecuteW(NULL, L"open", L"explorer.exe", NULL, NULL, SW_SHOWNORMAL);
        bool ok = (INT_PTR)res > 32;
        if (ok) {
            EnterCriticalSection(&svc->mu);
            svc->explorer_restart_recommended = false;
            LeaveCriticalSection(&svc->mu);
            push_event(svc, CTXMENU_EVENT_OK, "Windows Explorer restarted.");
        } else {
            push_event(svc, CTXMENU_EVENT_ERROR, "Could not relaunch explorer.exe.");
        }
        break;
    }

    default:
        break;
    }

    if (suggest_explorer || rescan_verbs || rescan_exts || rescan_sendto || rescan_shellnew) {
        EnterCriticalSection(&svc->mu);
        if (suggest_explorer) svc->explorer_restart_recommended = true;
        if (rescan_verbs) svc->scan_verbs_req = true;
        if (rescan_exts) svc->scan_exts_req = true;
        if (rescan_sendto) svc->scan_sendto_req = true;
        if (rescan_shellnew) svc->scan_shellnew_req = true;
        LeaveCriticalSection(&svc->mu);
    }
}

/* ---------------- Worker Thread ---------------- */

static DWORD WINAPI worker_proc(LPVOID param) {
    ctxmenu_service *svc = param;
    HRESULT co_hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);

    for (;;) {
        WaitForSingleObject(svc->ev_work, 250);

        for (;;) {
            ctxmenu_action act;
            memset(&act, 0, sizeof act);
            bool have_action = false;
            bool do_verbs = false, do_exts = false, do_sendto = false, do_shellnew = false;

            EnterCriticalSection(&svc->mu);
            if (svc->shutdown) {
                LeaveCriticalSection(&svc->mu);
                if (SUCCEEDED(co_hr)) CoUninitialize();
                return 0;
            }
            if (svc->action_count > 0) {
                act = svc->actions[svc->action_head];
                svc->action_head = (svc->action_head + 1) % CTXMENU_ACTION_CAP;
                svc->action_count--;
                svc->action_busy = true;
                snprintf(svc->active_action_label, sizeof svc->active_action_label, "%s", act.label);
                have_action = true;
            } else if (svc->scan_verbs_req) {
                svc->scan_verbs_req = false;
                svc->verbs_busy = true;
                do_verbs = true;
            } else if (svc->scan_exts_req) {
                svc->scan_exts_req = false;
                svc->exts_busy = true;
                do_exts = true;
            } else if (svc->scan_sendto_req) {
                svc->scan_sendto_req = false;
                svc->sendto_busy = true;
                do_sendto = true;
            } else if (svc->scan_shellnew_req) {
                svc->scan_shellnew_req = false;
                svc->shellnew_busy = true;
                do_shellnew = true;
            }
            LeaveCriticalSection(&svc->mu);

            if (!have_action && !do_verbs && !do_exts && !do_sendto && !do_shellnew) {
                break;
            }

            if (have_action) {
                execute_action(svc, &act);
                free(act.subitems);
                act.subitems = NULL;
                EnterCriticalSection(&svc->mu);
                svc->action_busy = false;
                svc->active_action_label[0] = '\0';
                LeaveCriticalSection(&svc->mu);
            } else if (do_verbs) {
                ctxmenu_verb_list list;
                ctxmenu_subitem_list sub_list;
                scan_all_shell_verbs(&list, &sub_list);
                bool classic = detect_classic_context_menu();
                EnterCriticalSection(&svc->mu);
                ctxmenu_verb_list_free(&svc->verbs);
                ctxmenu_subitem_list_free(&svc->subitems);
                svc->verbs = list;
                svc->subitems = sub_list;
                svc->classic_menu_enabled = classic;
                svc->verbs_busy = false;
                svc->verbs_loaded = true;
                svc->verbs_gen++;
                svc->verbs_error[0] = '\0';
                LeaveCriticalSection(&svc->mu);
            } else if (do_exts) {
                ctxmenu_ext_list list;
                scan_all_shell_exts(&list);
                EnterCriticalSection(&svc->mu);
                ctxmenu_ext_list_free(&svc->exts);
                svc->exts = list;
                svc->exts_busy = false;
                svc->exts_loaded = true;
                svc->exts_gen++;
                svc->exts_error[0] = '\0';
                LeaveCriticalSection(&svc->mu);
            } else if (do_sendto) {
                ctxmenu_sendto_list list;
                scan_all_sendto(svc, &list);
                EnterCriticalSection(&svc->mu);
                ctxmenu_sendto_list_free(&svc->sendto);
                svc->sendto = list;
                svc->sendto_busy = false;
                svc->sendto_loaded = true;
                svc->sendto_gen++;
                svc->sendto_error[0] = '\0';
                LeaveCriticalSection(&svc->mu);
            } else if (do_shellnew) {
                ctxmenu_shellnew_list list;
                scan_all_shellnew(&list);
                EnterCriticalSection(&svc->mu);
                ctxmenu_shellnew_list_free(&svc->shellnew);
                svc->shellnew = list;
                svc->shellnew_busy = false;
                svc->shellnew_loaded = true;
                svc->shellnew_gen++;
                svc->shellnew_error[0] = '\0';
                LeaveCriticalSection(&svc->mu);
            }
        }
    }
}

/* ---------------- Public Lifecycle & Queue API ---------------- */

static bool enqueue_action(ctxmenu_service *svc, const ctxmenu_action *act) {
    if (!svc || !act) return false;
    bool queued = false;
    EnterCriticalSection(&svc->mu);
    if (!svc->shutdown && svc->action_count < CTXMENU_ACTION_CAP) {
        size_t idx = (svc->action_head + svc->action_count) % CTXMENU_ACTION_CAP;
        svc->actions[idx] = *act;
        svc->action_count++;
        queued = true;
    }
    LeaveCriticalSection(&svc->mu);
    if (queued) SetEvent(svc->ev_work);
    return queued;
}

ctxmenu_service *ctxmenu_service_create(const char *settings_dir) {
    ctxmenu_service *svc = calloc(1, sizeof *svc);
    if (!svc) return NULL;

    InitializeCriticalSection(&svc->mu);
    svc->is_admin = app_is_process_elevated();
    svc->is_windows11 = detect_is_windows11();
    svc->classic_menu_enabled = detect_classic_context_menu();

    if (settings_dir && settings_dir[0]) {
        snprintf(svc->disabled_sendto_dir, sizeof svc->disabled_sendto_dir,
                 "%s\\disabled-sendto", settings_dir);
    }

    ctxmenu_verb_list_init(&svc->verbs);
    ctxmenu_subitem_list_init(&svc->subitems);
    ctxmenu_ext_list_init(&svc->exts);
    ctxmenu_sendto_list_init(&svc->sendto);
    ctxmenu_shellnew_list_init(&svc->shellnew);

    svc->ev_work = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!svc->ev_work) {
        DeleteCriticalSection(&svc->mu);
        free(svc);
        return NULL;
    }

    svc->th_worker = CreateThread(NULL, 0, worker_proc, svc, 0, NULL);
    if (!svc->th_worker) {
        CloseHandle(svc->ev_work);
        DeleteCriticalSection(&svc->mu);
        free(svc);
        return NULL;
    }

    return svc;
}

void ctxmenu_service_destroy(ctxmenu_service *svc) {
    if (!svc) return;
    EnterCriticalSection(&svc->mu);
    svc->shutdown = true;
    LeaveCriticalSection(&svc->mu);
    if (svc->ev_work) SetEvent(svc->ev_work);
    if (svc->th_worker) {
        WaitForSingleObject(svc->th_worker, 6000);
        CloseHandle(svc->th_worker);
    }
    if (svc->ev_work) CloseHandle(svc->ev_work);

    for (size_t i = 0; i < svc->action_count; ++i) {
        size_t idx = (svc->action_head + i) % CTXMENU_ACTION_CAP;
        free(svc->actions[idx].subitems);
        svc->actions[idx].subitems = NULL;
    }
    ctxmenu_verb_list_free(&svc->verbs);
    ctxmenu_subitem_list_free(&svc->subitems);
    ctxmenu_ext_list_free(&svc->exts);
    ctxmenu_sendto_list_free(&svc->sendto);
    ctxmenu_shellnew_list_free(&svc->shellnew);

    DeleteCriticalSection(&svc->mu);
    free(svc);
}

void ctxmenu_service_get_status(ctxmenu_service *svc, ctxmenu_service_status *out) {
    if (!svc || !out) return;
    memset(out, 0, sizeof *out);
    EnterCriticalSection(&svc->mu);
    out->is_admin = svc->is_admin;
    out->is_windows11 = svc->is_windows11;
    out->classic_menu_enabled = svc->classic_menu_enabled;
    out->explorer_restart_recommended = svc->explorer_restart_recommended;

    out->verbs_busy = svc->verbs_busy || svc->scan_verbs_req;
    out->verbs_loaded = svc->verbs_loaded;
    out->verbs_gen = svc->verbs_gen;
    snprintf(out->verbs_error, sizeof out->verbs_error, "%s", svc->verbs_error);

    out->exts_busy = svc->exts_busy || svc->scan_exts_req;
    out->exts_loaded = svc->exts_loaded;
    out->exts_gen = svc->exts_gen;
    snprintf(out->exts_error, sizeof out->exts_error, "%s", svc->exts_error);

    out->sendto_busy = svc->sendto_busy || svc->scan_sendto_req;
    out->sendto_loaded = svc->sendto_loaded;
    out->sendto_gen = svc->sendto_gen;
    snprintf(out->sendto_error, sizeof out->sendto_error, "%s", svc->sendto_error);

    out->shellnew_busy = svc->shellnew_busy || svc->scan_shellnew_req;
    out->shellnew_loaded = svc->shellnew_loaded;
    out->shellnew_gen = svc->shellnew_gen;
    snprintf(out->shellnew_error, sizeof out->shellnew_error, "%s", svc->shellnew_error);

    out->action_busy = svc->action_busy;
    out->queued_actions = svc->action_count;
    snprintf(out->active_action_label, sizeof out->active_action_label, "%s", svc->active_action_label);
    LeaveCriticalSection(&svc->mu);
}

bool ctxmenu_service_is_busy(ctxmenu_service *svc) {
    if (!svc) return false;
    EnterCriticalSection(&svc->mu);
    bool busy = svc->verbs_busy || svc->scan_verbs_req ||
                svc->exts_busy || svc->scan_exts_req ||
                svc->sendto_busy || svc->scan_sendto_req ||
                svc->shellnew_busy || svc->scan_shellnew_req ||
                svc->action_busy || svc->action_count > 0 ||
                svc->event_count > 0;
    LeaveCriticalSection(&svc->mu);
    return busy;
}

void ctxmenu_service_request_scan_verbs(ctxmenu_service *svc) {
    if (!svc) return;
    EnterCriticalSection(&svc->mu);
    svc->scan_verbs_req = true;
    LeaveCriticalSection(&svc->mu);
    SetEvent(svc->ev_work);
}

void ctxmenu_service_request_scan_exts(ctxmenu_service *svc) {
    if (!svc) return;
    EnterCriticalSection(&svc->mu);
    svc->scan_exts_req = true;
    LeaveCriticalSection(&svc->mu);
    SetEvent(svc->ev_work);
}

void ctxmenu_service_request_scan_sendto(ctxmenu_service *svc) {
    if (!svc) return;
    EnterCriticalSection(&svc->mu);
    svc->scan_sendto_req = true;
    LeaveCriticalSection(&svc->mu);
    SetEvent(svc->ev_work);
}

void ctxmenu_service_request_scan_shellnew(ctxmenu_service *svc) {
    if (!svc) return;
    EnterCriticalSection(&svc->mu);
    svc->scan_shellnew_req = true;
    LeaveCriticalSection(&svc->mu);
    SetEvent(svc->ev_work);
}

void ctxmenu_service_request_scan_all(ctxmenu_service *svc) {
    if (!svc) return;
    EnterCriticalSection(&svc->mu);
    svc->scan_verbs_req = true;
    svc->scan_exts_req = true;
    svc->scan_sendto_req = true;
    svc->scan_shellnew_req = true;
    LeaveCriticalSection(&svc->mu);
    SetEvent(svc->ev_work);
}

bool ctxmenu_service_copy_verbs(ctxmenu_service *svc, ctxmenu_verb_list *out) {
    if (!svc || !out) return false;
    EnterCriticalSection(&svc->mu);
    bool ok = ctxmenu_verb_list_copy(out, &svc->verbs);
    LeaveCriticalSection(&svc->mu);
    return ok;
}

bool ctxmenu_service_copy_subitems(ctxmenu_service *svc, ctxmenu_subitem_list *out) {
    if (!svc || !out) return false;
    EnterCriticalSection(&svc->mu);
    bool ok = ctxmenu_subitem_list_copy(out, &svc->subitems);
    LeaveCriticalSection(&svc->mu);
    return ok;
}

bool ctxmenu_service_copy_exts(ctxmenu_service *svc, ctxmenu_ext_list *out) {
    if (!svc || !out) return false;
    EnterCriticalSection(&svc->mu);
    bool ok = ctxmenu_ext_list_copy(out, &svc->exts);
    LeaveCriticalSection(&svc->mu);
    return ok;
}

bool ctxmenu_service_copy_sendto(ctxmenu_service *svc, ctxmenu_sendto_list *out) {
    if (!svc || !out) return false;
    EnterCriticalSection(&svc->mu);
    bool ok = ctxmenu_sendto_list_copy(out, &svc->sendto);
    LeaveCriticalSection(&svc->mu);
    return ok;
}

bool ctxmenu_service_copy_shellnew(ctxmenu_service *svc, ctxmenu_shellnew_list *out) {
    if (!svc || !out) return false;
    EnterCriticalSection(&svc->mu);
    bool ok = ctxmenu_shellnew_list_copy(out, &svc->shellnew);
    LeaveCriticalSection(&svc->mu);
    return ok;
}

bool ctxmenu_service_pop_event(ctxmenu_service *svc, ctxmenu_event *out) {
    if (!svc || !out) return false;
    bool got = false;
    EnterCriticalSection(&svc->mu);
    if (svc->event_count > 0) {
        *out = svc->events[svc->event_head];
        svc->event_head = (svc->event_head + 1) % CTXMENU_EVENT_CAP;
        svc->event_count--;
        got = true;
    }
    LeaveCriticalSection(&svc->mu);
    return got;
}

/* ---------------- Mutation Queue Wrappers ---------------- */

bool ctxmenu_service_set_classic_menu(ctxmenu_service *svc, bool enabled) {
    ctxmenu_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_SET_CLASSIC_MENU;
    act.flag = enabled;
    snprintf(act.label, sizeof act.label, "%s",
             enabled ? "Enabling Classic context menu" : "Restoring Windows 11 context menu");
    return enqueue_action(svc, &act);
}

bool ctxmenu_service_set_verb_enabled(ctxmenu_service *svc, const ctxmenu_verb_item *item, bool enabled) {
    if (!item) return false;
    ctxmenu_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_VERB_ENABLE;
    act.hive = item->hive;
    act.flag = enabled;
    snprintf(act.name, sizeof act.name, "%s", item->display_name);
    snprintf(act.key_name, sizeof act.key_name, "%s", item->key_name);
    snprintf(act.subkey, sizeof act.subkey, "%s", item->subkey_path);
    snprintf(act.label, sizeof act.label, "%s \"%s\"", enabled ? "Enabling" : "Disabling", item->display_name);
    return enqueue_action(svc, &act);
}

bool ctxmenu_service_set_verb_extended(ctxmenu_service *svc, const ctxmenu_verb_item *item, bool shift_only) {
    if (!item) return false;
    ctxmenu_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_VERB_EXTENDED;
    act.hive = item->hive;
    act.flag = shift_only;
    snprintf(act.name, sizeof act.name, "%s", item->display_name);
    snprintf(act.key_name, sizeof act.key_name, "%s", item->key_name);
    snprintf(act.subkey, sizeof act.subkey, "%s", item->subkey_path);
    snprintf(act.label, sizeof act.label, "Updating Shift-only for \"%s\"", item->display_name);
    return enqueue_action(svc, &act);
}

bool ctxmenu_service_add_verb(ctxmenu_service *svc, ctxmenu_target target, ctxmenu_hive hive,
                              const char *display_name, const char *command,
                              const char *icon_path, const char *position, bool shift_only) {
    if (!display_name || !display_name[0] || !command || !command[0]) return false;
    char key_name[128] = { 0 };
    if (!ctxmenu_sanitize_key_name(display_name, key_name, sizeof key_name)) return false;

    const char *base_classes = (hive == CTXMENU_HIVE_HKLM) ? "SOFTWARE\\Classes" : "Software\\Classes";
    ctxmenu_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_VERB_ADD;
    act.target = target;
    act.hive = hive;
    act.flag = shift_only;
    snprintf(act.name, sizeof act.name, "%s", display_name);
    snprintf(act.key_name, sizeof act.key_name, "%s", key_name);
    snprintf(act.subkey, sizeof act.subkey, "%s\\%s\\shell\\%s",
             base_classes, ctxmenu_target_reg_prefix(target), key_name);
    snprintf(act.command, sizeof act.command, "%s", command);
    if (icon_path && icon_path[0]) snprintf(act.icon_path, sizeof act.icon_path, "%s", icon_path);
    if (position && position[0]) snprintf(act.position, sizeof act.position, "%s", position);
    snprintf(act.label, sizeof act.label, "Adding \"%s\"", display_name);
    return enqueue_action(svc, &act);
}

bool ctxmenu_service_add_submenu(ctxmenu_service *svc, ctxmenu_target target, ctxmenu_hive hive,
                                 const char *display_name, const char *icon_path,
                                 const char *position, bool shift_only,
                                 const ctxmenu_subitem_draft *items, size_t item_count) {
    if (!display_name || !display_name[0] || !items || item_count == 0) return false;
    if (item_count > CTXMENU_MAX_SUBITEMS) item_count = CTXMENU_MAX_SUBITEMS;

    char key_name[128] = { 0 };
    if (!ctxmenu_sanitize_key_name(display_name, key_name, sizeof key_name)) return false;

    ctxmenu_subitem_draft *copy = calloc(item_count, sizeof *copy);
    if (!copy) return false;
    memcpy(copy, items, item_count * sizeof *copy);

    const char *base_classes = (hive == CTXMENU_HIVE_HKLM) ? "SOFTWARE\\Classes" : "Software\\Classes";
    ctxmenu_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_SUBMENU_ADD;
    act.target = target;
    act.hive = hive;
    act.flag = shift_only;
    act.subitems = copy;
    act.subitem_count = item_count;
    snprintf(act.name, sizeof act.name, "%s", display_name);
    snprintf(act.key_name, sizeof act.key_name, "%s", key_name);
    snprintf(act.subkey, sizeof act.subkey, "%s\\%s\\shell\\%s",
             base_classes, ctxmenu_target_reg_prefix(target), key_name);
    if (icon_path && icon_path[0]) snprintf(act.icon_path, sizeof act.icon_path, "%s", icon_path);
    if (position && position[0]) snprintf(act.position, sizeof act.position, "%s", position);
    snprintf(act.label, sizeof act.label, "Creating submenu \"%s\"", display_name);
    if (!enqueue_action(svc, &act)) {
        free(copy);
        return false;
    }
    return true;
}

bool ctxmenu_service_add_subitem(ctxmenu_service *svc, const ctxmenu_verb_item *parent,
                                 const char *label, const char *command, const char *icon_path) {
    if (!parent || !label || !label[0] || !command || !command[0]) return false;
    ctxmenu_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_SUBITEM_ADD;
    act.hive = parent->hive;
    snprintf(act.name, sizeof act.name, "%s", label);
    snprintf(act.subkey, sizeof act.subkey, "%s", parent->subkey_path);
    snprintf(act.command, sizeof act.command, "%s", command);
    if (icon_path && icon_path[0]) snprintf(act.icon_path, sizeof act.icon_path, "%s", icon_path);
    snprintf(act.label, sizeof act.label, "Adding \"%s\" to submenu", label);
    return enqueue_action(svc, &act);
}

bool ctxmenu_service_set_subitem_enabled(ctxmenu_service *svc, const ctxmenu_subitem *item, bool enabled) {
    if (!item) return false;
    ctxmenu_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_SUBITEM_ENABLE;
    act.hive = item->hive;
    act.flag = enabled;
    snprintf(act.name, sizeof act.name, "%s", item->display_name);
    snprintf(act.subkey, sizeof act.subkey, "%s", item->subkey_path);
    snprintf(act.label, sizeof act.label, "%s \"%s\"", enabled ? "Enabling" : "Disabling", item->display_name);
    return enqueue_action(svc, &act);
}

bool ctxmenu_service_delete_subitem(ctxmenu_service *svc, const ctxmenu_subitem *item) {
    if (!item) return false;
    ctxmenu_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_SUBITEM_DELETE;
    act.hive = item->hive;
    snprintf(act.name, sizeof act.name, "%s", item->display_name);
    snprintf(act.subkey, sizeof act.subkey, "%s", item->subkey_path);
    snprintf(act.label, sizeof act.label, "Deleting \"%s\"", item->display_name);
    return enqueue_action(svc, &act);
}

bool ctxmenu_service_delete_verb(ctxmenu_service *svc, const ctxmenu_verb_item *item) {
    if (!item || item->is_protected) return false;
    ctxmenu_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_VERB_DELETE;
    act.hive = item->hive;
    snprintf(act.name, sizeof act.name, "%s", item->display_name);
    snprintf(act.key_name, sizeof act.key_name, "%s", item->key_name);
    snprintf(act.subkey, sizeof act.subkey, "%s", item->subkey_path);
    snprintf(act.label, sizeof act.label, "Deleting \"%s\"", item->display_name);
    return enqueue_action(svc, &act);
}

bool ctxmenu_service_set_ext_enabled(ctxmenu_service *svc, const ctxmenu_ext_item *item, bool enabled) {
    if (!item || !item->clsid[0]) return false;
    ctxmenu_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_EXT_ENABLE;
    act.flag = enabled;
    act.flag2 = item->blocked_hklm;
    act.flag3 = item->disabled_by_dash;
    snprintf(act.name, sizeof act.name, "%s", item->name);
    snprintf(act.clsid, sizeof act.clsid, "%s", item->clsid);
    snprintf(act.extra, sizeof act.extra, "%s", item->reg_locations);
    snprintf(act.label, sizeof act.label, "%s \"%s\"", enabled ? "Enabling" : "Blocking", item->name);
    return enqueue_action(svc, &act);
}

bool ctxmenu_service_set_sendto_enabled(ctxmenu_service *svc, const ctxmenu_sendto_item *item, bool enabled) {
    if (!item || !item->file_name[0]) return false;
    ctxmenu_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_SENDTO_ENABLE;
    act.flag = enabled;
    snprintf(act.name, sizeof act.name, "%s", item->display_name);
    snprintf(act.key_name, sizeof act.key_name, "%s", item->file_name);
    snprintf(act.label, sizeof act.label, "%s \"%s\"", enabled ? "Enabling" : "Disabling", item->display_name);
    return enqueue_action(svc, &act);
}

bool ctxmenu_service_add_sendto_shortcut(ctxmenu_service *svc, const char *name,
                                         const char *target_path, const char *arguments) {
    if (!name || !name[0] || !target_path || !target_path[0]) return false;
    ctxmenu_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_SENDTO_ADD;
    snprintf(act.name, sizeof act.name, "%s", name);
    snprintf(act.command, sizeof act.command, "%s", target_path);
    if (arguments && arguments[0]) snprintf(act.extra, sizeof act.extra, "%s", arguments);
    snprintf(act.label, sizeof act.label, "Adding Send To \"%s\"", name);
    return enqueue_action(svc, &act);
}

bool ctxmenu_service_delete_sendto(ctxmenu_service *svc, const ctxmenu_sendto_item *item) {
    if (!item || !item->full_path[0]) return false;
    ctxmenu_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_SENDTO_DELETE;
    snprintf(act.name, sizeof act.name, "%s", item->display_name);
    snprintf(act.subkey, sizeof act.subkey, "%s", item->full_path);
    snprintf(act.label, sizeof act.label, "Deleting \"%s\"", item->display_name);
    return enqueue_action(svc, &act);
}

bool ctxmenu_service_set_shellnew_enabled(ctxmenu_service *svc, const ctxmenu_shellnew_item *item, bool enabled) {
    if (!item) return false;
    ctxmenu_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_SHELLNEW_ENABLE;
    act.hive = item->hive;
    act.flag = enabled;
    snprintf(act.name, sizeof act.name, "%s", item->display_name);
    snprintf(act.subkey, sizeof act.subkey, "%s", item->parent_subkey);
    snprintf(act.key_name, sizeof act.key_name, "%s", item->key_name);
    snprintf(act.extra, sizeof act.extra, "%s", item->extension);
    snprintf(act.label, sizeof act.label, "%s New > %s", enabled ? "Enabling" : "Disabling", item->extension);
    return enqueue_action(svc, &act);
}

bool ctxmenu_service_add_shellnew(ctxmenu_service *svc, const char *extension,
                                  const char *friendly_name, ctxmenu_hive hive) {
    if (!extension || !extension[0]) return false;
    ctxmenu_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_SHELLNEW_ADD;
    act.hive = hive;
    snprintf(act.key_name, sizeof act.key_name, "%s", extension);
    if (friendly_name && friendly_name[0]) snprintf(act.name, sizeof act.name, "%s", friendly_name);
    snprintf(act.label, sizeof act.label, "Adding New > %s", extension);
    return enqueue_action(svc, &act);
}

bool ctxmenu_service_delete_shellnew(ctxmenu_service *svc, const ctxmenu_shellnew_item *item) {
    if (!item || item->is_protected) return false;
    ctxmenu_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_SHELLNEW_DELETE;
    act.hive = item->hive;
    snprintf(act.name, sizeof act.name, "%s", item->display_name);
    snprintf(act.subkey, sizeof act.subkey, "%s", item->parent_subkey);
    snprintf(act.key_name, sizeof act.key_name, "%s", item->key_name);
    snprintf(act.extra, sizeof act.extra, "%s", item->extension);
    snprintf(act.label, sizeof act.label, "Removing New > %s", item->extension);
    return enqueue_action(svc, &act);
}

bool ctxmenu_service_restart_explorer(ctxmenu_service *svc) {
    ctxmenu_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_RESTART_EXPLORER;
    snprintf(act.label, sizeof act.label, "Restarting Windows Explorer");
    return enqueue_action(svc, &act);
}

/* ---------------- Async Non-Blocking Native File/Folder Picker ---------------- */

struct ctxmenu_file_picker {
    CRITICAL_SECTION mu;
    LONG refs;
    bool done;
    bool accepted;
    bool cancelled;
    bool pick_folder;
    HWND owner_hwnd;
    char title[160];
    char filter_name[128];
    char filter_spec[256];
    char path[1024];
};

static void picker_unref(ctxmenu_file_picker *p) {
    if (!p) return;
    if (InterlockedDecrement(&p->refs) == 0) {
        DeleteCriticalSection(&p->mu);
        free(p);
    }
}

static void picker_publish_result(ctxmenu_file_picker *p, bool accepted, const char *path) {
    if (!p) return;
    HWND restore_hwnd = NULL;
    bool cancelled = false;
    bool first_publish = false;

    EnterCriticalSection(&p->mu);
    if (!p->done) {
        p->accepted = accepted;
        snprintf(p->path, sizeof p->path, "%s", (accepted && path) ? path : "");
        p->done = true;
        restore_hwnd = p->owner_hwnd;
        cancelled = p->cancelled;
        first_publish = true;
    }
    LeaveCriticalSection(&p->mu);

    if (first_publish && !cancelled && restore_hwnd && IsWindow(restore_hwnd)) {
        SetForegroundWindow(restore_hwnd);
        PostMessageW(restore_hwnd, WM_NULL, 0, 0);
    }
}

static bool picker_resolve_lnk_fast(const wchar_t *path, wchar_t *out, size_t out_cap) {
    if (!path || !path[0] || !out || out_cap == 0) return false;
    out[0] = L'\0';
    size_t len = wcslen(path);
    if (len < 4 || _wcsicmp(path + len - 4, L".lnk") != 0) return false;

    IShellLinkW *psl = NULL;
    if (FAILED(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER,
                                &IID_IShellLinkW, (void **)&psl)) || !psl) {
        return false;
    }
    bool ok = false;
    IPersistFile *ppf = NULL;
    if (SUCCEEDED(IShellLinkW_QueryInterface(psl, &IID_IPersistFile, (void **)&ppf)) && ppf) {
        if (SUCCEEDED(IPersistFile_Load(ppf, path, STGM_READ))) {
            wchar_t raw[1024] = { 0 };
            /* Explicitly skip IShellLinkW_Resolve so Windows never invokes Distributed Link
             * Tracking (TrkWks) or network share probes. */
            if (SUCCEEDED(IShellLinkW_GetPath(psl, raw, (int)(sizeof raw / sizeof raw[0]), NULL, 0)) && raw[0]) {
                wchar_t expanded[1024] = { 0 };
                const wchar_t *final_w = raw;
                if (wcschr(raw, L'%') != NULL) {
                    DWORD n = ExpandEnvironmentStringsW(raw, expanded, (DWORD)(sizeof expanded / sizeof expanded[0]));
                    if (n > 0 && n < (DWORD)(sizeof expanded / sizeof expanded[0])) {
                        final_w = expanded;
                    }
                }
                /* Never probe remote UNC shares synchronously */
                if (!(final_w[0] == L'\\' && final_w[1] == L'\\')) {
                    wcsncpy(out, final_w, out_cap - 1);
                    out[out_cap - 1] = L'\0';
                    ok = out[0] != L'\0';
                }
            }
        }
        IPersistFile_Release(ppf);
    }
    IShellLinkW_Release(psl);
    return ok;
}

static void picker_add_known_place(IFileOpenDialog *pfd, REFKNOWNFOLDERID kfid, bool set_default) {
    PIDLIST_ABSOLUTE pidl = NULL;
    if (SUCCEEDED(SHGetKnownFolderIDList(kfid, 0, NULL, &pidl)) && pidl) {
        IShellItem *psi = NULL;
        if (SUCCEEDED(SHCreateItemFromIDList(pidl, &IID_IShellItem, (void **)&psi)) && psi) {
            IFileOpenDialog_AddPlace(pfd, psi, FDAP_BOTTOM);
            if (set_default) {
                IFileOpenDialog_SetDefaultFolder(pfd, psi);
            }
            IShellItem_Release(psi);
        }
        CoTaskMemFree(pidl);
    }
}

typedef struct {
    IFileDialogEvents iface;
    ctxmenu_file_picker *picker;
    ULONGLONG on_file_ok_tick;
    bool published;
    bool accepted;
} picker_dialog_events;

static HRESULT STDMETHODCALLTYPE picker_ev_qi(IFileDialogEvents *This, REFIID riid, void **ppv) {
    if (!ppv) return E_POINTER;
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IFileDialogEvents)) {
        *ppv = This;
        return S_OK;
    }
    *ppv = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE picker_ev_addref(IFileDialogEvents *This) {
    (void)This;
    return 1;
}

static ULONG STDMETHODCALLTYPE picker_ev_release(IFileDialogEvents *This) {
    (void)This;
    return 1;
}

static HRESULT STDMETHODCALLTYPE picker_ev_on_file_ok(IFileDialogEvents *This, IFileDialog *pfd) {
    picker_dialog_events *ev = (picker_dialog_events *)This;
    ev->on_file_ok_tick = GetTickCount64();

    IShellItem *psi = NULL;
    if (!pfd || FAILED(IFileDialog_GetResult(pfd, &psi)) || !psi) {
        return S_OK;
    }

    PWSTR wpath = NULL;
    HRESULT ret = S_OK;
    if (SUCCEEDED(IShellItem_GetDisplayName(psi, SIGDN_FILESYSPATH, &wpath)) && wpath) {
        wchar_t resolved[1024] = { 0 };
        const wchar_t *use_w = wpath;

        if (!ev->picker->pick_folder && picker_resolve_lnk_fast(wpath, resolved, sizeof resolved / sizeof resolved[0])) {
            DWORD attrs = GetFileAttributesW(resolved);
            if (attrs != INVALID_FILE_ATTRIBUTES) {
                if (attrs & FILE_ATTRIBUTE_DIRECTORY) {
                    /* Double-clicking a folder shortcut (e.g. Downloads.lnk) navigates into it */
                    IShellItem *folder_psi = NULL;
                    if (SUCCEEDED(SHCreateItemFromParsingName(resolved, NULL, &IID_IShellItem,
                                                              (void **)&folder_psi)) && folder_psi) {
                        IFileDialog_SetFolder(pfd, folder_psi);
                        IShellItem_Release(folder_psi);
                        ev->on_file_ok_tick = 0;
                        ret = S_FALSE;
                    }
                } else {
                    use_w = resolved;
                }
            }
        }

        if (ret == S_OK) {
            char chosen[1024] = { 0 };
            wide_to_utf8(use_w, chosen, sizeof chosen);
            if (chosen[0]) {
                /* Publish right inside OnFileOk before Explorer tears down the dialog window,
                 * so any slow shell/network cleanup after clicking Open never delays the UI. */
                picker_publish_result(ev->picker, true, chosen);
                ev->published = true;
                ev->accepted = true;
            }
        }
        CoTaskMemFree(wpath);
    }
    IShellItem_Release(psi);
    return ret;
}

static HRESULT STDMETHODCALLTYPE picker_ev_on_folder_changing(IFileDialogEvents *This, IFileDialog *pfd, IShellItem *psi) {
    (void)This; (void)pfd; (void)psi;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE picker_ev_on_folder_change(IFileDialogEvents *This, IFileDialog *pfd) {
    (void)This; (void)pfd;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE picker_ev_on_selection_change(IFileDialogEvents *This, IFileDialog *pfd) {
    (void)This; (void)pfd;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE picker_ev_on_share_violation(IFileDialogEvents *This, IFileDialog *pfd,
                                                              IShellItem *psi, FDE_SHAREVIOLATION_RESPONSE *resp) {
    (void)This; (void)pfd; (void)psi; (void)resp;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE picker_ev_on_type_change(IFileDialogEvents *This, IFileDialog *pfd) {
    (void)This; (void)pfd;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE picker_ev_on_overwrite(IFileDialogEvents *This, IFileDialog *pfd,
                                                        IShellItem *psi, FDE_OVERWRITE_RESPONSE *resp) {
    (void)This; (void)pfd; (void)psi; (void)resp;
    return E_NOTIMPL;
}

static CONST_VTBL IFileDialogEventsVtbl k_picker_events_vtbl = {
    picker_ev_qi,
    picker_ev_addref,
    picker_ev_release,
    picker_ev_on_file_ok,
    picker_ev_on_folder_changing,
    picker_ev_on_folder_change,
    picker_ev_on_selection_change,
    picker_ev_on_share_violation,
    picker_ev_on_type_change,
    picker_ev_on_overwrite,
};

static DWORD WINAPI picker_thread_proc(LPVOID param) {
    ctxmenu_file_picker *p = param;
    ULONGLONG t_start = GetTickCount64();
    ULONGLONG t_show_start = t_start;
    ULONGLONG t_show_end = t_start;
    HRESULT co_hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

    picker_dialog_events ev;
    memset(&ev, 0, sizeof ev);
    ev.iface.lpVtbl = &k_picker_events_vtbl;
    ev.picker = p;

    IFileOpenDialog *pfd = NULL;
    DWORD cookie = 0;
    bool advised = false;

    if (SUCCEEDED(co_hr) &&
        SUCCEEDED(CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER,
                                   &IID_IFileOpenDialog, (void **)&pfd)) && pfd) {
        DWORD opts = 0;
        if (SUCCEEDED(IFileOpenDialog_GetOptions(pfd, &opts))) {
            /* Hide Quick Access / MRU places so offline pinned network shares never stall the
             * dialog, and handle .lnk target resolution locally without TrkWks link tracking. */
            opts |= FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR | FOS_PATHMUSTEXIST |
                    FOS_DONTADDTORECENT | FOS_HIDEPINNEDPLACES | FOS_HIDEMRUPLACES;
            if (p->pick_folder) {
                opts |= FOS_PICKFOLDERS;
            } else {
                opts |= FOS_FILEMUSTEXIST | FOS_NODEREFERENCELINKS;
            }
            IFileOpenDialog_SetOptions(pfd, opts);
        }

        /* Populate fast, purely local navigation places in place of Quick Access */
        picker_add_known_place(pfd, &FOLDERID_Desktop, true);
        picker_add_known_place(pfd, &FOLDERID_Downloads, false);
        picker_add_known_place(pfd, &FOLDERID_ProgramFiles, false);
        picker_add_known_place(pfd, &FOLDERID_ProgramFilesX86, false);
        picker_add_known_place(pfd, &FOLDERID_ComputerFolder, false);

        if (p->title[0]) {
            wchar_t *wtitle = utf8_to_wide_alloc(p->title);
            if (wtitle) {
                IFileOpenDialog_SetTitle(pfd, wtitle);
                free(wtitle);
            }
        }
        if (!p->pick_folder && p->filter_spec[0]) {
            wchar_t *wname = utf8_to_wide_alloc(p->filter_name[0] ? p->filter_name : "Files");
            wchar_t *wspec = utf8_to_wide_alloc(p->filter_spec);
            if (wname && wspec) {
                COMDLG_FILTERSPEC specs[2] = {
                    { wname, wspec },
                    { L"All Files", L"*.*" },
                };
                IFileOpenDialog_SetFileTypes(pfd, 2, specs);
                IFileOpenDialog_SetFileTypeIndex(pfd, 1);
            }
            free(wname);
            free(wspec);
        }

        if (SUCCEEDED(IFileOpenDialog_Advise(pfd, &ev.iface, &cookie))) {
            advised = true;
        }

        t_show_start = GetTickCount64();
        /* Show(NULL) runs strictly on this STA thread without cross-thread input attachment */
        HRESULT hr_show = IFileOpenDialog_Show(pfd, NULL);
        t_show_end = GetTickCount64();

        if (!ev.published) {
            bool accepted = false;
            char chosen[1024] = { 0 };
            if (SUCCEEDED(hr_show)) {
                IShellItem *psi = NULL;
                if (SUCCEEDED(IFileOpenDialog_GetResult(pfd, &psi)) && psi) {
                    PWSTR wpath = NULL;
                    if (SUCCEEDED(IShellItem_GetDisplayName(psi, SIGDN_FILESYSPATH, &wpath)) && wpath) {
                        wchar_t resolved[1024] = { 0 };
                        const wchar_t *use_w = wpath;
                        if (!p->pick_folder &&
                            picker_resolve_lnk_fast(wpath, resolved, sizeof resolved / sizeof resolved[0])) {
                            DWORD attrs = GetFileAttributesW(resolved);
                            if (attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY)) {
                                use_w = resolved;
                            }
                        }
                        wide_to_utf8(use_w, chosen, sizeof chosen);
                        accepted = chosen[0] != '\0';
                        CoTaskMemFree(wpath);
                    }
                    IShellItem_Release(psi);
                }
            }
            ev.accepted = accepted;
            picker_publish_result(p, accepted, chosen);
        }

        if (advised) IFileOpenDialog_Unadvise(pfd, cookie);
    } else {
        t_show_start = GetTickCount64();
        t_show_end = t_show_start;
        picker_publish_result(p, false, "");
    }

    if (pfd) IFileOpenDialog_Release(pfd);
    if (SUCCEEDED(co_hr)) CoUninitialize();

    ULONGLONG t_end = GetTickCount64();
    app_log_info("Context Menu: file picker done (accepted=%d, init=%llums, dialog=%llums, ok_to_close=%llums, cleanup=%llums)",
                 ev.accepted ? 1 : 0,
                 (unsigned long long)(t_show_start - t_start),
                 (unsigned long long)(t_show_end - t_show_start),
                 (unsigned long long)(ev.on_file_ok_tick ? (t_show_end - ev.on_file_ok_tick) : 0),
                 (unsigned long long)(t_end - t_show_end));

    picker_unref(p);
    return 0;
}

ctxmenu_file_picker *ctxmenu_picker_start(const char *title, const char *filter_name,
                                          const char *filter_spec, bool pick_folder,
                                          void *owner_hwnd) {
    ctxmenu_file_picker *p = calloc(1, sizeof *p);
    if (!p) return NULL;
    InitializeCriticalSection(&p->mu);
    p->refs = 2; /* One for caller, one for STA worker thread */
    p->pick_folder = pick_folder;
    p->owner_hwnd = (HWND)owner_hwnd;
    if (title && title[0]) snprintf(p->title, sizeof p->title, "%s", title);
    if (filter_name && filter_name[0]) snprintf(p->filter_name, sizeof p->filter_name, "%s", filter_name);
    if (filter_spec && filter_spec[0]) snprintf(p->filter_spec, sizeof p->filter_spec, "%s", filter_spec);

    HANDLE th = CreateThread(NULL, 0, picker_thread_proc, p, 0, NULL);
    if (!th) {
        DeleteCriticalSection(&p->mu);
        free(p);
        return NULL;
    }
    CloseHandle(th);
    return p;
}

bool ctxmenu_picker_poll(ctxmenu_file_picker *picker, bool *accepted_out,
                         char *path_out, size_t path_cap) {
    if (accepted_out) *accepted_out = false;
    if (path_out && path_cap) path_out[0] = '\0';
    if (!picker) return true;

    bool done = false;
    EnterCriticalSection(&picker->mu);
    done = picker->done;
    if (done) {
        if (accepted_out) *accepted_out = picker->accepted;
        if (path_out && path_cap && picker->accepted) {
            snprintf(path_out, path_cap, "%s", picker->path);
        }
    }
    LeaveCriticalSection(&picker->mu);
    return done;
}

void ctxmenu_picker_release(ctxmenu_file_picker *picker) {
    if (!picker) return;
    EnterCriticalSection(&picker->mu);
    picker->cancelled = true;
    LeaveCriticalSection(&picker->mu);
    picker_unref(picker);
}

/* ---------------- Non-blocking OS/Shell Utilities ---------------- */

bool ctxmenu_service_reveal_in_explorer(const char *file_path) {
    if (!file_path || !file_path[0]) return false;
    char arg[1100];
    snprintf(arg, sizeof arg, "/select,\"%s\"", file_path);
    wchar_t *warg = utf8_to_wide_alloc(arg);
    if (!warg) return false;
    HINSTANCE res = ShellExecuteW(NULL, L"open", L"explorer.exe", warg, NULL, SW_SHOWNORMAL);
    free(warg);
    return (INT_PTR)res > 32;
}

bool ctxmenu_service_open_sendto_folder(void) {
    wchar_t dir[1024] = { 0 };
    if (!get_sendto_dir_w(dir, sizeof dir / sizeof dir[0])) return false;
    HINSTANCE res = ShellExecuteW(NULL, L"open", dir, NULL, NULL, SW_SHOWNORMAL);
    return (INT_PTR)res > 32;
}

bool ctxmenu_service_open_in_regedit(const char *reg_path) {
    if (!reg_path || !reg_path[0]) return false;
    char full[512] = { 0 };
    if (winkit_str_starts_with_ci(reg_path, "HKCU\\")) {
        snprintf(full, sizeof full, "Computer\\HKEY_CURRENT_USER\\%s", reg_path + 5);
    } else if (winkit_str_starts_with_ci(reg_path, "HKLM\\")) {
        snprintf(full, sizeof full, "Computer\\HKEY_LOCAL_MACHINE\\%s", reg_path + 5);
    } else if (winkit_str_starts_with_ci(reg_path, "HKCR\\")) {
        snprintf(full, sizeof full, "Computer\\HKEY_CLASSES_ROOT\\%s", reg_path + 5);
    } else {
        snprintf(full, sizeof full, "Computer\\%s", reg_path);
    }

    HKEY h = NULL;
    if (RegCreateKeyExW(HKEY_CURRENT_USER,
                        L"Software\\Microsoft\\Windows\\CurrentVersion\\Applets\\Regedit",
                        0, NULL, 0, KEY_SET_VALUE | KEY_WOW64_64KEY, NULL, &h, NULL) == ERROR_SUCCESS) {
        reg_set_sz_val(h, L"LastKey", full);
        RegCloseKey(h);
    }

    HINSTANCE res = ShellExecuteW(NULL, L"open", L"regedit.exe", L"-m", NULL, SW_SHOWNORMAL);
    return (INT_PTR)res > 32;
}

bool ctxmenu_service_write_utf8_file(const char *path, const char *content) {
    if (!path || !path[0] || !content) return false;
    wchar_t *wpath = utf8_to_wide_alloc(path);
    if (!wpath) return false;
    FILE *fp = _wfopen(wpath, L"wb");
    free(wpath);
    if (!fp) return false;
    size_t len = strlen(content);
    bool ok = (len == 0) || (fwrite(content, 1, len, fp) == len);
    if (fclose(fp) != 0) ok = false;
    return ok;
}
