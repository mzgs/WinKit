#define COBJMACROS
#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0600
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif

#include "app_icons.h"
#include "app_config.h"
#include "app_log.h"
#include "winget_parser.h"
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wincodec.h>
#include <winhttp.h>

enum {
    ICON_TEX_SIZE = 48,
    ICON_RGBA_BYTES = ICON_TEX_SIZE * ICON_TEX_SIZE * 4,
    ICON_CACHE_CAP = 512,
    ICON_MAX_UPLOADS_PER_FRAME = 8,
    ICON_HTTP_MAX_BYTES = 256 * 1024,
    ICON_DOMAIN_MAX = 128,
};

typedef enum {
    ICON_STATE_EMPTY = 0,
    ICON_STATE_PENDING,
    ICON_STATE_DECODED,
    ICON_STATE_READY,
    ICON_STATE_NONE,
} icon_slot_state;

typedef struct {
    char pkg_id[WINGET_ID_MAX];
    char name[WINGET_NAME_MAX];
    char domain[ICON_DOMAIN_MAX];
    icon_slot_state state;
    bool from_local;
    bool retry_local;
    uint8_t *rgba;
    cui_texture tex;
} icon_slot;

typedef enum {
    LOCAL_SRC_ARP = 0,
    LOCAL_SRC_MSI,
    LOCAL_SRC_MSIX,
    LOCAL_SRC_LNK,
} local_source_kind;

typedef struct {
    local_source_kind kind;
    char key[160];       /* ARP subkey or MSIX package full name */
    char norm_name[160]; /* Normalized lowercase display name */
    wchar_t path[MAX_PATH];
    wchar_t alt_dir[MAX_PATH];
    int icon_index;
} local_icon_entry;

struct app_icon_cache {
    CRITICAL_SECTION mu;
    bool screenshot_mode;
    bool shutdown;
    bool index_dirty;
    bool index_built;
    bool worker_busy;

    HANDLE ev_work;
    HANDLE th_worker;
    HINTERNET active_http_req;

    wchar_t cache_dir[MAX_PATH];
    bool has_cache_dir;

    local_icon_entry *local_entries;
    size_t local_count;
    size_t local_cap;

    icon_slot slots[ICON_CACHE_CAP];
    size_t slot_count;
};

static void lock_cache(app_icon_cache *c) { EnterCriticalSection(&c->mu); }
static void unlock_cache(app_icon_cache *c) { LeaveCriticalSection(&c->mu); }

static void close_active_http_req(app_icon_cache *c) {
    HINTERNET req = NULL;
    lock_cache(c);
    req = c->active_http_req;
    c->active_http_req = NULL;
    unlock_cache(c);
    if (req) WinHttpCloseHandle(req);
}

/* ---------------- Pure normalization & parsing helpers ---------------- */

static bool is_version_like_token(const char *tok, size_t len) {
    if (len == 0) return false;
    size_t i = 0;
    if ((tok[0] == 'v' || tok[0] == 'V') && len >= 2 && isdigit((unsigned char)tok[1])) {
        i = 1;
    }
    if (!isdigit((unsigned char)tok[i])) return false;
    bool has_dot = false;
    bool all_digits = true;
    for (; i < len; ++i) {
        char c = tok[i];
        if (c == '.') {
            has_dot = true;
            all_digits = false;
        } else if (!isdigit((unsigned char)c) && c != '-' && c != '+') {
            return false;
        }
    }
    return has_dot || (all_digits && len >= 4);
}

static bool is_arch_or_edition_tail(const char *tok, size_t len) {
    static const char *const k_tails[] = {
        "x64", "x86", "arm64", "64-bit", "32-bit", "64bit", "32bit",
        "win64", "win32", "full", "lite", "edition", "preview", "user",
    };
    for (size_t i = 0; i < sizeof k_tails / sizeof k_tails[0]; ++i) {
        if (strlen(k_tails[i]) == len && _strnicmp(tok, k_tails[i], len) == 0) return true;
    }
    return false;
}

void app_icons_normalize_name(const char *raw, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!raw || !raw[0]) return;

    char tmp[256];
    size_t n = 0;
    int paren_depth = 0;
    bool prev_space = true;

    for (const char *p = raw; *p && n + 1 < sizeof tmp; ++p) {
        unsigned char c = (unsigned char)*p;
        if (c == '(' || c == '[') {
            ++paren_depth;
            continue;
        }
        if (c == ')' || c == ']') {
            if (paren_depth > 0) --paren_depth;
            continue;
        }
        if (paren_depth > 0) continue;

        /* Skip UTF-8 trademark/registered symbols (®, ™, ©). */
        if (c == 0xC2 && ((unsigned char)p[1] == 0xAE || (unsigned char)p[1] == 0xA9)) {
            ++p;
            continue;
        }
        if (c == 0xE2 && (unsigned char)p[1] == 0x84 && (unsigned char)p[2] == 0xA2) {
            p += 2;
            continue;
        }

        if (isspace(c)) {
            if (!prev_space) {
                tmp[n++] = ' ';
                prev_space = true;
            }
        } else {
            tmp[n++] = (char)tolower(c);
            prev_space = false;
        }
    }
    while (n > 0 && tmp[n - 1] == ' ') --n;
    tmp[n] = '\0';

    /* Strip trailing version numbers, dash separators, and arch/edition tags while keeping >= 1 word. */
    for (;;) {
        if (n == 0) break;
        size_t end = n;
        while (end > 0 && tmp[end - 1] == ' ') --end;
        size_t start = end;
        while (start > 0 && tmp[start - 1] != ' ') --start;
        if (start == 0) break; /* Always preserve the first token (e.g. "7-zip"). */

        const char *tok = tmp + start;
        size_t tlen = end - start;
        if ((tlen == 1 && tok[0] == '-') ||
            is_version_like_token(tok, tlen) ||
            is_arch_or_edition_tail(tok, tlen)) {
            n = start;
            while (n > 0 && tmp[n - 1] == ' ') --n;
            tmp[n] = '\0';
            continue;
        }
        break;
    }

    snprintf(out, cap, "%s", tmp);
}

bool app_icons_parse_icon_location(const char *raw, char *path_out, size_t path_cap, int *index_out) {
    if (path_out && path_cap > 0) path_out[0] = '\0';
    if (index_out) *index_out = 0;
    if (!raw || !path_out || path_cap == 0) return false;

    while (*raw == ' ' || *raw == '\t') ++raw;
    if (!*raw) return false;

    const char *end = raw + strlen(raw);
    while (end > raw && (end[-1] == ' ' || end[-1] == '\t')) --end;

    int idx = 0;
    const char *comma = NULL;
    /* Only consider a trailing ",<integer>" outside quotes. */
    bool in_quotes = false;
    for (const char *p = raw; p < end; ++p) {
        if (*p == '"') in_quotes = !in_quotes;
        else if (*p == ',' && !in_quotes) comma = p;
    }
    if (comma) {
        const char *num = comma + 1;
        while (num < end && (*num == ' ' || *num == '\t')) ++num;
        const char *p = num;
        if (p < end && (*p == '-' || *p == '+')) ++p;
        bool valid_int = (p < end);
        while (p < end) {
            if (!isdigit((unsigned char)*p)) {
                valid_int = false;
                break;
            }
            ++p;
        }
        if (valid_int) {
            idx = atoi(num);
            end = comma;
            while (end > raw && (end[-1] == ' ' || end[-1] == '\t')) --end;
        }
    }

    if (end - raw >= 2 && raw[0] == '"' && end[-1] == '"') {
        ++raw;
        --end;
    }
    while (raw < end && (*raw == ' ' || *raw == '\t')) ++raw;
    while (end > raw && (end[-1] == ' ' || end[-1] == '\t')) --end;

    size_t len = (size_t)(end - raw);
    if (len == 0 || len >= path_cap) return false;
    memcpy(path_out, raw, len);
    path_out[len] = '\0';
    if (index_out) *index_out = idx;
    return true;
}

static bool extract_xml_attr(const char *xml, const char *attr_name, char *out, size_t cap) {
    char needle[64];
    snprintf(needle, sizeof needle, "%s=\"", attr_name);
    const char *p = strstr(xml, needle);
    if (!p) return false;
    p += strlen(needle);
    const char *end = strchr(p, '"');
    if (!end || end == p) return false;
    size_t len = (size_t)(end - p);
    if (len >= cap) return false;
    memcpy(out, p, len);
    out[len] = '\0';
    return true;
}

bool app_icons_extract_manifest_logo(const char *xml, char *rel_path_out, size_t cap) {
    if (!xml || !rel_path_out || cap == 0) return false;
    rel_path_out[0] = '\0';

    if (extract_xml_attr(xml, "Square44x44Logo", rel_path_out, cap)) return true;
    if (extract_xml_attr(xml, "Square150x150Logo", rel_path_out, cap)) return true;

    const char *open = strstr(xml, "<Logo>");
    if (!open) return false;
    open += 6;
    const char *close = strstr(open, "</Logo>");
    if (!close || close == open) return false;
    while (open < close && isspace((unsigned char)*open)) ++open;
    while (close > open && isspace((unsigned char)close[-1])) --close;
    size_t len = (size_t)(close - open);
    if (len == 0 || len >= cap) return false;
    memcpy(rel_path_out, open, len);
    rel_path_out[len] = '\0';
    return true;
}

/* ---------------- UTF-8 / wide helpers & local disk cache path ---------------- */

static bool wide_to_utf8(const wchar_t *w, char *out, size_t cap) {
    if (!w || !out || cap == 0) return false;
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL);
    if (n <= 0) {
        out[0] = '\0';
        return false;
    }
    return true;
}

static bool utf8_to_wide(const char *s, wchar_t *out, size_t cap) {
    if (!s || !out || cap == 0) return false;
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, out, (int)cap);
    if (n <= 0) {
        out[0] = L'\0';
        return false;
    }
    return true;
}

static void init_disk_cache_dir(app_icon_cache *c) {
    wchar_t local_app[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", local_app, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return;

    wchar_t app_dir[MAX_PATH];
    wchar_t app_name_w[64];
    if (!utf8_to_wide(APP_NAME, app_name_w, sizeof app_name_w / sizeof app_name_w[0])) return;

    int w1 = _snwprintf(app_dir, MAX_PATH, L"%ls\\%ls", local_app, app_name_w);
    if (w1 <= 0 || w1 >= MAX_PATH) return;
    CreateDirectoryW(app_dir, NULL);

    int w2 = _snwprintf(c->cache_dir, MAX_PATH, L"%ls\\icons", app_dir);
    if (w2 <= 0 || w2 >= MAX_PATH) return;
    CreateDirectoryW(c->cache_dir, NULL);
    c->has_cache_dir = true;
}

static bool build_domain_cache_path(const app_icon_cache *c, const char *domain,
                                    wchar_t *out, size_t cap) {
    if (!c->has_cache_dir || !domain || !domain[0]) return false;
    wchar_t safe[128];
    size_t j = 0;
    for (const char *p = domain; *p && j + 1 < sizeof safe / sizeof safe[0]; ++p) {
        unsigned char ch = (unsigned char)*p;
        if (isalnum(ch) || ch == '.' || ch == '-') {
            safe[j++] = (wchar_t)tolower(ch);
        } else {
            safe[j++] = L'_';
        }
    }
    safe[j] = L'\0';
    if (j == 0) return false;
    int n = _snwprintf(out, cap, L"%ls\\%ls.img", c->cache_dir, safe);
    return n > 0 && (size_t)n < cap;
}

/* ---------------- Local Windows Icon Index Builder ---------------- */

static bool local_index_push(app_icon_cache *c, const local_icon_entry *e) {
    if (c->local_count >= c->local_cap) {
        size_t next = c->local_cap ? c->local_cap * 2 : 128;
        local_icon_entry *grown = realloc(c->local_entries, next * sizeof *grown);
        if (!grown) return false;
        c->local_entries = grown;
        c->local_cap = next;
    }
    c->local_entries[c->local_count++] = *e;
    return true;
}

static bool reg_read_wstr(HKEY key, const wchar_t *value_name, wchar_t *out, size_t cap) {
    DWORD type = 0;
    DWORD bytes = (DWORD)(cap * sizeof(wchar_t));
    if (RegQueryValueExW(key, value_name, NULL, &type, (LPBYTE)out, &bytes) != ERROR_SUCCESS)
        return false;
    if (type != REG_SZ && type != REG_EXPAND_SZ) return false;
    out[cap - 1] = L'\0';
    if (type == REG_EXPAND_SZ && wcschr(out, L'%')) {
        wchar_t expanded[MAX_PATH];
        DWORD en = ExpandEnvironmentStringsW(out, expanded, MAX_PATH);
        if (en > 0 && en < MAX_PATH) {
            wcsncpy(out, expanded, cap - 1);
            out[cap - 1] = L'\0';
        }
    }
    return out[0] != L'\0';
}

static bool is_uninstaller_or_generic_path(const wchar_t *path) {
    if (!path || !path[0]) return true;
    const wchar_t *base = wcsrchr(path, L'\\');
    base = base ? base + 1 : path;
    if (_wcsnicmp(base, L"msiexec", 7) == 0) return true;
    if (_wcsnicmp(base, L"unins", 5) == 0) return true;
    if (_wcsnicmp(base, L"uninstall", 9) == 0) return true;
    return false;
}

static void scan_uninstall_hive(app_icon_cache *c, HKEY root, const wchar_t *subpath) {
    HKEY hroot = NULL;
    if (RegOpenKeyExW(root, subpath, 0, KEY_READ, &hroot) != ERROR_SUCCESS) return;

    wchar_t subname[256];
    for (DWORD i = 0; ; ++i) {
        DWORD sublen = sizeof subname / sizeof subname[0];
        if (RegEnumKeyExW(hroot, i, subname, &sublen, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
            break;

        HKEY hsub = NULL;
        if (RegOpenKeyExW(hroot, subname, 0, KEY_READ, &hsub) != ERROR_SUCCESS) continue;

        wchar_t disp_w[256] = { 0 };
        if (reg_read_wstr(hsub, L"DisplayName", disp_w, sizeof disp_w / sizeof disp_w[0])) {
            wchar_t icon_w[MAX_PATH] = { 0 };
            wchar_t loc_w[MAX_PATH] = { 0 };
            bool has_icon = reg_read_wstr(hsub, L"DisplayIcon", icon_w, MAX_PATH);
            bool has_loc = reg_read_wstr(hsub, L"InstallLocation", loc_w, MAX_PATH);

            if (has_icon || has_loc) {
                local_icon_entry entry;
                memset(&entry, 0, sizeof entry);
                entry.kind = LOCAL_SRC_ARP;
                wide_to_utf8(subname, entry.key, sizeof entry.key);

                char disp_utf8[256];
                wide_to_utf8(disp_w, disp_utf8, sizeof disp_utf8);
                app_icons_normalize_name(disp_utf8, entry.norm_name, sizeof entry.norm_name);

                if (has_icon) {
                    char icon_utf8[MAX_PATH * 2];
                    char parsed_path[MAX_PATH * 2];
                    int icon_idx = 0;
                    if (wide_to_utf8(icon_w, icon_utf8, sizeof icon_utf8) &&
                        app_icons_parse_icon_location(icon_utf8, parsed_path, sizeof parsed_path, &icon_idx)) {
                        utf8_to_wide(parsed_path, entry.path, MAX_PATH);
                        entry.icon_index = icon_idx;
                    }
                }
                if (has_loc) {
                    wcsncpy(entry.alt_dir, loc_w, MAX_PATH - 1);
                }
                if (entry.path[0] || entry.alt_dir[0]) {
                    local_index_push(c, &entry);
                }
            }
        }
        RegCloseKey(hsub);
    }
    RegCloseKey(hroot);
}

static void scan_msi_products_hive(app_icon_cache *c, HKEY root, const wchar_t *subpath) {
    HKEY hroot = NULL;
    if (RegOpenKeyExW(root, subpath, 0, KEY_READ, &hroot) != ERROR_SUCCESS) return;

    wchar_t subname[128];
    for (DWORD i = 0; ; ++i) {
        DWORD sublen = sizeof subname / sizeof subname[0];
        if (RegEnumKeyExW(hroot, i, subname, &sublen, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
            break;

        HKEY hsub = NULL;
        if (RegOpenKeyExW(hroot, subname, 0, KEY_READ, &hsub) != ERROR_SUCCESS) continue;

        wchar_t name_w[256] = { 0 };
        wchar_t icon_w[MAX_PATH] = { 0 };
        if (reg_read_wstr(hsub, L"ProductName", name_w, sizeof name_w / sizeof name_w[0]) &&
            reg_read_wstr(hsub, L"ProductIcon", icon_w, MAX_PATH)) {
            local_icon_entry entry;
            memset(&entry, 0, sizeof entry);
            entry.kind = LOCAL_SRC_MSI;

            char name_utf8[256];
            wide_to_utf8(name_w, name_utf8, sizeof name_utf8);
            app_icons_normalize_name(name_utf8, entry.norm_name, sizeof entry.norm_name);

            char icon_utf8[MAX_PATH * 2];
            char parsed_path[MAX_PATH * 2];
            int icon_idx = 0;
            if (wide_to_utf8(icon_w, icon_utf8, sizeof icon_utf8) &&
                app_icons_parse_icon_location(icon_utf8, parsed_path, sizeof parsed_path, &icon_idx)) {
                utf8_to_wide(parsed_path, entry.path, MAX_PATH);
                entry.icon_index = icon_idx;
                local_index_push(c, &entry);
            }
        }
        RegCloseKey(hsub);
    }
    RegCloseKey(hroot);
}

static void scan_msix_packages(app_icon_cache *c) {
    HKEY hroot = NULL;
    if (RegOpenKeyExW(
            HKEY_CURRENT_USER,
            L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\AppModel\\Repository\\Packages",
            0, KEY_READ, &hroot) != ERROR_SUCCESS) {
        return;
    }

    wchar_t subname[256];
    for (DWORD i = 0; ; ++i) {
        DWORD sublen = sizeof subname / sizeof subname[0];
        if (RegEnumKeyExW(hroot, i, subname, &sublen, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
            break;

        HKEY hsub = NULL;
        if (RegOpenKeyExW(hroot, subname, 0, KEY_READ, &hsub) != ERROR_SUCCESS) continue;

        wchar_t root_w[MAX_PATH] = { 0 };
        if (reg_read_wstr(hsub, L"PackageRootFolder", root_w, MAX_PATH)) {
            local_icon_entry entry;
            memset(&entry, 0, sizeof entry);
            entry.kind = LOCAL_SRC_MSIX;
            wide_to_utf8(subname, entry.key, sizeof entry.key);
            wcsncpy(entry.path, root_w, MAX_PATH - 1);

            wchar_t disp_w[256] = { 0 };
            if (reg_read_wstr(hsub, L"DisplayName", disp_w, sizeof disp_w / sizeof disp_w[0]) &&
                disp_w[0] != L'@') {
                char disp_utf8[256];
                wide_to_utf8(disp_w, disp_utf8, sizeof disp_utf8);
                app_icons_normalize_name(disp_utf8, entry.norm_name, sizeof entry.norm_name);
            }
            local_index_push(c, &entry);
        }
        RegCloseKey(hsub);
    }
    RegCloseKey(hroot);
}

static bool is_ignored_shortcut_name(const char *norm) {
    if (!norm || !norm[0]) return true;
    static const char *const k_skip[] = {
        "uninstall", "help", "readme", "manual", "website", "documentation", "release notes"
    };
    for (size_t i = 0; i < sizeof k_skip / sizeof k_skip[0]; ++i) {
        if (strstr(norm, k_skip[i]) != NULL) return true;
    }
    return false;
}

static void scan_start_menu_dir(app_icon_cache *c, const wchar_t *dir, int depth) {
    if (depth > 4) return;
    wchar_t pattern[MAX_PATH];
    int n = _snwprintf(pattern, MAX_PATH, L"%ls\\*", dir);
    if (n <= 0 || n >= MAX_PATH) return;

    WIN32_FIND_DATAW fd;
    HANDLE hf = FindFirstFileW(pattern, &fd);
    if (hf == INVALID_HANDLE_VALUE) return;

    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        wchar_t full[MAX_PATH];
        int fn = _snwprintf(full, MAX_PATH, L"%ls\\%ls", dir, fd.cFileName);
        if (fn <= 0 || fn >= MAX_PATH) continue;

        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            scan_start_menu_dir(c, full, depth + 1);
        } else {
            size_t flen = wcslen(fd.cFileName);
            if (flen > 4 && _wcsicmp(fd.cFileName + flen - 4, L".lnk") == 0) {
                wchar_t base_w[256];
                size_t blen = flen - 4;
                if (blen >= sizeof base_w / sizeof base_w[0]) blen = sizeof base_w / sizeof base_w[0] - 1;
                memcpy(base_w, fd.cFileName, blen * sizeof(wchar_t));
                base_w[blen] = L'\0';

                char base_utf8[256];
                char norm[160];
                wide_to_utf8(base_w, base_utf8, sizeof base_utf8);
                app_icons_normalize_name(base_utf8, norm, sizeof norm);
                if (!is_ignored_shortcut_name(norm)) {
                    local_icon_entry entry;
                    memset(&entry, 0, sizeof entry);
                    entry.kind = LOCAL_SRC_LNK;
                    snprintf(entry.norm_name, sizeof entry.norm_name, "%s", norm);
                    wcsncpy(entry.path, full, MAX_PATH - 1);
                    local_index_push(c, &entry);
                }
            }
        }
    } while (FindNextFileW(hf, &fd));

    FindClose(hf);
}

static void rebuild_local_index(app_icon_cache *c) {
    c->local_count = 0;

    scan_uninstall_hive(c, HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall");
    scan_uninstall_hive(c, HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall");
    scan_uninstall_hive(c, HKEY_CURRENT_USER, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall");

    scan_msi_products_hive(c, HKEY_LOCAL_MACHINE, L"SOFTWARE\\Classes\\Installer\\Products");
    scan_msi_products_hive(c, HKEY_CURRENT_USER, L"SOFTWARE\\Microsoft\\Installer\\Products");

    scan_msix_packages(c);

    wchar_t dir[MAX_PATH];
    wchar_t sm[MAX_PATH];
    if (GetEnvironmentVariableW(L"ProgramData", dir, MAX_PATH) > 0) {
        if (_snwprintf(sm, MAX_PATH, L"%ls\\Microsoft\\Windows\\Start Menu\\Programs", dir) > 0) {
            scan_start_menu_dir(c, sm, 0);
        }
    }
    if (GetEnvironmentVariableW(L"APPDATA", dir, MAX_PATH) > 0) {
        if (_snwprintf(sm, MAX_PATH, L"%ls\\Microsoft\\Windows\\Start Menu\\Programs", dir) > 0) {
            scan_start_menu_dir(c, sm, 0);
        }
    }
}

/* ---------------- WIC Decoding & Scaling to 48x48 Straight RGBA8 ---------------- */

static bool wic_source_to_rgba48(IWICImagingFactory *factory, IWICBitmapSource *source,
                                 uint8_t out_rgba[ICON_RGBA_BYTES]) {
    if (!factory || !source || !out_rgba) return false;
    UINT sw = 0, sh = 0;
    if (FAILED(IWICBitmapSource_GetSize(source, &sw, &sh)) || sw == 0 || sh == 0) return false;

    /* Preserve aspect ratio inside 48x48 with transparent padding if non-square. */
    UINT dw = ICON_TEX_SIZE;
    UINT dh = ICON_TEX_SIZE;
    if (sw > sh) {
        dh = (UINT)((sh * ICON_TEX_SIZE + sw / 2) / sw);
        if (dh == 0) dh = 1;
    } else if (sh > sw) {
        dw = (UINT)((sw * ICON_TEX_SIZE + sh / 2) / sh);
        if (dw == 0) dw = 1;
    }

    IWICFormatConverter *conv = NULL;
    IWICBitmapScaler *scaler = NULL;
    bool ok = false;

    if (SUCCEEDED(IWICImagingFactory_CreateFormatConverter(factory, &conv))) {
        if (SUCCEEDED(IWICFormatConverter_Initialize(
                conv, source, &GUID_WICPixelFormat32bppRGBA,
                WICBitmapDitherTypeNone, NULL, 0.0, WICBitmapPaletteTypeCustom))) {
            IWICBitmapSource *final_src = (IWICBitmapSource *)conv;
            if (sw != dw || sh != dh) {
                if (SUCCEEDED(IWICImagingFactory_CreateBitmapScaler(factory, &scaler)) &&
                    SUCCEEDED(IWICBitmapScaler_Initialize(
                        scaler, (IWICBitmapSource *)conv, dw, dh, WICBitmapInterpolationModeFant))) {
                    final_src = (IWICBitmapSource *)scaler;
                }
            }

            memset(out_rgba, 0, ICON_RGBA_BYTES);
            UINT ox = (ICON_TEX_SIZE - dw) / 2;
            UINT oy = (ICON_TEX_SIZE - dh) / 2;
            uint8_t *tmp = malloc((size_t)dw * dh * 4);
            if (tmp) {
                if (SUCCEEDED(IWICBitmapSource_CopyPixels(
                        final_src, NULL, dw * 4, dw * dh * 4, tmp))) {
                    bool any_alpha = false;
                    for (UINT y = 0; y < dh; ++y) {
                        const uint8_t *src_row = tmp + (size_t)y * dw * 4;
                        uint8_t *dst_row = out_rgba + ((size_t)(oy + y) * ICON_TEX_SIZE + ox) * 4;
                        memcpy(dst_row, src_row, (size_t)dw * 4);
                        for (UINT x = 0; x < dw; ++x) {
                            if (src_row[x * 4 + 3] > 0) any_alpha = true;
                        }
                    }
                    ok = any_alpha;
                }
                free(tmp);
            }
        }
    }

    if (scaler) IWICBitmapScaler_Release(scaler);
    if (conv) IWICFormatConverter_Release(conv);
    return ok;
}

static bool wic_decoder_best_frame_to_rgba48(IWICImagingFactory *factory,
                                             IWICBitmapDecoder *decoder,
                                             uint8_t out_rgba[ICON_RGBA_BYTES]) {
    UINT count = 0;
    if (FAILED(IWICBitmapDecoder_GetFrameCount(decoder, &count)) || count == 0) return false;

    UINT best_idx = 0;
    int best_score = -1000000;
    for (UINT i = 0; i < count; ++i) {
        IWICBitmapFrameDecode *frame = NULL;
        if (SUCCEEDED(IWICBitmapDecoder_GetFrame(decoder, i, &frame))) {
            UINT w = 0, h = 0;
            if (SUCCEEDED(IWICBitmapFrameDecode_GetSize(frame, &w, &h)) && w > 0 && h > 0) {
                /* Prefer frames >= 48px closest to 48..96px; otherwise largest available. */
                int dim = (int)(w < h ? w : h);
                int score = (dim >= ICON_TEX_SIZE)
                    ? (10000 - abs(dim - 64))
                    : (dim * 10);
                if (score > best_score) {
                    best_score = score;
                    best_idx = i;
                }
            }
            IWICBitmapFrameDecode_Release(frame);
        }
    }

    IWICBitmapFrameDecode *best = NULL;
    bool ok = false;
    if (SUCCEEDED(IWICBitmapDecoder_GetFrame(decoder, best_idx, &best))) {
        ok = wic_source_to_rgba48(factory, (IWICBitmapSource *)best, out_rgba);
        IWICBitmapFrameDecode_Release(best);
    }
    return ok;
}

static bool decode_image_file_rgba48(IWICImagingFactory *factory, const wchar_t *wpath,
                                     uint8_t out_rgba[ICON_RGBA_BYTES]) {
    if (!factory || !wpath || !wpath[0]) return false;
    IWICBitmapDecoder *decoder = NULL;
    bool ok = false;
    if (SUCCEEDED(IWICImagingFactory_CreateDecoderFromFilename(
            factory, wpath, NULL, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder))) {
        ok = wic_decoder_best_frame_to_rgba48(factory, decoder, out_rgba);
        IWICBitmapDecoder_Release(decoder);
    }
    return ok;
}

static bool decode_image_memory_rgba48(IWICImagingFactory *factory,
                                       const uint8_t *bytes, size_t len,
                                       uint8_t out_rgba[ICON_RGBA_BYTES]) {
    if (!factory || !bytes || len == 0 || len > ICON_HTTP_MAX_BYTES) return false;
    IWICStream *stream = NULL;
    IWICBitmapDecoder *decoder = NULL;
    bool ok = false;
    if (SUCCEEDED(IWICImagingFactory_CreateStream(factory, &stream))) {
        if (SUCCEEDED(IWICStream_InitializeFromMemory(stream, (BYTE *)bytes, (DWORD)len))) {
            if (SUCCEEDED(IWICImagingFactory_CreateDecoderFromStream(
                    factory, (IStream *)stream, NULL, WICDecodeMetadataCacheOnDemand, &decoder))) {
                ok = wic_decoder_best_frame_to_rgba48(factory, decoder, out_rgba);
                IWICBitmapDecoder_Release(decoder);
            }
        }
        IWICStream_Release(stream);
    }
    return ok;
}

static bool extract_hicon_rgba48(IWICImagingFactory *factory, const wchar_t *wpath,
                                 int icon_index, uint8_t out_rgba[ICON_RGBA_BYTES]) {
    if (!factory || !wpath || !wpath[0]) return false;

    /* For standalone image/icon files (.ico, .png, .jpg), WIC decodes multi-res frames directly. */
    size_t len = wcslen(wpath);
    if (len > 4) {
        const wchar_t *ext = wpath + len - 4;
        if (_wcsicmp(ext, L".ico") == 0 || _wcsicmp(ext, L".png") == 0 ||
            _wcsicmp(ext, L".jpg") == 0 || _wcsicmp(ext, L".bmp") == 0) {
            if (decode_image_file_rgba48(factory, wpath, out_rgba)) return true;
        }
    }

    HICON hicon = NULL;
    UINT icon_id = 0;
    UINT got = PrivateExtractIconsW(wpath, icon_index, ICON_TEX_SIZE, ICON_TEX_SIZE,
                                    &hicon, &icon_id, 1, LR_DEFAULTCOLOR);
    if ((got == 0 || !hicon) && icon_index != 0) {
        got = PrivateExtractIconsW(wpath, 0, ICON_TEX_SIZE, ICON_TEX_SIZE,
                                   &hicon, &icon_id, 1, LR_DEFAULTCOLOR);
    }
    if (got == 0 || !hicon) {
        ExtractIconExW(wpath, icon_index, &hicon, NULL, 1);
    }
    if (!hicon) return false;

    IWICBitmap *bmp = NULL;
    bool ok = false;
    if (SUCCEEDED(IWICImagingFactory_CreateBitmapFromHICON(factory, hicon, &bmp))) {
        ok = wic_source_to_rgba48(factory, (IWICBitmapSource *)bmp, out_rgba);
        IWICBitmap_Release(bmp);
    }
    DestroyIcon(hicon);
    return ok;
}

static bool extract_from_install_dir(IWICImagingFactory *factory, const wchar_t *dir,
                                     const char *norm_name, uint8_t out_rgba[ICON_RGBA_BYTES]) {
    if (!dir || !dir[0]) return false;
    wchar_t clean_dir[MAX_PATH];
    wcsncpy(clean_dir, dir, MAX_PATH - 1);
    clean_dir[MAX_PATH - 1] = L'\0';
    size_t dlen = wcslen(clean_dir);
    while (dlen > 0 && (clean_dir[dlen - 1] == L'\\' || clean_dir[dlen - 1] == L'/')) {
        clean_dir[--dlen] = L'\0';
    }
    if (dlen == 0) return false;

    wchar_t pattern[MAX_PATH];
    if (_snwprintf(pattern, MAX_PATH, L"%ls\\*.exe", clean_dir) <= 0) return false;

    WIN32_FIND_DATAW fd;
    HANDLE hf = FindFirstFileW(pattern, &fd);
    if (hf == INVALID_HANDLE_VALUE) return false;

    wchar_t best_exe[MAX_PATH] = { 0 };
    int best_score = -1;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (is_uninstaller_or_generic_path(fd.cFileName)) continue;

        char exe_utf8[256];
        char exe_norm[160];
        wide_to_utf8(fd.cFileName, exe_utf8, sizeof exe_utf8);
        char *dot = strrchr(exe_utf8, '.');
        if (dot) *dot = '\0';
        app_icons_normalize_name(exe_utf8, exe_norm, sizeof exe_norm);

        int score = 1;
        if (norm_name && norm_name[0]) {
            if (strcmp(exe_norm, norm_name) == 0) score = 100;
            else if (strstr(norm_name, exe_norm) != NULL || strstr(exe_norm, norm_name) != NULL) score = 50;
        }
        if (score > best_score) {
            best_score = score;
            _snwprintf(best_exe, MAX_PATH, L"%ls\\%ls", clean_dir, fd.cFileName);
        }
    } while (FindNextFileW(hf, &fd));
    FindClose(hf);

    return best_exe[0] ? extract_hicon_rgba48(factory, best_exe, 0, out_rgba) : false;
}

static bool resolve_msix_logo_rgba48(IWICImagingFactory *factory, const wchar_t *pkg_root,
                                     uint8_t out_rgba[ICON_RGBA_BYTES]) {
    if (!pkg_root || !pkg_root[0]) return false;
    wchar_t manifest_path[MAX_PATH];
    if (_snwprintf(manifest_path, MAX_PATH, L"%ls\\AppxManifest.xml", pkg_root) <= 0) return false;

    FILE *f = _wfopen(manifest_path, L"rb");
    if (!f) return false;
    char *xml = malloc(65536);
    if (!xml) {
        fclose(f);
        return false;
    }
    size_t nread = fread(xml, 1, 65535, f);
    fclose(f);
    xml[nread] = '\0';

    char rel_utf8[256];
    bool has_logo = app_icons_extract_manifest_logo(xml, rel_utf8, sizeof rel_utf8);
    free(xml);
    if (!has_logo) return false;

    for (char *p = rel_utf8; *p; ++p) {
        if (*p == '/') *p = '\\';
    }
    wchar_t rel_w[256];
    if (!utf8_to_wide(rel_utf8, rel_w, sizeof rel_w / sizeof rel_w[0])) return false;

    /* Try exact path first if it exists, otherwise search qualified assets (<stem>*.png). */
    wchar_t full[MAX_PATH];
    if (_snwprintf(full, MAX_PATH, L"%ls\\%ls", pkg_root, rel_w) <= 0) return false;

    /* Search directory for best scale/unplated variant (avoids contrast-black/white monochrome tiles). */
    wchar_t dir_w[MAX_PATH];
    wchar_t stem_w[128];
    const wchar_t *slash = wcsrchr(full, L'\\');
    if (slash) {
        size_t dlen = (size_t)(slash - full);
        if (dlen >= MAX_PATH) dlen = MAX_PATH - 1;
        memcpy(dir_w, full, dlen * sizeof(wchar_t));
        dir_w[dlen] = L'\0';

        const wchar_t *fname = slash + 1;
        const wchar_t *dot = wcsrchr(fname, L'.');
        size_t slen = dot ? (size_t)(dot - fname) : wcslen(fname);
        if (slen >= 128) slen = 127;
        memcpy(stem_w, fname, slen * sizeof(wchar_t));
        stem_w[slen] = L'\0';

        wchar_t pattern[MAX_PATH];
        if (_snwprintf(pattern, MAX_PATH, L"%ls\\%ls*.png", dir_w, stem_w) > 0) {
            WIN32_FIND_DATAW fd;
            HANDLE hf = FindFirstFileW(pattern, &fd);
            if (hf != INVALID_HANDLE_VALUE) {
                wchar_t best_file[MAX_PATH] = { 0 };
                int best_score = -1000;
                do {
                    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                    wchar_t lower[MAX_PATH];
                    wcsncpy(lower, fd.cFileName, MAX_PATH - 1);
                    lower[MAX_PATH - 1] = L'\0';
                    _wcslwr(lower);

                    if (wcsstr(lower, L"contrast-black") || wcsstr(lower, L"contrast-white"))
                        continue;

                    int score = 10;
                    if (wcsstr(lower, L"altform-unplated")) score += 80;
                    else if (wcsstr(lower, L"altform-lightunplated")) score += 30;
                    if (wcsstr(lower, L"targetsize-48")) score += 60;
                    else if (wcsstr(lower, L"targetsize-64") || wcsstr(lower, L"targetsize-96")) score += 50;
                    else if (wcsstr(lower, L"targetsize-32") || wcsstr(lower, L"targetsize-256")) score += 40;
                    else if (wcsstr(lower, L"scale-200")) score += 45;
                    else if (wcsstr(lower, L"scale-150")) score += 40;
                    else if (wcsstr(lower, L"scale-125")) score += 30;
                    else if (wcsstr(lower, L"scale-100")) score += 20;

                    if (score > best_score) {
                        best_score = score;
                        _snwprintf(best_file, MAX_PATH, L"%ls\\%ls", dir_w, fd.cFileName);
                    }
                } while (FindNextFileW(hf, &fd));
                FindClose(hf);

                if (best_file[0] && decode_image_file_rgba48(factory, best_file, out_rgba)) {
                    return true;
                }
            }
        }
    }

    return decode_image_file_rgba48(factory, full, out_rgba);
}

static bool resolve_lnk_icon_rgba48(IWICImagingFactory *factory, const wchar_t *lnk_path,
                                    uint8_t out_rgba[ICON_RGBA_BYTES]) {
    IShellLinkW *link = NULL;
    IPersistFile *pf = NULL;
    bool ok = false;

    if (SUCCEEDED(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER,
                                   &IID_IShellLinkW, (void **)&link))) {
        if (SUCCEEDED(IShellLinkW_QueryInterface(link, &IID_IPersistFile, (void **)&pf))) {
            if (SUCCEEDED(IPersistFile_Load(pf, lnk_path, STGM_READ))) {
                wchar_t icon_loc[MAX_PATH] = { 0 };
                int icon_idx = 0;
                if (SUCCEEDED(IShellLinkW_GetIconLocation(link, icon_loc, MAX_PATH, &icon_idx)) &&
                    icon_loc[0]) {
                    wchar_t expanded[MAX_PATH];
                    DWORD en = ExpandEnvironmentStringsW(icon_loc, expanded, MAX_PATH);
                    const wchar_t *p = (en > 0 && en < MAX_PATH) ? expanded : icon_loc;
                    ok = extract_hicon_rgba48(factory, p, icon_idx, out_rgba);
                }
                if (!ok) {
                    wchar_t target[MAX_PATH] = { 0 };
                    if (SUCCEEDED(IShellLinkW_GetPath(link, target, MAX_PATH, NULL, SLGP_RAWPATH)) &&
                        target[0]) {
                        wchar_t expanded[MAX_PATH];
                        DWORD en = ExpandEnvironmentStringsW(target, expanded, MAX_PATH);
                        const wchar_t *p = (en > 0 && en < MAX_PATH) ? expanded : target;
                        if (!is_uninstaller_or_generic_path(p)) {
                            ok = extract_hicon_rgba48(factory, p, 0, out_rgba);
                        }
                    }
                }
            }
            IPersistFile_Release(pf);
        }
        IShellLinkW_Release(link);
    }
    return ok;
}

/* ---------------- Local Index Matching ---------------- */

static const char *strip_vendor_prefix(const char *norm) {
    static const char *const k_prefixes[] = { "microsoft ", "mozilla ", "google " };
    for (size_t i = 0; i < sizeof k_prefixes / sizeof k_prefixes[0]; ++i) {
        size_t len = strlen(k_prefixes[i]);
        if (strncmp(norm, k_prefixes[i], len) == 0 && norm[len]) return norm + len;
    }
    return norm;
}

static bool normalized_names_match(const char *a, const char *b) {
    if (!a[0] || !b[0]) return false;
    if (strcmp(a, b) == 0) return true;
    const char *sa = strip_vendor_prefix(a);
    const char *sb = strip_vendor_prefix(b);
    if (strcmp(sa, sb) == 0) return true;
    return false;
}

static bool normalized_prefix_word_match(const char *query, const char *candidate) {
    const char *sq = strip_vendor_prefix(query);
    const char *sc = strip_vendor_prefix(candidate);
    size_t qlen = strlen(sq);
    size_t clen = strlen(sc);
    if (qlen < 4 || clen <= qlen) return false;
    return strncmp(sc, sq, qlen) == 0 && sc[qlen] == ' ';
}

static bool extract_from_local_entry(IWICImagingFactory *factory, const local_icon_entry *e,
                                     const char *norm_name, uint8_t out_rgba[ICON_RGBA_BYTES]) {
    switch (e->kind) {
    case LOCAL_SRC_ARP:
        if (e->path[0] && !is_uninstaller_or_generic_path(e->path) &&
            extract_hicon_rgba48(factory, e->path, e->icon_index, out_rgba)) {
            return true;
        }
        if (e->alt_dir[0] && extract_from_install_dir(factory, e->alt_dir, norm_name, out_rgba)) {
            return true;
        }
        if (e->path[0] && extract_hicon_rgba48(factory, e->path, e->icon_index, out_rgba)) {
            return true;
        }
        return false;
    case LOCAL_SRC_MSI:
        return e->path[0] && extract_hicon_rgba48(factory, e->path, e->icon_index, out_rgba);
    case LOCAL_SRC_MSIX:
        return resolve_msix_logo_rgba48(factory, e->path, out_rgba);
    case LOCAL_SRC_LNK:
        return resolve_lnk_icon_rgba48(factory, e->path, out_rgba);
    default:
        return false;
    }
}

static bool resolve_local_icon(app_icon_cache *c, IWICImagingFactory *factory,
                               const char *pkg_id, const char *name,
                               uint8_t out_rgba[ICON_RGBA_BYTES]) {
    char norm[160];
    app_icons_normalize_name(name, norm, sizeof norm);

    /* 1. Exact MSIX\<PackageFullName> match */
    if (_strnicmp(pkg_id, "MSIX\\", 5) == 0) {
        const char *full = pkg_id + 5;
        for (size_t i = 0; i < c->local_count; ++i) {
            const local_icon_entry *e = &c->local_entries[i];
            if (e->kind == LOCAL_SRC_MSIX && winget_str_eq_ci(e->key, full)) {
                if (extract_from_local_entry(factory, e, norm, out_rgba)) return true;
            }
        }
    }

    /* 2. Exact ARP\...\<SubKey> match */
    if (_strnicmp(pkg_id, "ARP\\", 4) == 0) {
        const char *last_slash = strrchr(pkg_id, '\\');
        if (last_slash && last_slash[1]) {
            const char *subkey = last_slash + 1;
            for (size_t i = 0; i < c->local_count; ++i) {
                const local_icon_entry *e = &c->local_entries[i];
                if (e->kind == LOCAL_SRC_ARP && winget_str_eq_ci(e->key, subkey)) {
                    if (extract_from_local_entry(factory, e, norm, out_rgba)) return true;
                }
            }
        }
    }

    /* 3. MSIX Package Name prefix match (e.g. "Microsoft.WindowsTerminal" -> "Microsoft.WindowsTerminal_1.25...") */
    if (pkg_id[0] && _strnicmp(pkg_id, "ARP\\", 4) != 0 && _strnicmp(pkg_id, "MSIX\\", 5) != 0) {
        size_t id_len = strlen(pkg_id);
        for (size_t i = 0; i < c->local_count; ++i) {
            const local_icon_entry *e = &c->local_entries[i];
            if (e->kind == LOCAL_SRC_MSIX && _strnicmp(e->key, pkg_id, id_len) == 0 &&
                e->key[id_len] == '_') {
                if (extract_from_local_entry(factory, e, norm, out_rgba)) return true;
            }
        }
        /* Secondary MSIX prefix match for apps like "Microsoft.Outlook" -> "Microsoft.OutlookForWindows_..." */
        if (id_len >= 8 && strchr(pkg_id, '.') != NULL) {
            for (size_t i = 0; i < c->local_count; ++i) {
                const local_icon_entry *e = &c->local_entries[i];
                if (e->kind == LOCAL_SRC_MSIX && _strnicmp(e->key, pkg_id, id_len) == 0 &&
                    e->key[id_len] != '_' && e->key[id_len] != '.') {
                    if (extract_from_local_entry(factory, e, norm, out_rgba)) return true;
                }
            }
        }
    }

    /* 4. Exact normalized display-name match: prefer ARP (non-uninstaller) -> MSI -> LNK -> MSIX */
    static const local_source_kind k_order[4] = {
        LOCAL_SRC_ARP, LOCAL_SRC_MSI, LOCAL_SRC_LNK, LOCAL_SRC_MSIX
    };
    for (int pass = 0; pass < 4; ++pass) {
        local_source_kind want = k_order[pass];
        for (size_t i = 0; i < c->local_count; ++i) {
            const local_icon_entry *e = &c->local_entries[i];
            if (e->kind != want) continue;
            if (normalized_names_match(norm, e->norm_name)) {
                if (extract_from_local_entry(factory, e, norm, out_rgba)) return true;
            }
        }
    }

    /* 5. Prefix word match on Start Menu shortcuts (e.g. "7-zip" -> "7-zip file manager") */
    for (size_t i = 0; i < c->local_count; ++i) {
        const local_icon_entry *e = &c->local_entries[i];
        if (e->kind == LOCAL_SRC_LNK && normalized_prefix_word_match(norm, e->norm_name)) {
            if (extract_from_local_entry(factory, e, norm, out_rgba)) return true;
        }
    }

    return false;
}

/* ---------------- Cached Web Favicon Fallback (for non-installed catalog apps) ---------------- */

static bool download_domain_favicon(app_icon_cache *c, const char *domain,
                                    uint8_t **bytes_out, size_t *len_out) {
    *bytes_out = NULL;
    *len_out = 0;
    if (!domain || !domain[0]) return false;

    lock_cache(c);
    bool aborted = c->shutdown;
    unlock_cache(c);
    if (aborted) return false;

    wchar_t path_w[256];
    wchar_t dom_w[128];
    if (!utf8_to_wide(domain, dom_w, sizeof dom_w / sizeof dom_w[0])) return false;
    int pn = _snwprintf(path_w, sizeof path_w / sizeof path_w[0],
                        L"/s2/favicons?domain=%ls&sz=64", dom_w);
    if (pn <= 0 || pn >= (int)(sizeof path_w / sizeof path_w[0])) return false;

    HINTERNET session = NULL;
    HINTERNET connect = NULL;
    HINTERNET request = NULL;
    uint8_t *buf = NULL;
    size_t len = 0;
    bool ok = false;

    do {
#ifdef WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY
        session = WinHttpOpen(L"WinKit/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!session && GetLastError() == ERROR_INVALID_PARAMETER) {
            session = WinHttpOpen(L"WinKit/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        }
#else
        session = WinHttpOpen(L"WinKit/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
#endif
        if (!session) break;
        WinHttpSetTimeouts(session, 3000, 3000, 4000, 4000);

        connect = WinHttpConnect(session, L"www.google.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
        if (!connect) break;

        request = WinHttpOpenRequest(connect, L"GET", path_w, NULL, WINHTTP_NO_REFERER,
                                     WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
        if (!request) break;

        lock_cache(c);
        if (c->shutdown) {
            unlock_cache(c);
            WinHttpCloseHandle(request);
            request = NULL;
            break;
        }
        c->active_http_req = request;
        unlock_cache(c);

        if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
            !WinHttpReceiveResponse(request, NULL)) {
            break;
        }

        DWORD status = 0;
        DWORD status_size = sizeof status;
        if (!WinHttpQueryHeaders(request,
                                 WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                 WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size,
                                 WINHTTP_NO_HEADER_INDEX) ||
            status != 200) {
            break;
        }

        size_t cap = 4096;
        buf = malloc(cap);
        if (!buf) break;

        for (;;) {
            lock_cache(c);
            aborted = c->shutdown;
            unlock_cache(c);
            if (aborted) break;

            DWORD avail = 0;
            if (!WinHttpQueryDataAvailable(request, &avail) || avail == 0) break;
            if (len + avail > ICON_HTTP_MAX_BYTES) {
                len = 0;
                break;
            }
            if (len + avail > cap) {
                while (cap < len + avail) cap *= 2;
                uint8_t *grown = realloc(buf, cap);
                if (!grown) {
                    len = 0;
                    break;
                }
                buf = grown;
            }
            DWORD got = 0;
            if (!WinHttpReadData(request, buf + len, avail, &got) || got == 0) break;
            len += got;
        }
        if (!aborted && len > 32) {
            ok = true;
        }
    } while (0);

    close_active_http_req(c);
    if (connect) WinHttpCloseHandle(connect);
    if (session) WinHttpCloseHandle(session);

    if (ok) {
        *bytes_out = buf;
        *len_out = len;
        return true;
    }
    free(buf);
    return false;
}

static bool resolve_domain_icon(app_icon_cache *c, IWICImagingFactory *factory,
                                const char *domain, uint8_t out_rgba[ICON_RGBA_BYTES]) {
    if (!domain || !domain[0]) return false;

    wchar_t disk_path[MAX_PATH] = { 0 };
    bool have_disk = build_domain_cache_path(c, domain, disk_path, MAX_PATH);
    if (have_disk && GetFileAttributesW(disk_path) != INVALID_FILE_ATTRIBUTES) {
        if (decode_image_file_rgba48(factory, disk_path, out_rgba)) return true;
    }

    uint8_t *bytes = NULL;
    size_t len = 0;
    if (!download_domain_favicon(c, domain, &bytes, &len)) return false;

    bool decoded = decode_image_memory_rgba48(factory, bytes, len, out_rgba);
    if (decoded && have_disk) {
        FILE *f = _wfopen(disk_path, L"wb");
        if (f) {
            fwrite(bytes, 1, len, f);
            fclose(f);
        }
    }
    free(bytes);
    return decoded;
}

/* ---------------- Worker Thread ---------------- */

static DWORD WINAPI icon_worker_main(LPVOID param) {
    app_icon_cache *c = param;
    HRESULT co_hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    IWICImagingFactory *factory = NULL;
    if (FAILED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
                                &IID_IWICImagingFactory, (void **)&factory))) {
        factory = NULL;
        app_log_warn("Could not initialize WIC imaging factory for app icons");
    }

    for (;;) {
        WaitForSingleObject(c->ev_work, INFINITE);

        for (;;) {
            bool do_index = false;
            size_t slot_idx = ICON_CACHE_CAP;
            char pkg_id[WINGET_ID_MAX] = "";
            char name[WINGET_NAME_MAX] = "";
            char domain[ICON_DOMAIN_MAX] = "";
            bool only_local_upgrade = false;

            lock_cache(c);
            if (c->shutdown) {
                c->worker_busy = false;
                unlock_cache(c);
                goto done;
            }
            if (!c->index_built || c->index_dirty) {
                do_index = true;
                c->index_dirty = false;
                c->worker_busy = true;
            } else {
                for (size_t i = 0; i < c->slot_count; ++i) {
                    if (c->slots[i].state == ICON_STATE_PENDING || c->slots[i].retry_local) {
                        slot_idx = i;
                        only_local_upgrade = (c->slots[i].state != ICON_STATE_PENDING && c->slots[i].retry_local);
                        c->slots[i].retry_local = false;
                        snprintf(pkg_id, sizeof pkg_id, "%s", c->slots[i].pkg_id);
                        snprintf(name, sizeof name, "%s", c->slots[i].name);
                        snprintf(domain, sizeof domain, "%s", c->slots[i].domain);
                        c->worker_busy = true;
                        break;
                    }
                }
                if (slot_idx >= ICON_CACHE_CAP) {
                    c->worker_busy = false;
                }
            }
            unlock_cache(c);

            if (do_index) {
                rebuild_local_index(c);
                lock_cache(c);
                c->index_built = true;
                unlock_cache(c);
                continue;
            }

            if (slot_idx >= ICON_CACHE_CAP) break;

            uint8_t *rgba = NULL;
            bool got_local = false;
            bool got_any = false;

            if (factory) {
                rgba = malloc(ICON_RGBA_BYTES);
                if (rgba) {
                    got_local = resolve_local_icon(c, factory, pkg_id, name, rgba);
                    got_any = got_local;
                    if (!got_any && !only_local_upgrade && domain[0]) {
                        got_any = resolve_domain_icon(c, factory, domain, rgba);
                    }
                    if (!got_any) {
                        free(rgba);
                        rgba = NULL;
                    }
                }
            }

            lock_cache(c);
            if (!c->shutdown && slot_idx < c->slot_count) {
                icon_slot *slot = &c->slots[slot_idx];
                if (got_any) {
                    free(slot->rgba);
                    slot->rgba = rgba;
                    rgba = NULL;
                    slot->from_local = got_local;
                    slot->state = ICON_STATE_DECODED;
                } else if (!only_local_upgrade) {
                    slot->state = ICON_STATE_NONE;
                }
            }
            unlock_cache(c);
            free(rgba);
        }
    }

done:
    if (factory) IWICImagingFactory_Release(factory);
    if (SUCCEEDED(co_hr)) CoUninitialize();
    return 0;
}

/* ---------------- Public API ---------------- */

app_icon_cache *app_icons_create(bool screenshot_mode) {
    app_icon_cache *c = calloc(1, sizeof *c);
    if (!c) return NULL;
    InitializeCriticalSection(&c->mu);
    c->screenshot_mode = screenshot_mode;

    if (!screenshot_mode) {
        init_disk_cache_dir(c);
        c->index_dirty = true;
        c->ev_work = CreateEventW(NULL, FALSE, FALSE, NULL);
        if (!c->ev_work) {
            app_icons_destroy(c);
            return NULL;
        }
        c->th_worker = CreateThread(NULL, 0, icon_worker_main, c, 0, NULL);
        if (!c->th_worker) {
            app_icons_destroy(c);
            return NULL;
        }
        SetEvent(c->ev_work);
    }
    return c;
}

void app_icons_destroy(app_icon_cache *cache) {
    if (!cache) return;
    lock_cache(cache);
    cache->shutdown = true;
    unlock_cache(cache);
    close_active_http_req(cache);

    if (cache->ev_work) SetEvent(cache->ev_work);
    if (cache->th_worker) {
        WaitForSingleObject(cache->th_worker, INFINITE);
        CloseHandle(cache->th_worker);
    }
    if (cache->ev_work) CloseHandle(cache->ev_work);

    for (size_t i = 0; i < cache->slot_count; ++i) {
        free(cache->slots[i].rgba);
    }
    free(cache->local_entries);
    DeleteCriticalSection(&cache->mu);
    free(cache);
}

void app_icons_refresh_index(app_icon_cache *cache) {
    if (!cache || cache->screenshot_mode) return;
    lock_cache(cache);
    cache->index_dirty = true;
    for (size_t i = 0; i < cache->slot_count; ++i) {
        if (!cache->slots[i].from_local) {
            if (cache->slots[i].state == ICON_STATE_NONE) {
                cache->slots[i].state = ICON_STATE_PENDING;
            } else if (cache->slots[i].state == ICON_STATE_READY) {
                cache->slots[i].retry_local = true;
            }
        }
    }
    unlock_cache(cache);
    if (cache->ev_work) SetEvent(cache->ev_work);
}

void app_icons_poll(app_icon_cache *cache, cui_ctx *ui) {
    if (!cache || !ui || cache->screenshot_mode) return;

    int uploaded = 0;
    bool more_pending = false;

    for (size_t i = 0; i < cache->slot_count; ++i) {
        uint8_t *rgba = NULL;
        cui_texture old_tex = 0;

        lock_cache(cache);
        icon_slot *slot = &cache->slots[i];
        if (slot->state == ICON_STATE_DECODED && slot->rgba && uploaded < ICON_MAX_UPLOADS_PER_FRAME) {
            rgba = slot->rgba;
            slot->rgba = NULL;
            old_tex = slot->tex;
        } else if (slot->state == ICON_STATE_DECODED || slot->state == ICON_STATE_PENDING ||
                   slot->retry_local) {
            more_pending = true;
        }
        unlock_cache(cache);

        if (rgba) {
            cui_texture tex = cui_image_create(ui, ICON_TEX_SIZE, ICON_TEX_SIZE, rgba);
            free(rgba);
            if (old_tex) cui_image_destroy(ui, old_tex);

            lock_cache(cache);
            cache->slots[i].tex = tex;
            cache->slots[i].state = tex ? ICON_STATE_READY : ICON_STATE_NONE;
            unlock_cache(cache);
            ++uploaded;
        }
    }

    lock_cache(cache);
    bool busy = cache->worker_busy || !cache->index_built || cache->index_dirty || more_pending;
    unlock_cache(cache);

    if (uploaded > 0) {
        cui_request_redraw(ui);
    }
    if (busy) {
        cui_request_wakeup(ui, 0.08f);
    }
}

cui_texture app_icons_get(app_icon_cache *cache, const char *pkg_id,
                          const char *name, const char *domain) {
    if (!cache || cache->screenshot_mode || !pkg_id || !pkg_id[0]) return 0;

    cui_texture tex = 0;
    bool wake = false;

    lock_cache(cache);
    for (size_t i = 0; i < cache->slot_count; ++i) {
        icon_slot *slot = &cache->slots[i];
        if (winget_str_eq_ci(slot->pkg_id, pkg_id)) {
            tex = slot->tex;
            /* If a domain was provided later (e.g. catalog match) and slot had none, allow fetching. */
            if (!slot->domain[0] && domain && domain[0]) {
                snprintf(slot->domain, sizeof slot->domain, "%s", domain);
                if (slot->state == ICON_STATE_NONE) {
                    slot->state = ICON_STATE_PENDING;
                    wake = true;
                }
            }
            unlock_cache(cache);
            if (wake && cache->ev_work) SetEvent(cache->ev_work);
            return tex;
        }
    }

    if (cache->slot_count < ICON_CACHE_CAP) {
        icon_slot *slot = &cache->slots[cache->slot_count++];
        memset(slot, 0, sizeof *slot);
        snprintf(slot->pkg_id, sizeof slot->pkg_id, "%s", pkg_id);
        snprintf(slot->name, sizeof slot->name, "%s", (name && name[0]) ? name : pkg_id);
        snprintf(slot->domain, sizeof slot->domain, "%s", (domain && domain[0]) ? domain : "");
        slot->state = ICON_STATE_PENDING;
        wake = true;
    }
    unlock_cache(cache);

    if (wake && cache->ev_work) SetEvent(cache->ev_work);
    return 0;
}
