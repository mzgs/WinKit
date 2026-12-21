#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0600
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif

#include <windows.h>
#include "cleaner_leftovers.h"
#include "cleaner_analyzer.h"
#include "cleaner_dupes.h"
#include "cleaner_model.h"
#include "app_log.h"
#include "winkit_common.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    LEFTOVERS_MAX_DEPTH = 48,
    LEFTOVERS_MAX_TOKENS = 16,
    LEFTOVERS_TOKEN_LEN = 48,
};

/* ---------------- String & path utilities ---------------- */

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

static bool get_env_utf8(const wchar_t *name, char *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = '\0';
    wchar_t wbuf[CLEANER_LEFTOVERS_PATH_MAX] = { 0 };
    DWORD n = GetEnvironmentVariableW(name, wbuf, (DWORD)(sizeof wbuf / sizeof wbuf[0]));
    if (n == 0 || n >= sizeof wbuf / sizeof wbuf[0]) return false;
    wide_to_utf8(wbuf, out, cap);
    return out[0] != '\0';
}

static bool normalize_local_path(const char *in, char *out, size_t cap) {
    if (!in || !in[0] || !out || cap < 4) return false;
    while (*in == ' ' || *in == '\t') ++in;
    size_t len = strlen(in);
    while (len > 0 && (in[len - 1] == ' ' || in[len - 1] == '\t')) --len;
    if (len < 2 || len >= cap) return false;
    if (!isalpha((unsigned char)in[0]) || in[1] != ':') return false;

    size_t o = 0;
    out[o++] = (char)toupper((unsigned char)in[0]);
    out[o++] = ':';
    if (len == 2) {
        out[o++] = '\\';
        out[o] = '\0';
        return true;
    }
    if (in[2] != '\\' && in[2] != '/') return false;

    bool prev_slash = false;
    for (size_t i = 2; i < len; ++i) {
        char c = (in[i] == '/') ? '\\' : in[i];
        if (c == '\\') {
            if (prev_slash) continue;
            prev_slash = true;
        } else {
            prev_slash = false;
        }
        if (o + 1 >= cap) return false;
        out[o++] = c;
    }
    while (o > 3 && out[o - 1] == '\\') --o;
    out[o] = '\0';
    return o >= 3;
}

static void join_path_utf8(const char *base, const char *child, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!base || !base[0]) return;
    if (!child || !child[0]) {
        snprintf(out, cap, "%s", base);
        return;
    }
    size_t blen = strlen(base);
    bool has_slash = blen > 0 && (base[blen - 1] == '\\' || base[blen - 1] == '/');
    snprintf(out, cap, "%s%s%s", base, has_slash ? "" : "\\", child);
}

static uint64_t filetime_to_u64(FILETIME ft) {
    return ((uint64_t)ft.dwHighDateTime << 32) | (uint64_t)ft.dwLowDateTime;
}

static void format_filetime_local(uint64_t ft_u64, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (ft_u64 == 0) {
        snprintf(out, cap, "—");
        return;
    }
    FILETIME ft, lft;
    ft.dwLowDateTime = (DWORD)(ft_u64 & 0xFFFFFFFFULL);
    ft.dwHighDateTime = (DWORD)(ft_u64 >> 32);
    SYSTEMTIME st;
    if (FileTimeToLocalFileTime(&ft, &lft) && FileTimeToSystemTime(&lft, &st)) {
        snprintf(out, cap, "%04u-%02u-%02u %02u:%02u",
                 (unsigned)st.wYear, (unsigned)st.wMonth, (unsigned)st.wDay,
                 (unsigned)st.wHour, (unsigned)st.wMinute);
    } else {
        snprintf(out, cap, "—");
    }
}

/* ---------------- Protected AppData Allowlist ---------------- */

bool cleaner_leftovers_is_protected_appdata_dir(const char *folder_name) {
    if (!folder_name || !folder_name[0]) return true;

    /* Skip GUID folders, hidden system $-prefixes, and dot-directories created by core tools. */
    if (folder_name[0] == '{' || folder_name[0] == '$') return true;

    static const char *const k_protected[] = {
        /* Windows / Microsoft core */
        "Microsoft",
        "Windows",
        "Packages",
        "Programs",
        "Temp",
        "TempLow",
        "ElevatedDiagnostics",
        "D3DSCache",
        "ConnectedDevicesPlatform",
        "CrashDumps",
        "CrashReportClient",
        "Publishers",
        "Comms",
        "PeerDistRepub",
        "VirtualStore",
        "PlaceholderTileLogoFolder",
        "History",
        "INetCache",
        "INetCookies",
        "IconCache",
        "FontCache",
        "Diagnostics",
        "DeviceMetadata",
        "GDIPFONTCACHEV1",
        "Identities",
        "OneDrive",
        "WindowsApps",
        "Application Data",
        "Local Settings",
        "Low",
        "Cache",
        "Caches",
        "SquirrelTemp",
        "CEF",
        "Assembly",
        "Speech",
        "SystemCertificates",
        "Crypto",
        "Protect",
        "Credentials",
        "Vault",
        "IdentityCRL",
        "CloudStore",
        "TileDataLayer",
        "UxTheme",
        "WebCache",
        "WMI",
        "WinRT",
        "ActionCenterCache",
        "WindowsPowerShell",
        "PowerShell",
        "MicrosoftEdge",
        "WinGet",
        /* WinKit itself */
        "WinKit",
        /* GPU / hardware drivers & shader caches */
        "NVIDIA",
        "NVIDIA Corporation",
        "AMD",
        "ATI",
        "Intel",
        "Realtek",
        "Vulkan",
        "OpenCL",
        "GLCache",
        "DXCache",
        /* Common system/developer toolchains & package managers */
        "pip",
        "npm",
        "npm-cache",
        "yarn",
        "pnpm",
        "NuGet",
        "dotnet",
        ".dotnet",
        "Go",
        "go-build",
        "Cargo",
        "Rustup",
        "Python",
        "uv",
        "node-gyp",
        "ms-playwright",
        "Java",
        "Sun",
        "Oracle",
        "Android",
        "fontconfig",
        "gtk-3.0",
    };

    for (size_t i = 0; i < sizeof(k_protected) / sizeof(k_protected[0]); ++i) {
        if (winkit_str_eq_ci(folder_name, k_protected[i])) return true;
    }
    return false;
}

/* ---------------- Installed App List & Matching ---------------- */

void cleaner_installed_app_list_init(cleaner_installed_app_list *list) {
    if (!list) return;
    memset(list, 0, sizeof *list);
}

void cleaner_installed_app_list_free(cleaner_installed_app_list *list) {
    if (!list) return;
    free(list->items);
    memset(list, 0, sizeof *list);
}

bool cleaner_installed_app_list_add(cleaner_installed_app_list *list,
                                    const char *display_name,
                                    const char *publisher,
                                    const char *install_location,
                                    const char *folder_hint) {
    if (!list) return false;
    bool has_any = (display_name && display_name[0]) ||
                   (publisher && publisher[0]) ||
                   (install_location && install_location[0]) ||
                   (folder_hint && folder_hint[0]);
    if (!has_any) return false;

    if (list->count >= list->cap) {
        size_t ncap = list->cap ? list->cap * 2 : 128;
        cleaner_installed_app *next = realloc(list->items, ncap * sizeof *next);
        if (!next) return false;
        list->items = next;
        list->cap = ncap;
    }

    cleaner_installed_app *a = &list->items[list->count++];
    memset(a, 0, sizeof *a);
    if (display_name) snprintf(a->display_name, sizeof a->display_name, "%s", display_name);
    if (publisher) snprintf(a->publisher, sizeof a->publisher, "%s", publisher);
    if (install_location) snprintf(a->install_location, sizeof a->install_location, "%s", install_location);
    if (folder_hint) snprintf(a->folder_hint, sizeof a->folder_hint, "%s", folder_hint);
    return true;
}

static bool reg_read_string_utf8(HKEY key, const wchar_t *value_name, char *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = '\0';
    wchar_t wbuf[1024];
    DWORD type = 0;
    DWORD cb = sizeof wbuf - sizeof(wchar_t);
    LSTATUS st = RegQueryValueExW(key, value_name, NULL, &type, (LPBYTE)wbuf, &cb);
    if (st != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) return false;
    size_t wchars = cb / sizeof(wchar_t);
    if (wchars >= sizeof wbuf / sizeof wbuf[0]) wchars = (sizeof wbuf / sizeof wbuf[0]) - 1;
    wbuf[wchars] = L'\0';
    wide_to_utf8(wbuf, out, cap);
    return out[0] != '\0';
}

static void extract_dir_from_icon_or_cmd(const char *raw, char *dir_out, size_t cap) {
    if (!dir_out || cap == 0) return;
    dir_out[0] = '\0';
    if (!raw || !raw[0]) return;

    char tmp[CLEANER_LEFTOVERS_PATH_MAX];
    const char *p = raw;
    while (*p == ' ' || *p == '\t') ++p;
    if (*p == '"') {
        ++p;
        size_t o = 0;
        while (*p && *p != '"' && o + 1 < sizeof tmp) tmp[o++] = *p++;
        tmp[o] = '\0';
    } else {
        size_t o = 0;
        while (*p && *p != ',' && o + 1 < sizeof tmp) tmp[o++] = *p++;
        tmp[o] = '\0';
        while (o > 0 && (tmp[o - 1] == ' ' || tmp[o - 1] == '\t')) tmp[--o] = '\0';
    }

    char *slash = strrchr(tmp, '\\');
    char *fslash = strrchr(tmp, '/');
    if (fslash && (!slash || fslash > slash)) slash = fslash;
    if (slash && slash > tmp + 2) {
        *slash = '\0';
        snprintf(dir_out, cap, "%s", tmp);
    }
}

static void extract_leaf_name(const char *path, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!path || !path[0]) return;

    size_t len = strlen(path);
    while (len > 0 && (path[len - 1] == '\\' || path[len - 1] == '/')) --len;
    if (len == 0) return;

    size_t start = len;
    while (start > 0 && path[start - 1] != '\\' && path[start - 1] != '/') --start;
    size_t slen = len - start;
    if (slen >= cap) slen = cap - 1;
    memcpy(out, path + start, slen);
    out[slen] = '\0';
}

static void collect_uninstall_hive(HKEY root, REGSAM extra_flags,
                                   cleaner_installed_app_list *out) {
    HKEY h_uninst = NULL;
    if (RegOpenKeyExW(root, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall",
                      0, KEY_READ | extra_flags, &h_uninst) != ERROR_SUCCESS) {
        return;
    }

    DWORD index = 0;
    wchar_t sub_name[256];
    for (;;) {
        DWORD sub_len = (DWORD)(sizeof sub_name / sizeof sub_name[0]);
        LSTATUS st = RegEnumKeyExW(h_uninst, index++, sub_name, &sub_len,
                                   NULL, NULL, NULL, NULL);
        if (st == ERROR_NO_MORE_ITEMS) break;
        if (st != ERROR_SUCCESS) continue;

        HKEY h_sub = NULL;
        if (RegOpenKeyExW(h_uninst, sub_name, 0, KEY_READ | extra_flags, &h_sub) != ERROR_SUCCESS) {
            continue;
        }

        char display_name[192] = { 0 };
        char publisher[128] = { 0 };
        char install_loc[CLEANER_LEFTOVERS_PATH_MAX] = { 0 };
        char folder_hint[128] = { 0 };

        reg_read_string_utf8(h_sub, L"DisplayName", display_name, sizeof display_name);
        reg_read_string_utf8(h_sub, L"Publisher", publisher, sizeof publisher);
        reg_read_string_utf8(h_sub, L"InstallLocation", install_loc, sizeof install_loc);
        if (!install_loc[0]) {
            char disp_icon[CLEANER_LEFTOVERS_PATH_MAX] = { 0 };
            if (reg_read_string_utf8(h_sub, L"DisplayIcon", disp_icon, sizeof disp_icon)) {
                extract_dir_from_icon_or_cmd(disp_icon, install_loc, sizeof install_loc);
            }
        }
        if (install_loc[0]) {
            extract_leaf_name(install_loc, folder_hint, sizeof folder_hint);
        } else {
            char key_utf8[128] = { 0 };
            wide_to_utf8(sub_name, key_utf8, sizeof key_utf8);
            if (key_utf8[0] && key_utf8[0] != '{') {
                snprintf(folder_hint, sizeof folder_hint, "%s", key_utf8);
            }
        }
        RegCloseKey(h_sub);

        if (display_name[0] || publisher[0] || install_loc[0]) {
            cleaner_installed_app_list_add(out, display_name, publisher, install_loc, folder_hint);
        }
    }

    RegCloseKey(h_uninst);
}

static void collect_program_dir(const char *base_dir, int depth, cleaner_installed_app_list *out) {
    if (!base_dir || !base_dir[0] || depth > 2) return;
    wchar_t *wbase = utf8_to_wide_alloc(base_dir);
    if (!wbase) return;

    size_t wlen = wcslen(wbase);
    bool has_slash = wlen > 0 && (wbase[wlen - 1] == L'\\' || wbase[wlen - 1] == L'/');
    size_t pat_cap = wlen + 4;
    wchar_t *pat = malloc(pat_cap * sizeof(wchar_t));
    if (!pat) {
        free(wbase);
        return;
    }
    swprintf(pat, pat_cap, L"%ls%ls*", wbase, has_slash ? L"" : L"\\");
    free(wbase);

    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW(pat, FindExInfoBasic, &fd,
                                FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    free(pat);
    if (h == INVALID_HANDLE_VALUE) return;

    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;

        char name[260];
        wide_to_utf8(fd.cFileName, name, sizeof name);
        if (!name[0]) continue;
        if (winkit_str_eq_ci(name, "Common Files") ||
            winkit_str_eq_ci(name, "WindowsApps") ||
            winkit_str_eq_ci(name, "Uninstall Information")) {
            continue;
        }

        char full[CLEANER_LEFTOVERS_PATH_MAX];
        join_path_utf8(base_dir, name, full, sizeof full);
        cleaner_installed_app_list_add(out, name, "", full, name);

        /* Also index second-level vendor subdirs like Program Files\Google\Chrome */
        if (depth == 0) {
            collect_program_dir(full, 1, out);
        }
    } while (FindNextFileW(h, &fd));

    FindClose(h);
}

size_t cleaner_leftovers_collect_installed_apps(cleaner_installed_app_list *out) {
    if (!out) return 0;
    cleaner_installed_app_list_free(out);
    cleaner_installed_app_list_init(out);

    collect_uninstall_hive(HKEY_LOCAL_MACHINE, KEY_WOW64_64KEY, out);
    collect_uninstall_hive(HKEY_LOCAL_MACHINE, KEY_WOW64_32KEY, out);
    collect_uninstall_hive(HKEY_CURRENT_USER, 0, out);

    char pf64[CLEANER_LEFTOVERS_PATH_MAX] = { 0 };
    char pf86[CLEANER_LEFTOVERS_PATH_MAX] = { 0 };
    char local_app[CLEANER_LEFTOVERS_PATH_MAX] = { 0 };

    if (get_env_utf8(L"ProgramFiles", pf64, sizeof pf64)) {
        collect_program_dir(pf64, 0, out);
    }
    if (get_env_utf8(L"ProgramFiles(x86)", pf86, sizeof pf86)) {
        if (!winkit_str_eq_ci(pf86, pf64)) {
            collect_program_dir(pf86, 0, out);
        }
    }
    if (get_env_utf8(L"LOCALAPPDATA", local_app, sizeof local_app)) {
        char user_progs[CLEANER_LEFTOVERS_PATH_MAX];
        join_path_utf8(local_app, "Programs", user_progs, sizeof user_progs);
        collect_program_dir(user_progs, 0, out);
    }

    return out->count;
}

/* ---------------- Fuzzy / Token Matching Engine ---------------- */

static void normalize_compact_alnum(const char *src, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!src) return;
    size_t o = 0;
    for (const char *p = src; *p && o + 1 < cap; ++p) {
        unsigned char c = (unsigned char)*p;
        if (isalnum(c)) {
            out[o++] = (char)tolower(c);
        }
    }
    out[o] = '\0';
}

static bool is_generic_stopword(const char *tok) {
    static const char *const k_stop[] = {
        "app", "apps", "data", "cache", "caches", "temp", "tmp",
        "local", "roaming", "locallow", "inc", "llc", "ltd", "corp",
        "corporation", "company", "software", "technologies", "technology",
        "studios", "studio", "games", "game", "systems", "system",
        "group", "labs", "lab", "media", "tools", "tool", "client",
        "server", "desktop", "windows", "win", "win32", "win64", "x64", "x86",
        "pro", "plus", "free", "home", "edition", "version", "beta", "alpha",
        "updater", "update", "helper", "service", "runtime", "common",
        "files", "program", "programs", "user", "users", "config", "settings",
        "logs", "log", "crash", "report", "reports", "the", "and", "for",
        "com", "org", "net", "io", "old", "new", "bin", "lib", "pkg",
        "application", "applications", "setup", "install", "installer",
        "uninstall", "backup", "sync", "cloud", "online", "mobile",
        "manager", "launcher", "player", "editor", "viewer", "reader",
        "writer", "driver", "plugin", "theme", "package", "packages",
    };
    for (size_t i = 0; i < sizeof(k_stop) / sizeof(k_stop[0]); ++i) {
        if (strcmp(tok, k_stop[i]) == 0) return true;
    }
    return false;
}

typedef struct {
    char tok[LEFTOVERS_MAX_TOKENS][LEFTOVERS_TOKEN_LEN];
    size_t count;
} token_bag;

static void tokenize_name(const char *src, token_bag *bag) {
    bag->count = 0;
    if (!src || !src[0]) return;

    size_t len = strlen(src);
    size_t i = 0;
    while (i < len && bag->count < LEFTOVERS_MAX_TOKENS) {
        while (i < len && !isalnum((unsigned char)src[i])) ++i;
        if (i >= len) break;

        size_t start = i;
        ++i;
        while (i < len && isalnum((unsigned char)src[i])) {
            unsigned char prev = (unsigned char)src[i - 1];
            unsigned char cur = (unsigned char)src[i];
            unsigned char next = (i + 1 < len) ? (unsigned char)src[i + 1] : 0;
            /* CamelCase split: lower->Upper or ACRONYM->Word */
            if (islower(prev) && isupper(cur)) break;
            if (isupper(prev) && isupper(cur) && islower(next)) break;
            ++i;
        }

        size_t tlen = i - start;
        if (tlen == 0) continue;
        if (tlen >= LEFTOVERS_TOKEN_LEN) tlen = LEFTOVERS_TOKEN_LEN - 1;
        char buf[LEFTOVERS_TOKEN_LEN];
        for (size_t k = 0; k < tlen; ++k) {
            buf[k] = (char)tolower((unsigned char)src[start + k]);
        }
        buf[tlen] = '\0';

        if (tlen < 3 || is_generic_stopword(buf)) continue;

        bool dup = false;
        for (size_t e = 0; e < bag->count; ++e) {
            if (strcmp(bag->tok[e], buf) == 0) {
                dup = true;
                break;
            }
        }
        if (!dup) {
            snprintf(bag->tok[bag->count++], LEFTOVERS_TOKEN_LEN, "%s", buf);
        }
    }
}

static bool match_folder_against_text(const char *norm_folder, size_t norm_flen,
                                      const token_bag *f_tokens, const char *target_text) {
    if (!target_text || !target_text[0]) return false;

    char norm_target[256];
    normalize_compact_alnum(target_text, norm_target, sizeof norm_target);
    size_t norm_tlen = strlen(norm_target);
    if (norm_tlen == 0) return false;

    /* 1. Exact compact alphanumeric match (e.g. "obs-studio" == "OBS Studio") */
    if (norm_flen >= 2 && strcmp(norm_folder, norm_target) == 0) return true;

    /* 2. Substring match on meaningful length (>= 4) non-stopword compact names */
    if (norm_flen >= 4 && !is_generic_stopword(norm_folder) &&
        strstr(norm_target, norm_folder) != NULL) {
        return true;
    }
    if (norm_tlen >= 4 && !is_generic_stopword(norm_target) &&
        strstr(norm_folder, norm_target) != NULL) {
        return true;
    }

    /* 3. Token-level intersection */
    if (f_tokens->count == 0) return false;
    token_bag t_tokens;
    tokenize_name(target_text, &t_tokens);
    if (t_tokens.count == 0) return false;

    size_t matched = 0;
    size_t longest_match = 0;
    for (size_t i = 0; i < f_tokens->count; ++i) {
        for (size_t j = 0; j < t_tokens.count; ++j) {
            if (strcmp(f_tokens->tok[i], t_tokens.tok[j]) == 0) {
                matched++;
                size_t l = strlen(f_tokens->tok[i]);
                if (l > longest_match) longest_match = l;
                break;
            }
        }
    }

    if (matched == 0) return false;
    /* All significant folder tokens matched (covers 1-token folders like "OBS", "BraveSoftware",
     * "JetBrains", "Code", and multi-token exact sets like "GoogleChrome"). */
    if (matched == f_tokens->count) return true;
    /* Multiple distinctive tokens matched */
    if (matched >= 2) return true;
    /* Single strong distinctive brand token (len >= 5, already non-stopword) */
    if (longest_match >= 5) return true;
    return false;
}

static bool is_generic_install_path_seg(const char *seg) {
    if (!seg || !seg[0]) return true;
    if (strlen(seg) == 2 && seg[1] == ':') return true;
    return winkit_str_eq_ci(seg, "Program Files") ||
           winkit_str_eq_ci(seg, "Program Files (x86)") ||
           winkit_str_eq_ci(seg, "ProgramData") ||
           winkit_str_eq_ci(seg, "Users") ||
           winkit_str_eq_ci(seg, "AppData") ||
           winkit_str_eq_ci(seg, "Local") ||
           winkit_str_eq_ci(seg, "Roaming") ||
           winkit_str_eq_ci(seg, "LocalLow") ||
           winkit_str_eq_ci(seg, "Programs") ||
           winkit_str_eq_ci(seg, "Application") ||
           winkit_str_eq_ci(seg, "Common Files") ||
           winkit_str_eq_ci(seg, "Windows") ||
           winkit_str_eq_ci(seg, "bin") ||
           winkit_str_eq_ci(seg, "app") ||
           winkit_str_eq_ci(seg, "x64") ||
           winkit_str_eq_ci(seg, "x86");
}

static bool match_folder_against_install_path(const char *norm_folder, size_t norm_flen,
                                              const token_bag *f_tokens, const char *path) {
    if (!path || !path[0]) return false;

    /* Walk individual path segments skipping generic system/profile roots */
    const char *p = path;
    while (*p) {
        while (*p == '\\' || *p == '/') ++p;
        if (!*p) break;
        const char *start = p;
        while (*p && *p != '\\' && *p != '/') ++p;
        size_t slen = (size_t)(p - start);
        if (slen == 0 || slen >= 128) continue;

        char seg[128];
        memcpy(seg, start, slen);
        seg[slen] = '\0';
        if (is_generic_install_path_seg(seg)) continue;

        if (match_folder_against_text(norm_folder, norm_flen, f_tokens, seg)) {
            return true;
        }
    }
    return false;
}

bool cleaner_leftovers_matches_installed_app(const char *folder_name,
                                             const cleaner_installed_app_list *apps) {
    if (!folder_name || !folder_name[0] || !apps || apps->count == 0) return false;

    char norm_folder[128];
    normalize_compact_alnum(folder_name, norm_folder, sizeof norm_folder);
    size_t norm_flen = strlen(norm_folder);
    if (norm_flen == 0) return false;

    token_bag f_tokens;
    tokenize_name(folder_name, &f_tokens);

    for (size_t i = 0; i < apps->count; ++i) {
        const cleaner_installed_app *a = &apps->items[i];
        if (match_folder_against_text(norm_folder, norm_flen, &f_tokens, a->display_name))
            return true;
        if (match_folder_against_text(norm_folder, norm_flen, &f_tokens, a->publisher))
            return true;
        if (match_folder_against_text(norm_folder, norm_flen, &f_tokens, a->folder_hint))
            return true;
        if (match_folder_against_install_path(norm_folder, norm_flen, &f_tokens, a->install_location))
            return true;
    }
    return false;
}

/* ---------------- Result lifecycle ---------------- */

void cleaner_leftovers_result_init(cleaner_leftovers_result *res) {
    if (!res) return;
    memset(res, 0, sizeof *res);
}

void cleaner_leftovers_result_free(cleaner_leftovers_result *res) {
    if (!res) return;
    free(res->items);
    memset(res, 0, sizeof *res);
}

bool cleaner_leftovers_result_clone(const cleaner_leftovers_result *src,
                                    cleaner_leftovers_result *dst) {
    if (!dst) return false;
    cleaner_leftovers_result_free(dst);
    if (!src) return true;

    *dst = *src;
    dst->items = NULL;
    dst->cap = 0;

    if (src->count > 0) {
        dst->items = malloc(src->count * sizeof(cleaner_leftover_item));
        if (!dst->items) {
            memset(dst, 0, sizeof *dst);
            return false;
        }
        memcpy(dst->items, src->items, src->count * sizeof(cleaner_leftover_item));
        dst->cap = src->count;
    }
    return true;
}

static bool result_push_item(cleaner_leftovers_result *res, const cleaner_leftover_item *item) {
    if (!res || !item) return false;
    if (res->count >= res->cap) {
        size_t ncap = res->cap ? res->cap * 2 : 32;
        cleaner_leftover_item *next = realloc(res->items, ncap * sizeof *next);
        if (!next) return false;
        res->items = next;
        res->cap = ncap;
    }
    res->items[res->count++] = *item;
    res->total_bytes += item->size_bytes;
    res->total_files += item->file_count;
    return true;
}

static int cmp_leftovers_by_size_desc(const void *pa, const void *pb) {
    const cleaner_leftover_item *a = pa;
    const cleaner_leftover_item *b = pb;
    if (a->size_bytes > b->size_bytes) return -1;
    if (a->size_bytes < b->size_bytes) return 1;
    return _stricmp(a->name, b->name);
}

/* ---------------- Orphaned AppData Scanner ---------------- */

typedef void (*leftovers_progress_cb)(uint64_t scanned_dirs, size_t found_count,
                                      uint64_t total_bytes, const char *current_path,
                                      void *user);

typedef struct {
    uint64_t bytes;
    uint64_t files;
    uint64_t dirs;
    uint64_t latest_ft;
} dir_measure;

static void measure_dir_recursive(const wchar_t *dir_w, int depth, bool *cancel_flag,
                                  dir_measure *m) {
    if (depth > LEFTOVERS_MAX_DEPTH) return;
    if (cancel_flag && *cancel_flag) return;

    size_t wlen = wcslen(dir_w);
    bool has_slash = wlen > 0 && (dir_w[wlen - 1] == L'\\' || dir_w[wlen - 1] == L'/');
    size_t pat_cap = wlen + 4;
    wchar_t *pat = malloc(pat_cap * sizeof(wchar_t));
    if (!pat) return;
    swprintf(pat, pat_cap, L"%ls%ls*", dir_w, has_slash ? L"" : L"\\");

    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW(pat, FindExInfoBasic, &fd,
                                FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    free(pat);
    if (h == INVALID_HANDLE_VALUE) return;

    do {
        if (cancel_flag && *cancel_flag) break;
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;

        uint64_t ft = filetime_to_u64(fd.ftLastWriteTime);
        if (ft > m->latest_ft) m->latest_ft = ft;

        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            m->dirs++;
            size_t fn_len = wcslen(fd.cFileName);
            size_t cw_cap = wlen + fn_len + 4;
            wchar_t *child_w = malloc(cw_cap * sizeof(wchar_t));
            if (!child_w) continue;
            swprintf(child_w, cw_cap, L"%ls%ls%ls", dir_w, has_slash ? L"" : L"\\", fd.cFileName);
            measure_dir_recursive(child_w, depth + 1, cancel_flag, m);
            free(child_w);
        } else {
            uint64_t fsz = ((uint64_t)fd.nFileSizeHigh << 32) | (uint64_t)fd.nFileSizeLow;
            m->bytes += fsz;
            m->files++;
        }
    } while (FindNextFileW(h, &fd));

    FindClose(h);
}

static void scan_single_appdata_root(const char *root_dir, const char *location_tag,
                                     const cleaner_installed_app_list *installed_apps,
                                     bool *cancel_flag,
                                     leftovers_progress_cb on_progress, void *progress_user,
                                     cleaner_leftovers_result *out) {
    if (!root_dir || !root_dir[0]) return;
    char norm[CLEANER_LEFTOVERS_PATH_MAX];
    if (!normalize_local_path(root_dir, norm, sizeof norm)) return;

    wchar_t *wroot = utf8_to_wide_alloc(norm);
    if (!wroot) return;

    size_t wlen = wcslen(wroot);
    bool has_slash = wlen > 0 && (wroot[wlen - 1] == L'\\' || wroot[wlen - 1] == L'/');
    size_t pat_cap = wlen + 4;
    wchar_t *pat = malloc(pat_cap * sizeof(wchar_t));
    if (!pat) {
        free(wroot);
        return;
    }
    swprintf(pat, pat_cap, L"%ls%ls*", wroot, has_slash ? L"" : L"\\");

    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW(pat, FindExInfoBasic, &fd,
                                FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    free(pat);
    if (h == INVALID_HANDLE_VALUE) {
        free(wroot);
        return;
    }

    do {
        if (cancel_flag && *cancel_flag) {
            out->cancelled = true;
            break;
        }
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;

        char name[260];
        wide_to_utf8(fd.cFileName, name, sizeof name);
        if (!name[0]) continue;

        out->scanned_dirs++;
        char full[CLEANER_LEFTOVERS_PATH_MAX];
        join_path_utf8(norm, name, full, sizeof full);

        if (on_progress) {
            on_progress(out->scanned_dirs, out->count, out->total_bytes, full, progress_user);
        }

        if (cleaner_leftovers_is_protected_appdata_dir(name)) continue;
        if (cleaner_leftovers_matches_installed_app(name, installed_apps)) continue;

        size_t fn_len = wcslen(fd.cFileName);
        size_t cw_cap = wlen + fn_len + 4;
        wchar_t *child_w = malloc(cw_cap * sizeof(wchar_t));
        if (!child_w) continue;
        swprintf(child_w, cw_cap, L"%ls%ls%ls", wroot, has_slash ? L"" : L"\\", fd.cFileName);

        dir_measure m;
        memset(&m, 0, sizeof m);
        m.latest_ft = filetime_to_u64(fd.ftLastWriteTime);
        measure_dir_recursive(child_w, 0, cancel_flag, &m);
        free(child_w);

        if (cancel_flag && *cancel_flag) {
            out->cancelled = true;
            break;
        }

        cleaner_leftover_item item;
        memset(&item, 0, sizeof item);
        item.mode = CLEANER_LEFTOVER_MODE_APPDATA;
        snprintf(item.name, sizeof item.name, "%s", name);
        snprintf(item.full_path, sizeof item.full_path, "%s", full);
        snprintf(item.location, sizeof item.location, "%s", location_tag ? location_tag : "AppData");
        item.size_bytes = m.bytes;
        item.file_count = m.files;
        item.dir_count = m.dirs;
        item.modified_ft = m.latest_ft;
        format_filetime_local(m.latest_ft, item.modified_display, sizeof item.modified_display);
        item.selected = false;
        item.can_recycle = cleaner_is_safe_recycle_path(item.full_path);

        (void)result_push_item(out, &item);
    } while (FindNextFileW(h, &fd));

    FindClose(h);
    free(wroot);
}

static bool scan_appdata_internal(const char *roaming_dir, const char *local_dir,
                                  const cleaner_installed_app_list *installed_apps,
                                  bool *cancel_flag,
                                  leftovers_progress_cb on_progress, void *progress_user,
                                  cleaner_leftovers_result *out) {
    if (!out) return false;
    cleaner_leftovers_result_free(out);
    cleaner_leftovers_result_init(out);
    out->mode = CLEANER_LEFTOVER_MODE_APPDATA;
    out->installed_apps_count = installed_apps ? installed_apps->count : 0;

    if (roaming_dir && roaming_dir[0]) {
        scan_single_appdata_root(roaming_dir, "Roaming", installed_apps, cancel_flag,
                                 on_progress, progress_user, out);
    }
    if (!out->cancelled && local_dir && local_dir[0]) {
        scan_single_appdata_root(local_dir, "Local", installed_apps, cancel_flag,
                                 on_progress, progress_user, out);
    }

    if (out->count > 1) {
        qsort(out->items, out->count, sizeof(cleaner_leftover_item), cmp_leftovers_by_size_desc);
    }
    return true;
}

bool cleaner_leftovers_scan_appdata_roots_sync(const char *roaming_dir,
                                               const char *local_dir,
                                               const cleaner_installed_app_list *installed_apps,
                                               bool *cancel_flag,
                                               cleaner_leftovers_result *out) {
    return scan_appdata_internal(roaming_dir, local_dir, installed_apps,
                                 cancel_flag, NULL, NULL, out);
}

/* ---------------- Empty Folders Scanner ---------------- */

typedef struct {
    bool is_empty;
    uint64_t subdir_count;
    uint64_t latest_ft;
} empty_walk_info;

typedef struct {
    char name[260];
    char full_path[CLEANER_LEFTOVERS_PATH_MAX];
    uint64_t subdir_count;
    uint64_t modified_ft;
} pending_empty_child;

typedef struct {
    cleaner_leftovers_result *out;
    bool *cancel_flag;
    leftovers_progress_cb on_progress;
    void *progress_user;
    uint64_t reports_since;
} empty_scan_ctx;

static void emit_empty_child(empty_scan_ctx *ctx, const char *parent_name,
                             const pending_empty_child *c) {
    cleaner_leftover_item item;
    memset(&item, 0, sizeof item);
    item.mode = CLEANER_LEFTOVER_MODE_EMPTY_DIRS;
    snprintf(item.name, sizeof item.name, "%s", c->name);
    snprintf(item.full_path, sizeof item.full_path, "%s", c->full_path);
    snprintf(item.location, sizeof item.location, "%s", parent_name ? parent_name : "");
    item.size_bytes = 0;
    item.file_count = 0;
    item.dir_count = c->subdir_count;
    item.modified_ft = c->modified_ft;
    format_filetime_local(c->modified_ft, item.modified_display, sizeof item.modified_display);
    item.selected = false;
    item.can_recycle = cleaner_is_safe_recycle_path(item.full_path);
    if (item.can_recycle) {
        (void)result_push_item(ctx->out, &item);
    }
}

static empty_walk_info walk_empty_dirs(empty_scan_ctx *ctx, const wchar_t *dir_w,
                                       const char *dir_utf8, const char *dir_name,
                                       uint64_t dir_ft, int depth) {
    empty_walk_info info = { .is_empty = false, .subdir_count = 0, .latest_ft = dir_ft };
    if (depth > LEFTOVERS_MAX_DEPTH) return info;
    if (ctx->cancel_flag && *ctx->cancel_flag) {
        ctx->out->cancelled = true;
        return info;
    }

    size_t wlen = wcslen(dir_w);
    bool has_slash = wlen > 0 && (dir_w[wlen - 1] == L'\\' || dir_w[wlen - 1] == L'/');
    size_t pat_cap = wlen + 4;
    wchar_t *pat = malloc(pat_cap * sizeof(wchar_t));
    if (!pat) return info;
    swprintf(pat, pat_cap, L"%ls%ls*", dir_w, has_slash ? L"" : L"\\");

    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW(pat, FindExInfoBasic, &fd,
                                FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    free(pat);
    if (h == INVALID_HANDLE_VALUE) {
        /* Access denied or unreadable -> never assume empty! */
        return info;
    }

    bool dir_empty = true;
    uint64_t total_empty_subdirs = 0;
    pending_empty_child *empty_children = NULL;
    size_t ec_count = 0;
    size_t ec_cap = 0;

    do {
        if (ctx->cancel_flag && *ctx->cancel_flag) {
            ctx->out->cancelled = true;
            dir_empty = false;
            break;
        }
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;

        /* Reparse points (symlinks/junctions) make parent non-empty so we never recycle them. */
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
            dir_empty = false;
            continue;
        }

        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
            /* Found a real file -> this directory is not empty. */
            dir_empty = false;
            continue;
        }

        char cname[260];
        wide_to_utf8(fd.cFileName, cname, sizeof cname);
        if (!cname[0]) {
            dir_empty = false;
            continue;
        }

        char child_utf8[CLEANER_LEFTOVERS_PATH_MAX];
        join_path_utf8(dir_utf8, cname, child_utf8, sizeof child_utf8);

        if (cleaner_dupes_is_skipped_dir(child_utf8)) {
            dir_empty = false;
            continue;
        }

        ctx->out->scanned_dirs++;
        ctx->reports_since++;
        if (ctx->on_progress && ctx->reports_since >= 64) {
            ctx->reports_since = 0;
            ctx->on_progress(ctx->out->scanned_dirs, ctx->out->count, 0,
                             child_utf8, ctx->progress_user);
        }

        size_t fn_len = wcslen(fd.cFileName);
        size_t cw_cap = wlen + fn_len + 4;
        wchar_t *child_w = malloc(cw_cap * sizeof(wchar_t));
        if (!child_w) {
            dir_empty = false;
            continue;
        }
        swprintf(child_w, cw_cap, L"%ls%ls%ls", dir_w, has_slash ? L"" : L"\\", fd.cFileName);

        uint64_t cft = filetime_to_u64(fd.ftLastWriteTime);
        empty_walk_info cinfo = walk_empty_dirs(ctx, child_w, child_utf8, cname, cft, depth + 1);
        free(child_w);

        if (cinfo.latest_ft > info.latest_ft) info.latest_ft = cinfo.latest_ft;

        if (cinfo.is_empty) {
            total_empty_subdirs += 1 + cinfo.subdir_count;
            if (ec_count >= ec_cap) {
                size_t ncap = ec_cap ? ec_cap * 2 : 8;
                pending_empty_child *next = realloc(empty_children, ncap * sizeof *next);
                if (next) {
                    empty_children = next;
                    ec_cap = ncap;
                }
            }
            if (ec_count < ec_cap) {
                pending_empty_child *pc = &empty_children[ec_count++];
                snprintf(pc->name, sizeof pc->name, "%s", cname);
                snprintf(pc->full_path, sizeof pc->full_path, "%s", child_utf8);
                pc->subdir_count = cinfo.subdir_count;
                pc->modified_ft = cinfo.latest_ft;
            }
        } else {
            dir_empty = false;
        }
    } while (FindNextFileW(h, &fd));

    FindClose(h);

    bool cancelled = ctx->out->cancelled || (ctx->cancel_flag && *ctx->cancel_flag);
    bool can_coalesce = !cancelled && depth > 0 && dir_empty &&
                        cleaner_is_safe_recycle_path(dir_utf8);

    if (can_coalesce) {
        info.is_empty = true;
        info.subdir_count = total_empty_subdirs;
    } else if (!cancelled) {
        for (size_t i = 0; i < ec_count; ++i) {
            emit_empty_child(ctx, dir_name, &empty_children[i]);
        }
        info.is_empty = false;
    }

    free(empty_children);
    return info;
}

static int cmp_empty_by_name_asc(const void *pa, const void *pb) {
    const cleaner_leftover_item *a = pa;
    const cleaner_leftover_item *b = pb;
    return _stricmp(a->full_path, b->full_path);
}

static bool scan_empty_internal(const char *root_path, bool *cancel_flag,
                                leftovers_progress_cb on_progress, void *progress_user,
                                cleaner_leftovers_result *out) {
    if (!out || !root_path || !root_path[0]) return false;
    cleaner_leftovers_result_free(out);
    cleaner_leftovers_result_init(out);
    out->mode = CLEANER_LEFTOVER_MODE_EMPTY_DIRS;

    char norm[CLEANER_LEFTOVERS_PATH_MAX];
    if (!normalize_local_path(root_path, norm, sizeof norm)) return false;

    wchar_t *wroot = utf8_to_wide_alloc(norm);
    if (!wroot) return false;
    DWORD attrs = GetFileAttributesW(wroot);
    if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY)) {
        free(wroot);
        return false;
    }

    char root_name[128] = { 0 };
    extract_leaf_name(norm, root_name, sizeof root_name);
    if (!root_name[0]) snprintf(root_name, sizeof root_name, "%s", norm);

    empty_scan_ctx ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.out = out;
    ctx.cancel_flag = cancel_flag;
    ctx.on_progress = on_progress;
    ctx.progress_user = progress_user;

    if (on_progress) on_progress(0, 0, 0, norm, progress_user);
    (void)walk_empty_dirs(&ctx, wroot, norm, root_name, 0, 0);
    free(wroot);

    if (out->count > 1) {
        qsort(out->items, out->count, sizeof(cleaner_leftover_item), cmp_empty_by_name_asc);
    }
    return true;
}

bool cleaner_leftovers_scan_empty_dirs_sync(const char *root_path,
                                            bool *cancel_flag,
                                            cleaner_leftovers_result *out) {
    return scan_empty_internal(root_path, cancel_flag, NULL, NULL, out);
}

/* ---------------- Recycle Selected ---------------- */

size_t cleaner_leftovers_recycle_selected(cleaner_leftovers_result *res,
                                          uint64_t *freed_bytes_out,
                                          size_t *failed_count_out,
                                          char *last_err, size_t err_cap) {
    if (freed_bytes_out) *freed_bytes_out = 0;
    if (failed_count_out) *failed_count_out = 0;
    if (last_err && err_cap > 0) last_err[0] = '\0';
    if (!res || !res->items || res->count == 0) return 0;

    size_t deleted = 0;
    size_t failed = 0;
    uint64_t freed = 0;

    size_t write_idx = 0;
    uint64_t new_total_bytes = 0;
    uint64_t new_total_files = 0;

    for (size_t i = 0; i < res->count; ++i) {
        cleaner_leftover_item *it = &res->items[i];
        if (it->selected) {
            char err[200] = { 0 };
            if (cleaner_send_to_recycle_bin(it->full_path, err, sizeof err)) {
                deleted++;
                freed += it->size_bytes;
                continue; /* Drop from remaining list */
            } else {
                failed++;
                if (last_err && err_cap > 0 && err[0]) {
                    snprintf(last_err, err_cap, "%s", err);
                }
            }
        }
        if (write_idx != i) res->items[write_idx] = res->items[i];
        new_total_bytes += res->items[write_idx].size_bytes;
        new_total_files += res->items[write_idx].file_count;
        write_idx++;
    }

    res->count = write_idx;
    res->total_bytes = new_total_bytes;
    res->total_files = new_total_files;

    if (freed_bytes_out) *freed_bytes_out = freed;
    if (failed_count_out) *failed_count_out = failed;
    return deleted;
}

/* ---------------- Async Leftovers Service ---------------- */

struct cleaner_leftovers_service {
    CRITICAL_SECTION mu;
    bool shutdown;

    HANDLE ev_work;
    HANDLE th_worker;

    /* Pending request */
    bool scan_requested;
    cleaner_leftover_mode req_mode;
    char req_root[CLEANER_LEFTOVERS_PATH_MAX];
    bool cancel_flag;

    /* Live status */
    bool scan_busy;
    bool scan_loaded;
    cleaner_leftover_mode active_mode;
    uint64_t generation;

    char active_root[CLEANER_LEFTOVERS_PATH_MAX];
    char current_path[CLEANER_LEFTOVERS_PATH_MAX];
    uint64_t scanned_dirs;
    size_t found_count;
    uint64_t total_bytes;
    size_t installed_apps_count;
    char error[160];

    cleaner_leftovers_result result;
};

static void lock_lo(cleaner_leftovers_service *s) { EnterCriticalSection(&s->mu); }
static void unlock_lo(cleaner_leftovers_service *s) { LeaveCriticalSection(&s->mu); }

static void on_leftovers_progress(uint64_t scanned_dirs, size_t found_count,
                                  uint64_t total_bytes, const char *current_path,
                                  void *user) {
    cleaner_leftovers_service *s = user;
    lock_lo(s);
    s->scanned_dirs = scanned_dirs;
    s->found_count = found_count;
    s->total_bytes = total_bytes;
    if (current_path) {
        snprintf(s->current_path, sizeof s->current_path, "%s", current_path);
    }
    unlock_lo(s);
}

static DWORD WINAPI leftovers_worker_thread(LPVOID param) {
    cleaner_leftovers_service *s = param;
    for (;;) {
        WaitForSingleObject(s->ev_work, INFINITE);

        for (;;) {
            lock_lo(s);
            if (s->shutdown) {
                unlock_lo(s);
                return 0;
            }
            if (!s->scan_requested) {
                unlock_lo(s);
                break;
            }

            cleaner_leftover_mode mode = s->req_mode;
            char root[CLEANER_LEFTOVERS_PATH_MAX];
            snprintf(root, sizeof root, "%s", s->req_root);

            s->scan_requested = false;
            s->scan_busy = true;
            s->cancel_flag = false;
            s->active_mode = mode;
            s->scanned_dirs = 0;
            s->found_count = 0;
            s->total_bytes = 0;
            s->installed_apps_count = 0;
            s->error[0] = '\0';
            snprintf(s->active_root, sizeof s->active_root, "%s",
                     mode == CLEANER_LEFTOVER_MODE_APPDATA ? "%APPDATA% & %LOCALAPPDATA%" : root);
            s->current_path[0] = '\0';
            unlock_lo(s);

            cleaner_leftovers_result next_res;
            cleaner_leftovers_result_init(&next_res);
            bool ok = false;

            if (mode == CLEANER_LEFTOVER_MODE_APPDATA) {
                cleaner_installed_app_list apps;
                cleaner_installed_app_list_init(&apps);
                size_t app_count = cleaner_leftovers_collect_installed_apps(&apps);

                lock_lo(s);
                s->installed_apps_count = app_count;
                unlock_lo(s);

                char roaming[CLEANER_LEFTOVERS_PATH_MAX] = { 0 };
                char local[CLEANER_LEFTOVERS_PATH_MAX] = { 0 };
                get_env_utf8(L"APPDATA", roaming, sizeof roaming);
                get_env_utf8(L"LOCALAPPDATA", local, sizeof local);

                ok = scan_appdata_internal(roaming, local, &apps, &s->cancel_flag,
                                           on_leftovers_progress, s, &next_res);
                cleaner_installed_app_list_free(&apps);
            } else {
                ok = scan_empty_internal(root, &s->cancel_flag,
                                         on_leftovers_progress, s, &next_res);
            }

            lock_lo(s);
            if (ok) {
                cleaner_leftovers_result_free(&s->result);
                s->result = next_res;
                s->scan_loaded = true;
                s->scanned_dirs = s->result.scanned_dirs;
                s->found_count = s->result.count;
                s->total_bytes = s->result.total_bytes;
                s->installed_apps_count = s->result.installed_apps_count;
                s->error[0] = '\0';
            } else {
                cleaner_leftovers_result_free(&next_res);
                if (mode == CLEANER_LEFTOVER_MODE_APPDATA) {
                    snprintf(s->error, sizeof s->error, "Could not scan AppData folders.");
                } else {
                    snprintf(s->error, sizeof s->error,
                             "Could not scan '%s' (folder missing or inaccessible).", root);
                }
            }
            s->scan_busy = false;
            s->cancel_flag = false;
            s->current_path[0] = '\0';
            s->generation++;
            size_t found = s->result.count;
            uint64_t bytes = s->result.total_bytes;
            unlock_lo(s);

            if (ok) {
                char sz[32];
                cleaner_format_bytes(bytes, sz, sizeof sz);
                if (mode == CLEANER_LEFTOVER_MODE_APPDATA) {
                    app_log_info("Leftovers: AppData scan found %zu likely leftovers (%s)", found, sz);
                } else {
                    app_log_info("Leftovers: Empty folder scan of %s found %zu empty trees", root, found);
                }
            }
        }
    }
}

cleaner_leftovers_service *cleaner_leftovers_service_create(void) {
    cleaner_leftovers_service *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    InitializeCriticalSection(&s->mu);
    cleaner_leftovers_result_init(&s->result);
    s->generation = 1;

    s->ev_work = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!s->ev_work) {
        DeleteCriticalSection(&s->mu);
        free(s);
        return NULL;
    }

    s->th_worker = CreateThread(NULL, 0, leftovers_worker_thread, s, 0, NULL);
    if (!s->th_worker) {
        CloseHandle(s->ev_work);
        DeleteCriticalSection(&s->mu);
        free(s);
        return NULL;
    }
    return s;
}

void cleaner_leftovers_service_destroy(cleaner_leftovers_service *svc) {
    if (!svc) return;
    lock_lo(svc);
    svc->shutdown = true;
    svc->cancel_flag = true;
    unlock_lo(svc);

    SetEvent(svc->ev_work);
    if (svc->th_worker) {
        WaitForSingleObject(svc->th_worker, 5000);
        CloseHandle(svc->th_worker);
    }
    if (svc->ev_work) CloseHandle(svc->ev_work);
    cleaner_leftovers_result_free(&svc->result);
    DeleteCriticalSection(&svc->mu);
    free(svc);
}

bool cleaner_leftovers_service_request_appdata_scan(cleaner_leftovers_service *svc) {
    if (!svc) return false;
    lock_lo(svc);
    svc->req_mode = CLEANER_LEFTOVER_MODE_APPDATA;
    svc->req_root[0] = '\0';
    svc->scan_requested = true;
    if (svc->scan_busy) svc->cancel_flag = true;
    unlock_lo(svc);
    SetEvent(svc->ev_work);
    return true;
}

bool cleaner_leftovers_service_request_empty_scan(cleaner_leftovers_service *svc,
                                                  const char *root_path) {
    if (!svc || !root_path || !root_path[0]) return false;
    char norm[CLEANER_LEFTOVERS_PATH_MAX];
    if (!normalize_local_path(root_path, norm, sizeof norm)) return false;

    lock_lo(svc);
    svc->req_mode = CLEANER_LEFTOVER_MODE_EMPTY_DIRS;
    snprintf(svc->req_root, sizeof svc->req_root, "%s", norm);
    svc->scan_requested = true;
    if (svc->scan_busy) svc->cancel_flag = true;
    unlock_lo(svc);
    SetEvent(svc->ev_work);
    return true;
}

void cleaner_leftovers_service_cancel(cleaner_leftovers_service *svc) {
    if (!svc) return;
    lock_lo(svc);
    svc->cancel_flag = true;
    svc->scan_requested = false;
    unlock_lo(svc);
}

void cleaner_leftovers_service_get_status(cleaner_leftovers_service *svc,
                                          cleaner_leftovers_status *out) {
    if (!svc || !out) return;
    memset(out, 0, sizeof *out);
    lock_lo(svc);
    out->scan_busy = svc->scan_busy || svc->scan_requested;
    out->scan_loaded = svc->scan_loaded;
    out->cancel_requested = svc->cancel_flag;
    out->cancelled = svc->result.cancelled;
    out->mode = svc->scan_busy ? svc->active_mode : svc->result.mode;
    out->generation = svc->generation;
    snprintf(out->root_path, sizeof out->root_path, "%s", svc->active_root);
    snprintf(out->current_path, sizeof out->current_path, "%s", svc->current_path);
    out->scanned_dirs = svc->scanned_dirs;
    out->found_count = svc->found_count;
    out->total_bytes = svc->total_bytes;
    out->installed_apps_count = svc->installed_apps_count;
    snprintf(out->error, sizeof out->error, "%s", svc->error);
    unlock_lo(svc);
}

bool cleaner_leftovers_service_is_busy(cleaner_leftovers_service *svc) {
    if (!svc) return false;
    lock_lo(svc);
    bool busy = svc->scan_busy || svc->scan_requested;
    unlock_lo(svc);
    return busy;
}

bool cleaner_leftovers_service_copy_result(cleaner_leftovers_service *svc,
                                           cleaner_leftovers_result *out) {
    if (!svc || !out) return false;
    lock_lo(svc);
    bool ok = cleaner_leftovers_result_clone(&svc->result, out);
    unlock_lo(svc);
    return ok;
}
