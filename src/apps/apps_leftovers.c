#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0600
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif
#include <windows.h>
#include <shellapi.h>

#include "apps_leftovers.h"
#include "app_icons.h"
#include "app_log.h"
#include "winkit_common.h"
#include "winkit_history.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- List helpers ---------------- */

void apps_leftover_list_init(apps_leftover_list *list) {
    if (!list) return;
    memset(list, 0, sizeof *list);
}

void apps_leftover_list_clear(apps_leftover_list *list) {
    if (!list) return;
    list->count = 0;
    list->total_bytes = 0;
}

void apps_leftover_list_free(apps_leftover_list *list) {
    if (!list) return;
    free(list->items);
    memset(list, 0, sizeof *list);
}

bool apps_leftover_list_push(apps_leftover_list *list, const apps_leftover_item *item) {
    if (!list || !item) return false;
    if (list->count >= APPS_LEFTOVER_MAX_ITEMS) return false;

    for (size_t i = 0; i < list->count; ++i) {
        if (list->items[i].kind == item->kind &&
            winkit_str_eq_ci(list->items[i].path, item->path)) {
            return true;
        }
    }

    if (list->count >= list->capacity) {
        size_t next_cap = list->capacity ? list->capacity * 2 : 16;
        if (next_cap > APPS_LEFTOVER_MAX_ITEMS) next_cap = APPS_LEFTOVER_MAX_ITEMS;
        apps_leftover_item *grown = realloc(list->items, next_cap * sizeof *grown);
        if (!grown) return false;
        list->items = grown;
        list->capacity = next_cap;
    }

    list->items[list->count++] = *item;
    list->total_bytes += item->size_bytes;
    return true;
}

/* ---------------- UTF-8 / Wide helpers ---------------- */

static wchar_t *utf8_to_wide_alloc(const char *s) {
    if (!s || !s[0]) return NULL;
    int len = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (len <= 0) return NULL;
    wchar_t *w = malloc((size_t)len * sizeof(wchar_t));
    if (!w) return NULL;
    if (MultiByteToWideChar(CP_UTF8, 0, s, -1, w, len) <= 0) {
        free(w);
        return NULL;
    }
    return w;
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

/* ---------------- Safety Guards ---------------- */

static const char *const k_blocked_tokens[] = {
    "windows", "microsoft", "system", "system32", "syswow64", "winsxs",
    "common", "common files", "app", "apps", "application", "applications",
    "program", "programs", "program files", "program files (x86)", "programdata",
    "appdata", "local", "roaming", "locallow", "temp", "tmp", "cache",
    "update", "updater", "updates", "driver", "drivers", "winkit",
    "users", "public", "default", "desktop", "documents", "downloads",
    "pictures", "videos", "music", "favorites", "links", "contacts",
    "packages", "windowsapps", "modifiablewindowsapps", "start menu",
    "startup", "sendto", "templates", "accessories", "internet explorer",
    "windows nt", "windows defender", "windows security", "windows powershell",
    "windowspowershell", "powershell", "edge", "microsoftedge", "onedrive",
    "dotnet", "intel", "amd", "nvidia", "nvidia corporation", "realtek",
    "policies", "classes", "clients", "registeredapplications", "wow6432node",
    "uninstall", "uninstall information", "package cache", "setup", "install",
    "installer", "installshield", "runtime", "redist", "service", "services",
    "shared", "tools", "tool", "util", "utility", "utilities", "data",
    "config", "settings", "logs", "log", "bin", "lib", "pro", "plus", "free",
    "studio", "edition", "client", "server", "manager", "launcher", "viewer",
    "player", "editor", "browser", "core", "sdk", "api", "cli", "gui", "net",
    "web", "odbc", "directx", "direct3d", "directdraw", "directmusic",
    "directplay", "directshow", "khronos", "vulkan", "opencl", "msbuild",
    "reference assemblies", "iis", "windows mail", "windows media player",
    "windows photo viewer", "windows portable devices", "windows sidebar",
    "speech", "diagnostics", "crashdumps", "d3dscache", "elevateddiagnostics",
    "connecteddevicesplatform", "comms", "peerdistrepub", "publishers",
    "virtualstore", "application data", "local settings", "cookies",
    "history", "recent", "nethood", "printhood", "partner", "oem",
};

static void trim_and_lower(const char *src, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!src) return;
    while (*src && isspace((unsigned char)*src)) ++src;
    size_t len = strlen(src);
    while (len > 0 && isspace((unsigned char)src[len - 1])) --len;
    size_t pos = 0;
    bool prev_space = false;
    for (size_t i = 0; i < len && pos + 1 < cap; ++i) {
        unsigned char c = (unsigned char)src[i];
        if (isspace(c)) {
            if (!prev_space && pos > 0) {
                out[pos++] = ' ';
                prev_space = true;
            }
        } else {
            out[pos++] = (char)tolower(c);
            prev_space = false;
        }
    }
    if (pos > 0 && out[pos - 1] == ' ') --pos;
    out[pos] = '\0';
}

static void make_compact_token(const char *src, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!src) return;
    size_t pos = 0;
    for (const char *p = src; *p && pos + 1 < cap; ++p) {
        unsigned char c = (unsigned char)*p;
        if (isalnum(c) || c == '+') {
            out[pos++] = (char)tolower(c);
        }
    }
    out[pos] = '\0';
}

static bool is_blocked_word(const char *name) {
    if (!name || !name[0]) return true;
    size_t n = sizeof k_blocked_tokens / sizeof k_blocked_tokens[0];
    for (size_t i = 0; i < n; ++i) {
        if (winkit_str_eq_ci(name, k_blocked_tokens[i])) return true;
    }
    return false;
}

bool apps_leftover_is_safe_token(const char *token) {
    if (!token || !token[0]) return false;
    char norm[160];
    trim_and_lower(token, norm, sizeof norm);
    if (strlen(norm) < 3) return false;

    char compact[160];
    make_compact_token(norm, compact, sizeof compact);
    if (strlen(compact) < 3) return false;

    /* Reject purely numeric tokens (e.g. "2022", "123"). */
    bool has_alpha = false;
    for (const char *p = compact; *p; ++p) {
        if (isalpha((unsigned char)*p)) {
            has_alpha = true;
            break;
        }
    }
    if (!has_alpha) return false;

    if (is_blocked_word(norm) || is_blocked_word(compact)) return false;

    /* Never allow Microsoft/Windows/WinKit prefixed generic tokens. */
    if (winkit_str_starts_with_ci(norm, "windows ") ||
        winkit_str_starts_with_ci(norm, "microsoft ") ||
        winkit_str_starts_with_ci(norm, "winkit")) {
        return false;
    }

    return true;
}

static bool is_protected_dir_segment(const char *seg) {
    if (!seg || !seg[0]) return true;
    return winkit_str_eq_ci(seg, "Windows") ||
           winkit_str_eq_ci(seg, "System32") ||
           winkit_str_eq_ci(seg, "SysWOW64") ||
           winkit_str_eq_ci(seg, "WinSxS") ||
           winkit_str_eq_ci(seg, "Microsoft") ||
           winkit_str_eq_ci(seg, "WindowsApps") ||
           winkit_str_eq_ci(seg, "ModifiableWindowsApps") ||
           winkit_str_eq_ci(seg, "Packages") ||
           winkit_str_eq_ci(seg, "WinKit") ||
           winkit_str_eq_ci(seg, "Common Files") ||
           winkit_str_eq_ci(seg, "Windows NT") ||
           winkit_str_eq_ci(seg, "Windows Defender") ||
           winkit_str_eq_ci(seg, "WindowsPowerShell") ||
           winkit_str_eq_ci(seg, "Windows Security");
}

bool apps_leftover_is_safe_path(const char *full_path) {
    if (!full_path || !full_path[0]) return false;

    /* Must be an absolute Windows drive path "X:\..." with no traversal or wildcards. */
    size_t len = strlen(full_path);
    if (len < 6) return false;
    if (!isalpha((unsigned char)full_path[0]) || full_path[1] != ':' ||
        (full_path[2] != '\\' && full_path[2] != '/')) {
        return false;
    }
    if (strstr(full_path, "..") != NULL || strchr(full_path, '*') != NULL ||
        strchr(full_path, '?') != NULL) {
        return false;
    }

    /* Normalize slashes and trim trailing slash. */
    char clean[APPS_LEFTOVER_PATH_MAX];
    if (len >= sizeof clean) return false;
    size_t pos = 0;
    for (size_t i = 0; i < len; ++i) {
        char c = full_path[i] == '/' ? '\\' : full_path[i];
        if (c == '\\' && pos > 0 && clean[pos - 1] == '\\') continue;
        clean[pos++] = c;
    }
    while (pos > 3 && clean[pos - 1] == '\\') --pos;
    clean[pos] = '\0';
    if (pos <= 3) return false;

    /* Split path after "X:\" into segments. */
    const char *segs[32];
    size_t seg_lens[32];
    size_t seg_count = 0;
    const char *p = clean + 3;
    while (*p && seg_count < 32) {
        const char *slash = strchr(p, '\\');
        size_t slen = slash ? (size_t)(slash - p) : strlen(p);
        if (slen == 0) return false;
        segs[seg_count] = p;
        seg_lens[seg_count] = slen;
        seg_count++;
        if (!slash) break;
        p = slash + 1;
    }
    if (seg_count == 0) return false;

    /* Copy first segment and leaf segment for checks. */
    char seg0[128] = "";
    char leaf[160] = "";
    if (seg_lens[0] >= sizeof seg0 || seg_lens[seg_count - 1] >= sizeof leaf) return false;
    memcpy(seg0, segs[0], seg_lens[0]);
    seg0[seg_lens[0]] = '\0';
    memcpy(leaf, segs[seg_count - 1], seg_lens[seg_count - 1]);
    leaf[seg_lens[seg_count - 1]] = '\0';

    /* Never touch top-level root directories themselves (e.g. C:\Program Files, C:\Users, C:\Windows). */
    if (seg_count == 1) return false;

    /* Never touch anything inside X:\Windows or X:\System Volume Information or X:\$Recycle.Bin. */
    if (winkit_str_eq_ci(seg0, "Windows") ||
        winkit_str_eq_ci(seg0, "$Recycle.Bin") ||
        winkit_str_eq_ci(seg0, "System Volume Information") ||
        winkit_str_eq_ci(seg0, "Recovery") ||
        winkit_str_eq_ci(seg0, "PerfLogs")) {
        return false;
    }

    /* Protect user profile roots & AppData base folders (X:\Users\<u\>, ...\AppData, ...\AppData\Local|Roaming|LocalLow). */
    if (winkit_str_eq_ci(seg0, "Users")) {
        if (seg_count <= 2) return false; /* X:\Users\<user> */
        char seg2[128] = "";
        if (seg_lens[2] < sizeof seg2) {
            memcpy(seg2, segs[2], seg_lens[2]);
            seg2[seg_lens[2]] = '\0';
        }
        if (winkit_str_eq_ci(seg2, "AppData")) {
            if (seg_count <= 4) return false; /* ...\AppData or ...\AppData\Roaming */
        }
    }

    /* Leaf name must be >= 3 chars and not a protected / generic folder name. */
    if (strlen(leaf) < 3) return false;
    if (is_blocked_word(leaf) || is_protected_dir_segment(leaf)) return false;

    /* Also forbid any protected system/Microsoft/WinKit ancestor segment along the path. */
    for (size_t i = 0; i < seg_count; ++i) {
        char seg[128];
        if (seg_lens[i] >= sizeof seg) continue;
        memcpy(seg, segs[i], seg_lens[i]);
        seg[seg_lens[i]] = '\0';
        if (is_protected_dir_segment(seg)) return false;
    }

    return true;
}

bool apps_leftover_is_safe_regkey(apps_leftover_reg_hive hive, const char *subkey) {
    if (hive != APPS_LEFTOVER_HIVE_HKCU && hive != APPS_LEFTOVER_HIVE_HKLM) return false;
    if (!subkey || !subkey[0]) return false;
    if (strstr(subkey, "..") != NULL) return false;

    /* Must be strictly beneath "Software\". */
    if (!winkit_str_starts_with_ci(subkey, "Software\\")) return false;
    const char *rest = subkey + 9;
    if (!rest[0] || rest[0] == '\\') return false;

    size_t rest_len = strlen(rest);
    if (rest[rest_len - 1] == '\\') return false;
    if (strstr(rest, "\\\\") != NULL) return false;

    /* Extract first segment after Software\ and the leaf segment. */
    const char *slash = strchr(rest, '\\');
    size_t first_len = slash ? (size_t)(slash - rest) : rest_len;
    if (first_len < 3 || first_len >= 160) return false;

    char first[160];
    memcpy(first, rest, first_len);
    first[first_len] = '\0';

    const char *last_slash = strrchr(rest, '\\');
    const char *leaf = last_slash ? last_slash + 1 : rest;
    if (strlen(leaf) < 3) return false;

    if (is_blocked_word(first) || is_protected_dir_segment(first)) return false;
    if (is_blocked_word(leaf) || is_protected_dir_segment(leaf)) return false;
    if (winkit_str_starts_with_ci(first, "Microsoft") ||
        winkit_str_starts_with_ci(first, "Windows") ||
        winkit_str_starts_with_ci(first, "WinKit")) {
        return false;
    }
    if (winkit_str_starts_with_ci(leaf, "Microsoft") ||
        winkit_str_starts_with_ci(leaf, "Windows") ||
        winkit_str_starts_with_ci(leaf, "WinKit")) {
        return false;
    }

    return true;
}

/* ---------------- Token Extraction & Matching ---------------- */

enum { MAX_MATCH_TOKENS = 8 };

typedef struct {
    char products[MAX_MATCH_TOKENS][128];
    size_t product_count;
    char publishers[MAX_MATCH_TOKENS][128];
    size_t publisher_count;
} match_tokens;

static void add_unique_token(char arr[][128], size_t *count, const char *raw) {
    if (!raw || !raw[0] || *count >= MAX_MATCH_TOKENS) return;
    char norm[128];
    trim_and_lower(raw, norm, sizeof norm);
    if (!apps_leftover_is_safe_token(norm)) return;

    for (size_t i = 0; i < *count; ++i) {
        if (winkit_str_eq_ci(arr[i], norm)) return;
    }
    snprintf(arr[(*count)++], 128, "%s", norm);
}

static bool is_version_or_arch_part(const char *part) {
    if (!part || !part[0]) return true;
    if (winkit_str_eq_ci(part, "x64") || winkit_str_eq_ci(part, "x86") ||
        winkit_str_eq_ci(part, "arm64") || winkit_str_eq_ci(part, "lts") ||
        winkit_str_eq_ci(part, "beta") || winkit_str_eq_ci(part, "nightly") ||
        winkit_str_eq_ci(part, "dev") || winkit_str_eq_ci(part, "canary") ||
        winkit_str_eq_ci(part, "esr") || winkit_str_eq_ci(part, "preview")) {
        return true;
    }
    bool all_ver = true;
    for (const char *p = part; *p; ++p) {
        if (!isdigit((unsigned char)*p) && *p != '.' && *p != 'v' && *p != 'V') {
            all_ver = false;
            break;
        }
    }
    return all_ver;
}

static void build_match_tokens(const char *app_name, const char *pkg_id, match_tokens *out) {
    memset(out, 0, sizeof *out);

    char norm_name[160] = "";
    if (app_name && app_name[0]) {
        app_icons_normalize_name(app_name, norm_name, sizeof norm_name);
        add_unique_token(out->products, &out->product_count, norm_name);

        /* Strip leading "microsoft " if present so e.g. "Microsoft PowerToys" -> "powertoys". */
        if (winkit_str_starts_with_ci(norm_name, "microsoft ")) {
            add_unique_token(out->products, &out->product_count, norm_name + 10);
        }

        /* If 2+ words, first word can serve as publisher hint for depth-2 scans (e.g. "Mozilla Firefox"). */
        const char *sp = strchr(norm_name, ' ');
        if (sp && sp > norm_name) {
            char first_word[128];
            size_t flen = (size_t)(sp - norm_name);
            if (flen < sizeof first_word) {
                memcpy(first_word, norm_name, flen);
                first_word[flen] = '\0';
                add_unique_token(out->publishers, &out->publisher_count, first_word);
            }
            const char *rest = sp + 1;
            while (*rest == ' ') ++rest;
            if (strlen(rest) >= 4) {
                add_unique_token(out->products, &out->product_count, rest);
            }
        }
    }

    if (pkg_id && pkg_id[0] &&
        !winkit_str_starts_with_ci(pkg_id, "ARP\\") &&
        !winkit_str_starts_with_ci(pkg_id, "MSIX\\")) {
        char id_copy[160];
        snprintf(id_copy, sizeof id_copy, "%s", pkg_id);
        char *parts[6] = { 0 };
        size_t part_count = 0;
        char *p = id_copy;
        while (*p && part_count < 6) {
            parts[part_count++] = p;
            char *dot = strchr(p, '.');
            if (!dot) break;
            *dot = '\0';
            p = dot + 1;
        }
        if (part_count >= 2) {
            const char *pub = parts[0];
            const char *prod = parts[1];
            char pub_compact[128], prod_compact[128];
            make_compact_token(pub, pub_compact, sizeof pub_compact);
            make_compact_token(prod, prod_compact, sizeof prod_compact);

            if (winkit_str_eq_ci(pub_compact, prod_compact)) {
                /* Same publisher & product (e.g. 7zip.7zip, Discord.Discord, Git.Git). */
                add_unique_token(out->products, &out->product_count, prod);
            } else {
                add_unique_token(out->publishers, &out->publisher_count, pub);
                if (!is_version_or_arch_part(prod)) {
                    add_unique_token(out->products, &out->product_count, prod);
                }
                if (part_count >= 3 && !is_version_or_arch_part(parts[2])) {
                    char combined[160];
                    snprintf(combined, sizeof combined, "%s %s", prod, parts[2]);
                    add_unique_token(out->products, &out->product_count, combined);
                }
                char pub_prod[160];
                snprintf(pub_prod, sizeof pub_prod, "%s %s", pub, prod);
                add_unique_token(out->products, &out->product_count, pub_prod);
            }
        }
    }
}

static bool entry_matches_token(const char *entry_name, const char *tok) {
    if (!entry_name || !tok || !apps_leftover_is_safe_token(entry_name)) return false;

    char norm_entry[160];
    trim_and_lower(entry_name, norm_entry, sizeof norm_entry);
    if (winkit_str_eq_ci(norm_entry, tok)) return true;

    char compact_entry[160];
    char compact_tok[160];
    make_compact_token(norm_entry, compact_entry, sizeof compact_entry);
    make_compact_token(tok, compact_tok, sizeof compact_tok);
    if (strlen(compact_tok) >= 3 && winkit_str_eq_ci(compact_entry, compact_tok)) return true;

    /* Clean word-boundary prefix match (e.g. "firefox" matches "Firefox Developer Edition" or "Firefox-128"). */
    size_t tlen = strlen(tok);
    size_t elen = strlen(norm_entry);
    if (tlen >= 3 && elen > tlen && _strnicmp(norm_entry, tok, tlen) == 0) {
        char next = norm_entry[tlen];
        if (next == ' ' || next == '-' || next == '_' || next == '.') {
            return true;
        }
    }
    return false;
}

static bool matches_any_token(const char *entry_name, const char (*tokens)[128], size_t count) {
    for (size_t i = 0; i < count; ++i) {
        if (entry_matches_token(entry_name, tokens[i])) return true;
    }
    return false;
}

/* ---------------- Directory Size Measurement ---------------- */

enum {
    SIZE_SCAN_MAX_DEPTH = 10,
    SIZE_SCAN_MAX_FILES = 6000,
    SIZE_SCAN_MAX_MS = 180,
};

typedef struct {
    uint64_t bytes;
    uint32_t files;
    ULONGLONG start_ms;
    bool budget_hit;
} dir_size_ctx;

static void measure_dir_recursive(const wchar_t *dir_w, int depth, dir_size_ctx *ctx) {
    if (!dir_w || depth > SIZE_SCAN_MAX_DEPTH || ctx->budget_hit) return;
    if (ctx->files >= SIZE_SCAN_MAX_FILES || (GetTickCount64() - ctx->start_ms) >= SIZE_SCAN_MAX_MS) {
        ctx->budget_hit = true;
        return;
    }

    size_t dlen = wcslen(dir_w);
    wchar_t *pattern = malloc((dlen + 4) * sizeof(wchar_t));
    if (!pattern) return;
    memcpy(pattern, dir_w, dlen * sizeof(wchar_t));
    size_t p = dlen;
    if (p > 0 && pattern[p - 1] != L'\\') pattern[p++] = L'\\';
    pattern[p++] = L'*';
    pattern[p] = L'\0';

    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW(pattern, FindExInfoBasic, &fd,
                                FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    free(pattern);
    if (h == INVALID_HANDLE_VALUE) return;

    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;

        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            size_t clen = wcslen(fd.cFileName);
            wchar_t *child = malloc((dlen + clen + 3) * sizeof(wchar_t));
            if (child) {
                _snwprintf(child, dlen + clen + 3, L"%ls\\%ls", dir_w, fd.cFileName);
                measure_dir_recursive(child, depth + 1, ctx);
                free(child);
            }
        } else {
            uint64_t fsz = ((uint64_t)fd.nFileSizeHigh << 32) | (uint64_t)fd.nFileSizeLow;
            ctx->bytes += fsz;
            ctx->files++;
        }
        if (ctx->files >= SIZE_SCAN_MAX_FILES ||
            (GetTickCount64() - ctx->start_ms) >= SIZE_SCAN_MAX_MS) {
            ctx->budget_hit = true;
            break;
        }
    } while (FindNextFileW(h, &fd));

    FindClose(h);
}

static void measure_folder_stats(const char *path_utf8, uint64_t *bytes_out, uint32_t *files_out) {
    if (bytes_out) *bytes_out = 0;
    if (files_out) *files_out = 0;
    wchar_t *wdir = utf8_to_wide_alloc(path_utf8);
    if (!wdir) return;
    dir_size_ctx ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.start_ms = GetTickCount64();
    measure_dir_recursive(wdir, 0, &ctx);
    free(wdir);
    if (bytes_out) *bytes_out = ctx.bytes;
    if (files_out) *files_out = ctx.files;
}

/* ---------------- Filesystem Scanner ---------------- */

static void add_folder_leftover(const char *full_path, const char *location_label,
                                apps_leftover_list *out, size_t *added) {
    if (!apps_leftover_is_safe_path(full_path)) return;
    apps_leftover_item item;
    memset(&item, 0, sizeof item);
    item.kind = APPS_LEFTOVER_FOLDER;
    item.reg_hive = APPS_LEFTOVER_HIVE_NONE;
    snprintf(item.path, sizeof item.path, "%s", full_path);
    snprintf(item.location, sizeof item.location, "%s",
             (location_label && location_label[0]) ? location_label : "Folder");
    measure_folder_stats(full_path, &item.size_bytes, &item.item_count);
    item.selected = true;
    size_t prev = out->count;
    if (apps_leftover_list_push(out, &item) && out->count > prev) {
        if (added) (*added)++;
    }
}

static void scan_dir_children_depth2(const char *parent_dir, const char *location_label,
                                     const match_tokens *toks, apps_leftover_list *out,
                                     size_t *added) {
    char pat_utf8[APPS_LEFTOVER_PATH_MAX + 8];
    snprintf(pat_utf8, sizeof pat_utf8, "%s\\*", parent_dir);
    wchar_t *wpat = utf8_to_wide_alloc(pat_utf8);
    if (!wpat) return;

    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW(wpat, FindExInfoBasic, &fd,
                                FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    free(wpat);
    if (h == INVALID_HANDLE_VALUE) return;

    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;

        char child_name[256];
        if (!wide_to_utf8_buf(fd.cFileName, child_name, sizeof child_name)) continue;

        if (matches_any_token(child_name, toks->products, toks->product_count)) {
            char child_path[APPS_LEFTOVER_PATH_MAX];
            snprintf(child_path, sizeof child_path, "%s\\%s", parent_dir, child_name);
            add_folder_leftover(child_path, location_label, out, added);
        }
    } while (FindNextFileW(h, &fd) && out->count < APPS_LEFTOVER_MAX_ITEMS);

    FindClose(h);
}

size_t apps_leftover_scan_dir_root(const char *root_dir,
                                   const char *location_label,
                                   const char *app_name,
                                   const char *pkg_id,
                                   apps_leftover_list *out) {
    if (!root_dir || !root_dir[0] || !out) return 0;

    match_tokens toks;
    build_match_tokens(app_name, pkg_id, &toks);
    if (toks.product_count == 0) return 0;

    /* Trim trailing slash on root_dir. */
    char clean_root[APPS_LEFTOVER_PATH_MAX];
    snprintf(clean_root, sizeof clean_root, "%s", root_dir);
    size_t rlen = strlen(clean_root);
    while (rlen > 3 && (clean_root[rlen - 1] == '\\' || clean_root[rlen - 1] == '/')) {
        clean_root[--rlen] = '\0';
    }

    char pat_utf8[APPS_LEFTOVER_PATH_MAX + 8];
    snprintf(pat_utf8, sizeof pat_utf8, "%s\\*", clean_root);
    wchar_t *wpat = utf8_to_wide_alloc(pat_utf8);
    if (!wpat) return 0;

    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW(wpat, FindExInfoBasic, &fd,
                                FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    free(wpat);
    if (h == INVALID_HANDLE_VALUE) return 0;

    size_t added = 0;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;

        char name[256];
        if (!wide_to_utf8_buf(fd.cFileName, name, sizeof name)) continue;

        char child_path[APPS_LEFTOVER_PATH_MAX];
        snprintf(child_path, sizeof child_path, "%s\\%s", clean_root, name);

        if (matches_any_token(name, toks.products, toks.product_count)) {
            add_folder_leftover(child_path, location_label, out, &added);
        } else if (matches_any_token(name, toks.publishers, toks.publisher_count)) {
            /* Publisher container (e.g. Mozilla, Google): only match product subdirs inside it. */
            if (apps_leftover_is_safe_path(child_path)) {
                scan_dir_children_depth2(child_path, location_label, &toks, out, &added);
            }
        }
    } while (FindNextFileW(h, &fd) && out->count < APPS_LEFTOVER_MAX_ITEMS);

    FindClose(h);
    return added;
}

/* ---------------- Registry Scanner ---------------- */

static HKEY hive_to_hkey(apps_leftover_reg_hive hive) {
    if (hive == APPS_LEFTOVER_HIVE_HKCU) return HKEY_CURRENT_USER;
    if (hive == APPS_LEFTOVER_HIVE_HKLM) return HKEY_LOCAL_MACHINE;
    return NULL;
}

static const char *hive_prefix(apps_leftover_reg_hive hive) {
    if (hive == APPS_LEFTOVER_HIVE_HKCU) return "HKCU";
    if (hive == APPS_LEFTOVER_HIVE_HKLM) return "HKLM";
    return "REG";
}

static uint32_t count_regkey_entries(HKEY hroot, const wchar_t *wsubkey) {
    HKEY h = NULL;
    if (RegOpenKeyExW(hroot, wsubkey, 0, KEY_READ, &h) != ERROR_SUCCESS) return 0;
    DWORD subkeys = 0, values = 0;
    RegQueryInfoKeyW(h, NULL, NULL, NULL, &subkeys, NULL, NULL, &values, NULL, NULL, NULL, NULL);
    RegCloseKey(h);
    return (uint32_t)(subkeys + values);
}

static void add_reg_leftover(apps_leftover_reg_hive hive, const char *subkey,
                             const char *location_label, apps_leftover_list *out, size_t *added) {
    if (!apps_leftover_is_safe_regkey(hive, subkey)) return;
    apps_leftover_item item;
    memset(&item, 0, sizeof item);
    item.kind = APPS_LEFTOVER_REGKEY;
    item.reg_hive = hive;
    snprintf(item.path, sizeof item.path, "%s\\%s", hive_prefix(hive), subkey);
    snprintf(item.reg_subkey, sizeof item.reg_subkey, "%s", subkey);
    snprintf(item.location, sizeof item.location, "%s",
             (location_label && location_label[0]) ? location_label : "Registry");

    wchar_t *wsub = utf8_to_wide_alloc(subkey);
    if (wsub) {
        item.item_count = count_regkey_entries(hive_to_hkey(hive), wsub);
        free(wsub);
    }
    item.selected = true;
    size_t prev = out->count;
    if (apps_leftover_list_push(out, &item) && out->count > prev) {
        if (added) (*added)++;
    }
}

static void scan_reg_children_depth2(apps_leftover_reg_hive hive, const char *parent_subkey,
                                     const char *location_label, const match_tokens *toks,
                                     apps_leftover_list *out, size_t *added) {
    HKEY hroot = hive_to_hkey(hive);
    if (!hroot) return;
    wchar_t *wparent = utf8_to_wide_alloc(parent_subkey);
    if (!wparent) return;

    HKEY hparent = NULL;
    if (RegOpenKeyExW(hroot, wparent, 0, KEY_READ, &hparent) != ERROR_SUCCESS) {
        free(wparent);
        return;
    }
    free(wparent);

    wchar_t name_w[256];
    for (DWORD i = 0; out->count < APPS_LEFTOVER_MAX_ITEMS; ++i) {
        DWORD nlen = (DWORD)(sizeof name_w / sizeof name_w[0]);
        if (RegEnumKeyExW(hparent, i, name_w, &nlen, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) {
            break;
        }
        char child_name[256];
        if (!wide_to_utf8_buf(name_w, child_name, sizeof child_name)) continue;
        if (matches_any_token(child_name, toks->products, toks->product_count)) {
            char full_sub[APPS_LEFTOVER_PATH_MAX];
            snprintf(full_sub, sizeof full_sub, "%s\\%s", parent_subkey, child_name);
            add_reg_leftover(hive, full_sub, location_label, out, added);
        }
    }
    RegCloseKey(hparent);
}

size_t apps_leftover_scan_reg_root(apps_leftover_reg_hive hive,
                                   const char *base_subkey,
                                   const char *location_label,
                                   const char *app_name,
                                   const char *pkg_id,
                                   apps_leftover_list *out) {
    HKEY hroot = hive_to_hkey(hive);
    if (!hroot || !base_subkey || !base_subkey[0] || !out) return 0;

    match_tokens toks;
    build_match_tokens(app_name, pkg_id, &toks);
    if (toks.product_count == 0) return 0;

    wchar_t *wbase = utf8_to_wide_alloc(base_subkey);
    if (!wbase) return 0;

    HKEY hbase = NULL;
    if (RegOpenKeyExW(hroot, wbase, 0, KEY_READ, &hbase) != ERROR_SUCCESS) {
        free(wbase);
        return 0;
    }
    free(wbase);

    size_t added = 0;
    wchar_t name_w[256];
    for (DWORD i = 0; out->count < APPS_LEFTOVER_MAX_ITEMS; ++i) {
        DWORD nlen = (DWORD)(sizeof name_w / sizeof name_w[0]);
        if (RegEnumKeyExW(hbase, i, name_w, &nlen, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) {
            break;
        }
        char child_name[256];
        if (!wide_to_utf8_buf(name_w, child_name, sizeof child_name)) continue;

        char full_sub[APPS_LEFTOVER_PATH_MAX];
        snprintf(full_sub, sizeof full_sub, "%s\\%s", base_subkey, child_name);

        if (matches_any_token(child_name, toks.products, toks.product_count)) {
            add_reg_leftover(hive, full_sub, location_label, out, &added);
        } else if (matches_any_token(child_name, toks.publishers, toks.publisher_count)) {
            if (apps_leftover_is_safe_regkey(hive, full_sub)) {
                scan_reg_children_depth2(hive, full_sub, location_label, &toks, out, &added);
            }
        }
    }

    RegCloseKey(hbase);
    return added;
}

static bool get_env_utf8(const wchar_t *var_name, char *out, size_t cap) {
    if (!var_name || !out || cap == 0) return false;
    out[0] = '\0';
    wchar_t wbuf[MAX_PATH * 2];
    DWORD n = GetEnvironmentVariableW(var_name, wbuf, (DWORD)(sizeof wbuf / sizeof wbuf[0]));
    if (n == 0 || n >= (DWORD)(sizeof wbuf / sizeof wbuf[0])) return false;
    return wide_to_utf8_buf(wbuf, out, cap);
}

size_t apps_leftover_scan_all(const char *app_name, const char *pkg_id, apps_leftover_list *out) {
    if (!out) return 0;
    apps_leftover_list_clear(out);

    static const struct {
        const wchar_t *env_var;
        const char *label;
    } k_roots[] = {
        { L"APPDATA",           "%APPDATA%" },
        { L"LOCALAPPDATA",      "%LOCALAPPDATA%" },
        { L"PROGRAMDATA",       "%PROGRAMDATA%" },
        { L"ProgramFiles",      "Program Files" },
        { L"ProgramFiles(x86)", "Program Files (x86)" },
    };

    char dir_path[APPS_LEFTOVER_PATH_MAX];
    for (size_t i = 0; i < sizeof k_roots / sizeof k_roots[0]; ++i) {
        if (get_env_utf8(k_roots[i].env_var, dir_path, sizeof dir_path)) {
            apps_leftover_scan_dir_root(dir_path, k_roots[i].label, app_name, pkg_id, out);
        }
    }

    apps_leftover_scan_reg_root(APPS_LEFTOVER_HIVE_HKCU, "Software", "HKCU\\Software",
                                app_name, pkg_id, out);
    apps_leftover_scan_reg_root(APPS_LEFTOVER_HIVE_HKLM, "Software", "HKLM\\Software",
                                app_name, pkg_id, out);

    return out->count;
}

/* ---------------- Safe Removal & Reveal ---------------- */

bool apps_leftover_remove_folder(const char *full_path, char *err_out, size_t err_cap) {
    if (err_out && err_cap > 0) err_out[0] = '\0';
    if (!apps_leftover_is_safe_path(full_path)) {
        if (err_out && err_cap > 0) {
            snprintf(err_out, err_cap, "Blocked protected or invalid folder path.");
        }
        return false;
    }

    wchar_t *wpath = utf8_to_wide_alloc(full_path);
    if (!wpath) {
        if (err_out && err_cap > 0) snprintf(err_out, err_cap, "Invalid path encoding.");
        return false;
    }

    DWORD attrs = GetFileAttributesW(wpath);
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        free(wpath);
        return true; /* Already gone */
    }
    if (attrs & FILE_ATTRIBUTE_REPARSE_POINT) {
        free(wpath);
        if (err_out && err_cap > 0) snprintf(err_out, err_cap, "Refused to delete symlink/junction.");
        return false;
    }

    size_t wlen = wcslen(wpath);
    wchar_t *zz = calloc(wlen + 2, sizeof(wchar_t));
    if (!zz) {
        free(wpath);
        return false;
    }
    memcpy(zz, wpath, wlen * sizeof(wchar_t));
    free(wpath);

    SHFILEOPSTRUCTW op;
    memset(&op, 0, sizeof op);
    op.wFunc = FO_DELETE;
    op.pFrom = zz;
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT;

    int res = SHFileOperationW(&op);
    free(zz);

    if (res != 0 || op.fAnyOperationsAborted) {
        if (err_out && err_cap > 0) {
            snprintf(err_out, err_cap, "Could not move folder to Recycle Bin (error %d; may require Admin or be in use).", res);
        }
        return false;
    }
    return true;
}

bool apps_leftover_remove_regkey(apps_leftover_reg_hive hive, const char *subkey,
                                 char *err_out, size_t err_cap) {
    if (err_out && err_cap > 0) err_out[0] = '\0';
    if (!apps_leftover_is_safe_regkey(hive, subkey)) {
        if (err_out && err_cap > 0) {
            snprintf(err_out, err_cap, "Blocked protected or invalid registry key.");
        }
        return false;
    }

    HKEY hroot = hive_to_hkey(hive);
    wchar_t *wsub = utf8_to_wide_alloc(subkey);
    if (!hroot || !wsub) {
        free(wsub);
        return false;
    }

    LONG rc = RegDeleteTreeW(hroot, wsub);
    free(wsub);
    if (rc == ERROR_SUCCESS || rc == ERROR_FILE_NOT_FOUND) {
        return true;
    }

    if (err_out && err_cap > 0) {
        if (rc == ERROR_ACCESS_DENIED) {
            snprintf(err_out, err_cap, "Access denied deleting registry key (run as Administrator for HKLM).");
        } else {
            snprintf(err_out, err_cap, "Could not delete registry key (Win32 error %ld).", rc);
        }
    }
    return false;
}

bool apps_leftover_reveal_in_explorer(const char *full_path) {
    if (!full_path || !full_path[0]) return false;
    wchar_t *wpath = utf8_to_wide_alloc(full_path);
    if (!wpath) return false;

    size_t cap = wcslen(wpath) + 32;
    wchar_t *params = malloc(cap * sizeof(wchar_t));
    bool ok = false;
    if (params) {
        _snwprintf(params, cap, L"/select,\"%ls\"", wpath);
        HINSTANCE r = ShellExecuteW(NULL, L"open", L"explorer.exe", params, NULL, SW_SHOWNORMAL);
        ok = ((INT_PTR)r > 32);
        free(params);
    }
    free(wpath);
    return ok;
}

/* ---------------- Async Leftover Scanner Worker ---------------- */

struct apps_leftover_scanner {
    CRITICAL_SECTION mu;
    bool shutdown;
    HANDLE ev_work;
    HANDLE th_worker;

    apps_leftover_wakeup_fn wakeup_fn;
    void *wakeup_user;

    bool scan_requested;
    bool remove_requested;
    bool busy;
    bool removing;
    bool scan_done;
    uint64_t generation;

    char req_name[160];
    char req_id[160];
    char target_name[160];
    char target_id[160];

    apps_leftover_list results;
    apps_leftover_list pending_remove;

    bool has_remove_event;
    size_t ev_ok;
    size_t ev_fail;
    uint64_t ev_bytes;
    char ev_error[160];
};

static void sc_lock(apps_leftover_scanner *sc) { EnterCriticalSection(&sc->mu); }
static void sc_unlock(apps_leftover_scanner *sc) { LeaveCriticalSection(&sc->mu); }

static void sc_wake(apps_leftover_scanner *sc) {
    apps_leftover_wakeup_fn fn = NULL;
    void *user = NULL;
    sc_lock(sc);
    if (!sc->shutdown) {
        fn = sc->wakeup_fn;
        user = sc->wakeup_user;
    }
    sc_unlock(sc);
    if (fn) fn(user);
}

static bool copy_leftover_list(const apps_leftover_list *src, apps_leftover_list *dst) {
    if (!src || !dst) return false;
    apps_leftover_list_clear(dst);
    for (size_t i = 0; i < src->count; ++i) {
        if (!apps_leftover_list_push(dst, &src->items[i])) return false;
    }
    return true;
}

static DWORD WINAPI leftover_worker_main(LPVOID param) {
    apps_leftover_scanner *sc = (apps_leftover_scanner *)param;
    for (;;) {
        WaitForSingleObject(sc->ev_work, INFINITE);
        for (;;) {
            bool do_scan = false;
            bool do_remove = false;
            char name[160] = "";
            char id[160] = "";
            apps_leftover_list to_remove;
            apps_leftover_list_init(&to_remove);

            sc_lock(sc);
            if (sc->shutdown) {
                sc_unlock(sc);
                apps_leftover_list_free(&to_remove);
                return 0;
            }
            if (sc->remove_requested) {
                sc->remove_requested = false;
                sc->busy = true;
                sc->removing = true;
                snprintf(name, sizeof name, "%s", sc->target_name);
                snprintf(id, sizeof id, "%s", sc->target_id);
                copy_leftover_list(&sc->pending_remove, &to_remove);
                apps_leftover_list_clear(&sc->pending_remove);
                do_remove = true;
            } else if (sc->scan_requested) {
                sc->scan_requested = false;
                sc->busy = true;
                sc->removing = false;
                sc->scan_done = false;
                snprintf(name, sizeof name, "%s", sc->req_name);
                snprintf(id, sizeof id, "%s", sc->req_id);
                snprintf(sc->target_name, sizeof sc->target_name, "%s", name);
                snprintf(sc->target_id, sizeof sc->target_id, "%s", id);
                apps_leftover_list_clear(&sc->results);
                sc->generation++;
                do_scan = true;
            }
            sc_unlock(sc);

            if (!do_scan && !do_remove) {
                apps_leftover_list_free(&to_remove);
                break;
            }

            if (do_scan) {
                apps_leftover_list found;
                apps_leftover_list_init(&found);
                apps_leftover_scan_all(name, id, &found);

                sc_lock(sc);
                if (!sc->shutdown && !sc->scan_requested) {
                    apps_leftover_list_free(&sc->results);
                    sc->results = found;
                    memset(&found, 0, sizeof found);
                    sc->scan_done = true;
                    sc->busy = false;
                    sc->generation++;
                }
                sc_unlock(sc);
                apps_leftover_list_free(&found);
                sc_wake(sc);
            } else if (do_remove) {
                size_t ok_n = 0, fail_n = 0;
                uint64_t bytes_freed = 0;
                char first_err[160] = "";

                for (size_t i = 0; i < to_remove.count; ++i) {
                    const apps_leftover_item *it = &to_remove.items[i];
                    char err[160] = "";
                    bool ok = false;
                    if (it->kind == APPS_LEFTOVER_FOLDER) {
                        ok = apps_leftover_remove_folder(it->path, err, sizeof err);
                    } else {
                        ok = apps_leftover_remove_regkey(it->reg_hive, it->reg_subkey, err, sizeof err);
                    }
                    if (ok) {
                        ok_n++;
                        bytes_freed += it->size_bytes;
                        sc_lock(sc);
                        for (size_t j = 0; j < sc->results.count; ++j) {
                            if (sc->results.items[j].kind == it->kind &&
                                winkit_str_eq_ci(sc->results.items[j].path, it->path)) {
                                sc->results.items[j].removed = true;
                                sc->results.items[j].selected = false;
                                break;
                            }
                        }
                        sc_unlock(sc);
                    } else {
                        fail_n++;
                        if (!first_err[0] && err[0]) {
                            snprintf(first_err, sizeof first_err, "%s", err);
                        }
                    }
                }

                char size_str[32] = "";
                winkit_format_bytes(bytes_freed, WINKIT_BYTES_DEFAULT, size_str, sizeof size_str);
                char detail[256];
                if (fail_n == 0) {
                    snprintf(detail, sizeof detail, "%s: removed %zu leftover %s (%s)",
                             name[0] ? name : id, ok_n, ok_n == 1 ? "item" : "items", size_str);
                } else {
                    snprintf(detail, sizeof detail, "%s: removed %zu, %zu failed (%s)",
                             name[0] ? name : id, ok_n, fail_n,
                             first_err[0] ? first_err : "error");
                }
                winkit_history_record("Apps", "apps", "Clean app leftovers", detail,
                                      "Removed folders can be restored from Recycle Bin",
                                      fail_n == 0 && ok_n > 0);
                app_log_info("Leftover cleanup: %s", detail);

                sc_lock(sc);
                sc->busy = false;
                sc->removing = false;
                sc->has_remove_event = true;
                sc->ev_ok = ok_n;
                sc->ev_fail = fail_n;
                sc->ev_bytes = bytes_freed;
                snprintf(sc->ev_error, sizeof sc->ev_error, "%s", first_err);
                sc->generation++;
                sc_unlock(sc);
                apps_leftover_list_free(&to_remove);
                sc_wake(sc);
            }
        }
    }
}

apps_leftover_scanner *apps_leftover_scanner_create(void) {
    apps_leftover_scanner *sc = calloc(1, sizeof *sc);
    if (!sc) return NULL;
    InitializeCriticalSection(&sc->mu);
    apps_leftover_list_init(&sc->results);
    apps_leftover_list_init(&sc->pending_remove);

    sc->ev_work = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!sc->ev_work) {
        DeleteCriticalSection(&sc->mu);
        free(sc);
        return NULL;
    }
    sc->th_worker = CreateThread(NULL, 0, leftover_worker_main, sc, 0, NULL);
    if (!sc->th_worker) {
        CloseHandle(sc->ev_work);
        DeleteCriticalSection(&sc->mu);
        free(sc);
        return NULL;
    }
    return sc;
}

void apps_leftover_scanner_destroy(apps_leftover_scanner *sc) {
    if (!sc) return;
    sc_lock(sc);
    sc->shutdown = true;
    sc->wakeup_fn = NULL;
    sc->wakeup_user = NULL;
    sc_unlock(sc);

    if (sc->ev_work) SetEvent(sc->ev_work);
    if (sc->th_worker) {
        WaitForSingleObject(sc->th_worker, 2000);
        CloseHandle(sc->th_worker);
    }
    if (sc->ev_work) CloseHandle(sc->ev_work);

    apps_leftover_list_free(&sc->results);
    apps_leftover_list_free(&sc->pending_remove);
    DeleteCriticalSection(&sc->mu);
    free(sc);
}

void apps_leftover_scanner_set_wakeup(apps_leftover_scanner *sc,
                                      apps_leftover_wakeup_fn fn, void *user) {
    if (!sc) return;
    sc_lock(sc);
    sc->wakeup_fn = fn;
    sc->wakeup_user = user;
    sc_unlock(sc);
}

void apps_leftover_scanner_start_scan(apps_leftover_scanner *sc,
                                      const char *app_name, const char *pkg_id) {
    if (!sc) return;
    sc_lock(sc);
    if (!sc->shutdown) {
        snprintf(sc->req_name, sizeof sc->req_name, "%s", app_name ? app_name : "");
        snprintf(sc->req_id, sizeof sc->req_id, "%s", pkg_id ? pkg_id : "");
        sc->scan_requested = true;
        sc->busy = true;
        sc->removing = false;
        sc->scan_done = false;
        sc->generation++;
    }
    sc_unlock(sc);
    SetEvent(sc->ev_work);
}

bool apps_leftover_scanner_start_remove(apps_leftover_scanner *sc,
                                        const apps_leftover_item *items, size_t count) {
    if (!sc || !items || count == 0) return false;
    sc_lock(sc);
    if (sc->shutdown || sc->busy) {
        sc_unlock(sc);
        return false;
    }
    apps_leftover_list_clear(&sc->pending_remove);
    size_t queued = 0;
    for (size_t i = 0; i < count; ++i) {
        if (items[i].selected && !items[i].removed) {
            if (apps_leftover_list_push(&sc->pending_remove, &items[i])) queued++;
        }
    }
    if (queued == 0) {
        sc_unlock(sc);
        return false;
    }
    sc->remove_requested = true;
    sc->busy = true;
    sc->removing = true;
    sc->generation++;
    sc_unlock(sc);
    SetEvent(sc->ev_work);
    return true;
}

void apps_leftover_scanner_get_status(apps_leftover_scanner *sc,
                                      apps_leftover_scanner_status *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (!sc) return;
    sc_lock(sc);
    out->busy = sc->busy || sc->scan_requested || sc->remove_requested;
    out->removing = sc->removing || sc->remove_requested;
    out->scan_done = sc->scan_done;
    out->generation = sc->generation;
    snprintf(out->target_name, sizeof out->target_name, "%s", sc->target_name);
    snprintf(out->target_id, sizeof out->target_id, "%s", sc->target_id);
    out->item_count = sc->results.count;
    out->total_bytes = sc->results.total_bytes;
    out->has_remove_event = sc->has_remove_event;
    sc_unlock(sc);
}

bool apps_leftover_scanner_is_busy(apps_leftover_scanner *sc) {
    if (!sc) return false;
    sc_lock(sc);
    bool b = sc->busy || sc->scan_requested || sc->remove_requested || sc->has_remove_event;
    sc_unlock(sc);
    return b;
}

bool apps_leftover_scanner_copy_results(apps_leftover_scanner *sc, apps_leftover_list *dst) {
    if (!sc || !dst) return false;
    sc_lock(sc);
    bool ok = copy_leftover_list(&sc->results, dst);
    sc_unlock(sc);
    return ok;
}

bool apps_leftover_scanner_pop_remove_event(apps_leftover_scanner *sc,
                                            size_t *ok_out, size_t *fail_out,
                                            uint64_t *bytes_out,
                                            char *err_out, size_t err_cap) {
    if (!sc) return false;
    sc_lock(sc);
    if (!sc->has_remove_event) {
        sc_unlock(sc);
        return false;
    }
    sc->has_remove_event = false;
    if (ok_out) *ok_out = sc->ev_ok;
    if (fail_out) *fail_out = sc->ev_fail;
    if (bytes_out) *bytes_out = sc->ev_bytes;
    if (err_out && err_cap > 0) snprintf(err_out, err_cap, "%s", sc->ev_error);
    sc_unlock(sc);
    return true;
}
