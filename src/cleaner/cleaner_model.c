#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0600
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif

#include <windows.h>
#include <cui/cui.h>
#include "cleaner_model.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *cleaner_category_label(cleaner_category cat) {
    switch (cat) {
    case CLEANER_CAT_SYSTEM:   return "System";
    case CLEANER_CAT_CACHE:    return "Caches";
    case CLEANER_CAT_BROWSERS: return "Browsers";
    case CLEANER_CAT_APPS:     return "Apps";
    default:                   return "System";
    }
}

const char *cleaner_category_icon(cleaner_category cat) {
    switch (cat) {
    case CLEANER_CAT_SYSTEM:   return CUI_ICON_SERVER;
    case CLEANER_CAT_CACHE:    return CUI_ICON_LAYERS;
    case CLEANER_CAT_BROWSERS: return CUI_ICON_GLOBE;
    case CLEANER_CAT_APPS:     return CUI_ICON_PACKAGE;
    default:                   return CUI_ICON_SPARKLES;
    }
}

const char *cleaner_risk_label(cleaner_risk risk) {
    switch (risk) {
    case CLEANER_RISK_SAFE:     return "Safe";
    case CLEANER_RISK_MODERATE: return "Moderate";
    default:                    return "Safe";
    }
}

bool cleaner_str_eq_ci(const char *a, const char *b) {
    if (!a) a = "";
    if (!b) b = "";
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

bool cleaner_str_contains_ci(const char *text, const char *query) {
    if (!query || !query[0]) return true;
    if (!text || !text[0]) return false;
    for (; *text; ++text) {
        const char *a = text;
        const char *b = query;
        while (*a && *b && tolower((unsigned char)*a) == tolower((unsigned char)*b)) {
            ++a;
            ++b;
        }
        if (!*b) return true;
    }
    return false;
}

void cleaner_format_bytes(uint64_t bytes, char *out, size_t cap) {
    if (!out || cap == 0) return;
    static const char *const units[] = { "B", "KB", "MB", "GB", "TB" };
    double val = (double)bytes;
    int unit = 0;
    while (val >= 1024.0 && unit < 4) {
        val /= 1024.0;
        unit++;
    }
    if (unit == 0) {
        snprintf(out, cap, "%llu B", (unsigned long long)bytes);
    } else if (val >= 100.0) {
        snprintf(out, cap, "%.0f %s", val, units[unit]);
    } else {
        snprintf(out, cap, "%.1f %s", val, units[unit]);
    }
}

bool cleaner_format_badge_bytes(uint64_t bytes, char *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = '\0';
    if (bytes < 1024ULL * 1024ULL) return false;
    double mb = (double)bytes / (1024.0 * 1024.0);
    if (mb >= 1024.0) {
        snprintf(out, cap, "%.1f GB", mb / 1024.0);
    } else if (mb >= 100.0) {
        snprintf(out, cap, "%.0f MB", mb);
    } else {
        snprintf(out, cap, "%.1f MB", mb);
    }
    return true;
}

bool cleaner_wildcard_match_ci(const char *pattern, const char *text) {
    if (!pattern || !pattern[0]) return true;
    if (!text) return false;
    const char *p = pattern;
    const char *t = text;
    const char *star_p = NULL;
    const char *star_t = NULL;
    while (*t) {
        if (*p == '*') {
            star_p = ++p;
            star_t = t;
        } else if (*p == '?' || tolower((unsigned char)*p) == tolower((unsigned char)*t)) {
            ++p;
            ++t;
        } else if (star_p) {
            p = star_p;
            t = ++star_t;
        } else {
            return false;
        }
    }
    while (*p == '*') ++p;
    return *p == '\0';
}

bool cleaner_is_safe_cleanup_path(const char *path) {
    if (!path || !path[0]) return false;

    /* Must be a local drive-letter absolute path like C:\... (not UNC or relative). */
    if (!isalpha((unsigned char)path[0]) || path[1] != ':' ||
        (path[2] != '\\' && path[2] != '/')) {
        return false;
    }

    /* Normalize slashes and trim trailing separators. */
    char norm[CLEANER_PATH_MAX];
    size_t len = strlen(path);
    if (len >= sizeof norm) return false;
    for (size_t i = 0; i < len; ++i) {
        norm[i] = (path[i] == '/') ? '\\' : path[i];
    }
    norm[len] = '\0';
    while (len > 3 && norm[len - 1] == '\\') {
        norm[--len] = '\0';
    }
    if (len <= 3) return false; /* Drive root like C:\ */

    /* Split segments after X:\ and reject any "." or ".." traversal or empty segments. */
    const char *segs[32];
    size_t seg_lens[32];
    size_t seg_count = 0;
    const char *p = norm + 3;
    while (*p) {
        const char *start = p;
        while (*p && *p != '\\') ++p;
        size_t slen = (size_t)(p - start);
        if (slen == 0) return false;
        if ((slen == 1 && start[0] == '.') ||
            (slen == 2 && start[0] == '.' && start[1] == '.')) {
            return false;
        }
        if (seg_count < 32) {
            segs[seg_count] = start;
            seg_lens[seg_count] = slen;
            seg_count++;
        }
        if (*p == '\\') ++p;
    }

    if (seg_count < 2) return false; /* Reject X:\Windows, X:\Users, X:\ProgramData, etc. */

    /* Helper to compare segment i case-insensitively. */
    char seg0[64] = { 0 };
    char seg1[64] = { 0 };
    char seg2[64] = { 0 };
    char seg3[64] = { 0 };
    if (seg_count > 0 && seg_lens[0] < sizeof seg0) {
        memcpy(seg0, segs[0], seg_lens[0]);
        seg0[seg_lens[0]] = '\0';
    }
    if (seg_count > 1 && seg_lens[1] < sizeof seg1) {
        memcpy(seg1, segs[1], seg_lens[1]);
        seg1[seg_lens[1]] = '\0';
    }
    if (seg_count > 2 && seg_lens[2] < sizeof seg2) {
        memcpy(seg2, segs[2], seg_lens[2]);
        seg2[seg_lens[2]] = '\0';
    }
    if (seg_count > 3 && seg_lens[3] < sizeof seg3) {
        memcpy(seg3, segs[3], seg_lens[3]);
        seg3[seg_lens[3]] = '\0';
    }

    /* Block critical Windows OS subdirectories. */
    if (cleaner_str_eq_ci(seg0, "Windows")) {
        if (cleaner_str_eq_ci(seg1, "System32") ||
            cleaner_str_eq_ci(seg1, "SysWOW64") ||
            cleaner_str_eq_ci(seg1, "WinSxS") ||
            cleaner_str_eq_ci(seg1, "Boot") ||
            cleaner_str_eq_ci(seg1, "Fonts") ||
            cleaner_str_eq_ci(seg1, "INF") ||
            cleaner_str_eq_ci(seg1, "servicing")) {
            return false;
        }
    }

    /* Block Program Files trees entirely. */
    if (cleaner_str_eq_ci(seg0, "Program Files") ||
        cleaner_str_eq_ci(seg0, "Program Files (x86)")) {
        return false;
    }

    /* Protect user profile roots and personal folders. */
    if (cleaner_str_eq_ci(seg0, "Users")) {
        if (seg_count <= 2) return false; /* C:\Users\<name> */
        if (cleaner_str_eq_ci(seg2, "Desktop") ||
            cleaner_str_eq_ci(seg2, "Documents") ||
            cleaner_str_eq_ci(seg2, "Downloads") ||
            cleaner_str_eq_ci(seg2, "Pictures") ||
            cleaner_str_eq_ci(seg2, "Videos") ||
            cleaner_str_eq_ci(seg2, "Music") ||
            cleaner_str_eq_ci(seg2, "OneDrive") ||
            cleaner_str_eq_ci(seg2, "Favorites") ||
            cleaner_str_eq_ci(seg2, "Contacts")) {
            return false;
        }
        if (cleaner_str_eq_ci(seg2, "AppData")) {
            /* Reject C:\Users\<name>\AppData and C:\Users\<name>\AppData\Local|Roaming|LocalLow */
            if (seg_count <= 4) return false;
            if (cleaner_str_eq_ci(seg3, "Local") ||
                cleaner_str_eq_ci(seg3, "Roaming") ||
                cleaner_str_eq_ci(seg3, "LocalLow")) {
                /* Must be a child folder inside AppData\Local\... */
                return seg_count >= 5;
            }
        }
    }

    return true;
}

/* ---------------- Default target resolution ---------------- */

static void wide_to_utf8(const wchar_t *w, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!w || !w[0]) return;
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL);
    if (n <= 0) out[0] = '\0';
    else out[cap - 1] = '\0';
}

static bool get_env_utf8(const wchar_t *name, char *out, size_t cap) {
    wchar_t wbuf[CLEANER_PATH_MAX] = { 0 };
    DWORD n = GetEnvironmentVariableW(name, wbuf, (DWORD)(sizeof wbuf / sizeof wbuf[0]));
    if (n == 0 || n >= sizeof wbuf / sizeof wbuf[0]) {
        if (out && cap > 0) out[0] = '\0';
        return false;
    }
    wide_to_utf8(wbuf, out, cap);
    return out[0] != '\0';
}

static void target_add_path(cleaner_target *t, const char *path) {
    if (!t || !path || !path[0] || t->path_count >= CLEANER_MAX_PATHS) return;
    if (!cleaner_is_safe_cleanup_path(path)) return;
    for (size_t i = 0; i < t->path_count; ++i) {
        if (cleaner_str_eq_ci(t->paths[i], path)) return;
    }
    snprintf(t->paths[t->path_count], CLEANER_PATH_MAX, "%s", path);
    t->path_count++;
}

static void target_add_joined(cleaner_target *t, const char *base, const char *rel) {
    if (!base || !base[0] || !rel || !rel[0]) return;
    char full[CLEANER_PATH_MAX];
    size_t blen = strlen(base);
    const char *sep = (blen > 0 && (base[blen - 1] == '\\' || base[blen - 1] == '/')) ? "" : "\\";
    int n = snprintf(full, sizeof full, "%s%s%s", base, sep, rel);
    if (n > 0 && (size_t)n < sizeof full) {
        target_add_path(t, full);
    }
}

static void add_firefox_cache_paths(cleaner_target *t, const char *local_appdata) {
    if (!t || !local_appdata || !local_appdata[0]) return;
    char profiles_dir[CLEANER_PATH_MAX];
    snprintf(profiles_dir, sizeof profiles_dir, "%s\\Mozilla\\Firefox\\Profiles", local_appdata);
    char pattern[CLEANER_PATH_MAX];
    snprintf(pattern, sizeof pattern, "%s\\*", profiles_dir);

    wchar_t wpat[CLEANER_PATH_MAX];
    if (MultiByteToWideChar(CP_UTF8, 0, pattern, -1, wpat, CLEANER_PATH_MAX) <= 0) return;

    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(wpat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        char prof_name[256];
        wide_to_utf8(fd.cFileName, prof_name, sizeof prof_name);
        if (!prof_name[0]) continue;
        char cache_dir[CLEANER_PATH_MAX];
        int n = snprintf(cache_dir, sizeof cache_dir, "%s\\%s\\cache2", profiles_dir, prof_name);
        if (n > 0 && (size_t)n < sizeof cache_dir) {
            target_add_path(t, cache_dir);
        }
    } while (FindNextFileW(h, &fd) && t->path_count < CLEANER_MAX_PATHS);
    FindClose(h);
}

static cleaner_target *push_target(cleaner_target *out, size_t cap, size_t *count,
                                   const char *id, const char *name, const char *desc,
                                   cleaner_category cat, cleaner_risk risk,
                                   cleaner_target_kind kind, bool needs_admin,
                                   bool default_selected, bool respect_recent) {
    if (!out || !count || *count >= cap) return NULL;
    cleaner_target *t = &out[(*count)++];
    memset(t, 0, sizeof *t);
    snprintf(t->id, sizeof t->id, "%s", id);
    snprintf(t->name, sizeof t->name, "%s", name);
    snprintf(t->description, sizeof t->description, "%s", desc);
    t->category = cat;
    t->risk = risk;
    t->kind = kind;
    t->needs_admin = needs_admin;
    t->default_selected = default_selected;
    t->respect_recent_filter = respect_recent;
    return t;
}

size_t cleaner_build_default_targets(cleaner_target *out, size_t cap) {
    if (!out || cap == 0) return 0;

    char temp_dir[CLEANER_PATH_MAX] = { 0 };
    char local_appdata[CLEANER_PATH_MAX] = { 0 };
    char appdata[CLEANER_PATH_MAX] = { 0 };
    char program_data[CLEANER_PATH_MAX] = { 0 };
    char win_dir[CLEANER_PATH_MAX] = { 0 };

    wchar_t wtemp[CLEANER_PATH_MAX] = { 0 };
    if (GetTempPathW(CLEANER_PATH_MAX, wtemp) > 0) {
        wide_to_utf8(wtemp, temp_dir, sizeof temp_dir);
    } else {
        get_env_utf8(L"TEMP", temp_dir, sizeof temp_dir);
    }
    get_env_utf8(L"LOCALAPPDATA", local_appdata, sizeof local_appdata);
    get_env_utf8(L"APPDATA", appdata, sizeof appdata);
    get_env_utf8(L"ProgramData", program_data, sizeof program_data);

    wchar_t wwin[CLEANER_PATH_MAX] = { 0 };
    if (GetWindowsDirectoryW(wwin, CLEANER_PATH_MAX) > 0) {
        wide_to_utf8(wwin, win_dir, sizeof win_dir);
    } else {
        get_env_utf8(L"SystemRoot", win_dir, sizeof win_dir);
    }

    size_t count = 0;
    cleaner_target *t = NULL;

    /* --- System --- */
    t = push_target(out, cap, &count, "user_temp", "User Temporary Files",
                    "Temporary files created by installers and user apps (%TEMP%).",
                    CLEANER_CAT_SYSTEM, CLEANER_RISK_SAFE, CLEANER_KIND_DIRS,
                    false, true, true);
    if (t) target_add_path(t, temp_dir);

    t = push_target(out, cap, &count, "win_temp", "Windows Temporary Files",
                    "System-wide temporary files stored in Windows\\Temp.",
                    CLEANER_CAT_SYSTEM, CLEANER_RISK_SAFE, CLEANER_KIND_DIRS,
                    true, true, true);
    if (t) target_add_joined(t, win_dir, "Temp");

    t = push_target(out, cap, &count, "recycle_bin", "Recycle Bin",
                    "Permanently empty deleted files from all drives' Recycle Bins.",
                    CLEANER_CAT_SYSTEM, CLEANER_RISK_MODERATE, CLEANER_KIND_RECYCLE_BIN,
                    false, false, false);
    if (t) t->available = true;

    t = push_target(out, cap, &count, "wer_dumps", "Crash Dumps & Error Reports",
                    "Windows Error Reporting queues, archives, and application crash dumps.",
                    CLEANER_CAT_SYSTEM, CLEANER_RISK_SAFE, CLEANER_KIND_DIRS,
                    false, true, false);
    if (t) {
        target_add_joined(t, local_appdata, "CrashDumps");
        target_add_joined(t, program_data, "Microsoft\\Windows\\WER\\ReportQueue");
        target_add_joined(t, program_data, "Microsoft\\Windows\\WER\\ReportArchive");
        target_add_joined(t, win_dir, "Minidump");
    }

    t = push_target(out, cap, &count, "win_logs", "Windows Setup & CBS Logs",
                    "Diagnostic logs under Windows\\Logs (CBS, DISM) and Panther.",
                    CLEANER_CAT_SYSTEM, CLEANER_RISK_SAFE, CLEANER_KIND_DIRS,
                    true, false, true);
    if (t) {
        target_add_joined(t, win_dir, "Logs\\CBS");
        target_add_joined(t, win_dir, "Logs\\DISM");
        target_add_joined(t, win_dir, "Logs\\WindowsUpdate");
    }

    t = push_target(out, cap, &count, "dism_winsxs", "Component Store Cleanup (DISM)",
                    "Removes superseded Windows update components via DISM /StartComponentCleanup.",
                    CLEANER_CAT_SYSTEM, CLEANER_RISK_MODERATE, CLEANER_KIND_COMMAND,
                    true, false, false);
    if (t) {
        snprintf(t->command, sizeof t->command,
                 "dism.exe /Online /Cleanup-Image /StartComponentCleanup");
        t->available = true;
    }

    /* --- Windows & GPU Caches --- */
    t = push_target(out, cap, &count, "wu_cache", "Windows Update Download Cache",
                    "Cached Windows Update installer payloads in SoftwareDistribution\\Download.",
                    CLEANER_CAT_CACHE, CLEANER_RISK_SAFE, CLEANER_KIND_DIRS,
                    true, true, false);
    if (t) target_add_joined(t, win_dir, "SoftwareDistribution\\Download");

    t = push_target(out, cap, &count, "delivery_opt", "Delivery Optimization Cache",
                    "Cached Windows Update & Store peer-delivery chunks.",
                    CLEANER_CAT_CACHE, CLEANER_RISK_SAFE, CLEANER_KIND_DIRS,
                    true, true, false);
    if (t) {
        target_add_joined(t, win_dir,
                          "ServiceProfiles\\NetworkService\\AppData\\Local\\Microsoft\\Windows\\DeliveryOptimization\\Cache");
    }

    t = push_target(out, cap, &count, "dx_shader_cache", "DirectX Shader Cache",
                    "Compiled Direct3D shader cache (rebuilt automatically by games and apps).",
                    CLEANER_CAT_CACHE, CLEANER_RISK_SAFE, CLEANER_KIND_DIRS,
                    false, true, false);
    if (t) target_add_joined(t, local_appdata, "D3DSCache");

    t = push_target(out, cap, &count, "gpu_shader_cache", "GPU Vendor Shader Caches",
                    "NVIDIA, AMD, and Intel graphics driver shader caches.",
                    CLEANER_CAT_CACHE, CLEANER_RISK_SAFE, CLEANER_KIND_DIRS,
                    false, true, false);
    if (t) {
        target_add_joined(t, local_appdata, "NVIDIA\\DXCache");
        target_add_joined(t, local_appdata, "NVIDIA\\GLCache");
        target_add_joined(t, local_appdata, "AMD\\DxCache");
        target_add_joined(t, local_appdata, "AMD\\GLCache");
        target_add_joined(t, local_appdata, "Intel\\ShaderCache");
    }

    t = push_target(out, cap, &count, "thumb_cache", "Windows Thumbnail Cache",
                    "Explorer preview thumbnails (thumbcache_*.db); regenerated automatically.",
                    CLEANER_CAT_CACHE, CLEANER_RISK_SAFE, CLEANER_KIND_DIRS,
                    false, false, false);
    if (t) {
        target_add_joined(t, local_appdata, "Microsoft\\Windows\\Explorer");
        snprintf(t->file_pattern, sizeof t->file_pattern, "thumbcache_*.db");
    }

    t = push_target(out, cap, &count, "dns_cache", "DNS Resolver Cache",
                    "Flushes the local Windows DNS client cache (ipconfig /flushdns).",
                    CLEANER_CAT_CACHE, CLEANER_RISK_SAFE, CLEANER_KIND_COMMAND,
                    false, false, false);
    if (t) {
        snprintf(t->command, sizeof t->command, "ipconfig.exe /flushdns");
        t->available = true;
    }

    /* --- Browser Caches --- */
    t = push_target(out, cap, &count, "edge_cache", "Microsoft Edge Cache",
                    "Disk and JS code caches for Microsoft Edge (keeps logins & history).",
                    CLEANER_CAT_BROWSERS, CLEANER_RISK_SAFE, CLEANER_KIND_DIRS,
                    false, true, false);
    if (t) {
        target_add_joined(t, local_appdata, "Microsoft\\Edge\\User Data\\Default\\Cache\\Cache_Data");
        target_add_joined(t, local_appdata, "Microsoft\\Edge\\User Data\\Default\\Code Cache");
        target_add_joined(t, local_appdata, "Microsoft\\Edge\\User Data\\Default\\GPUCache");
    }

    t = push_target(out, cap, &count, "chrome_cache", "Google Chrome Cache",
                    "Disk and JS code caches for Google Chrome (keeps logins & history).",
                    CLEANER_CAT_BROWSERS, CLEANER_RISK_SAFE, CLEANER_KIND_DIRS,
                    false, true, false);
    if (t) {
        target_add_joined(t, local_appdata, "Google\\Chrome\\User Data\\Default\\Cache\\Cache_Data");
        target_add_joined(t, local_appdata, "Google\\Chrome\\User Data\\Default\\Code Cache");
        target_add_joined(t, local_appdata, "Google\\Chrome\\User Data\\Default\\GPUCache");
    }

    t = push_target(out, cap, &count, "firefox_cache", "Mozilla Firefox Cache",
                    "Web cache2 folders across Firefox profiles (keeps logins & bookmarks).",
                    CLEANER_CAT_BROWSERS, CLEANER_RISK_SAFE, CLEANER_KIND_DIRS,
                    false, true, false);
    if (t) add_firefox_cache_paths(t, local_appdata);

    t = push_target(out, cap, &count, "brave_cache", "Brave Browser Cache",
                    "Disk and JS code caches for Brave (keeps logins & history).",
                    CLEANER_CAT_BROWSERS, CLEANER_RISK_SAFE, CLEANER_KIND_DIRS,
                    false, true, false);
    if (t) {
        target_add_joined(t, local_appdata, "BraveSoftware\\Brave-Browser\\User Data\\Default\\Cache\\Cache_Data");
        target_add_joined(t, local_appdata, "BraveSoftware\\Brave-Browser\\User Data\\Default\\Code Cache");
    }

    /* --- App & Developer Caches --- */
    t = push_target(out, cap, &count, "winget_cache", "WinGet & Installer Caches",
                    "Downloaded WinGet installer files and package cache.",
                    CLEANER_CAT_APPS, CLEANER_RISK_SAFE, CLEANER_KIND_DIRS,
                    false, true, false);
    if (t) {
        target_add_joined(t, temp_dir, "WinGet");
        target_add_joined(t, local_appdata,
                          "Packages\\Microsoft.DesktopAppInstaller_8wekyb3d8bbwe\\LocalCache");
    }

    t = push_target(out, cap, &count, "discord_cache", "Discord & Electron Caches",
                    "Media and web caches for Discord and VS Code cached data.",
                    CLEANER_CAT_APPS, CLEANER_RISK_SAFE, CLEANER_KIND_DIRS,
                    false, false, false);
    if (t) {
        target_add_joined(t, appdata, "discord\\Cache\\Cache_Data");
        target_add_joined(t, appdata, "discord\\Code Cache");
        target_add_joined(t, appdata, "Code\\Cache\\Cache_Data");
        target_add_joined(t, appdata, "Code\\CachedData");
    }

    return count;
}
