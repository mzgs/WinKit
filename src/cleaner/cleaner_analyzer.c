#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0600
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include "cleaner_analyzer.h"
#include "cleaner_model.h"
#include "app_log.h"
#include "winkit_common.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    ANALYZER_MAX_DEPTH = 64,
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

/* ---------------- Safety guard for Recycle Bin deletion ---------------- */

bool cleaner_is_safe_recycle_path(const char *path) {
    if (!path || !path[0]) return false;

    /* Must be an absolute local drive path (no UNC, no relative). */
    if (!isalpha((unsigned char)path[0]) || path[1] != ':' ||
        (path[2] != '\\' && path[2] != '/')) {
        return false;
    }

    char norm[CLEANER_ANALYZER_PATH_MAX];
    size_t len = strlen(path);
    if (len >= sizeof norm) return false;
    for (size_t i = 0; i < len; ++i) {
        norm[i] = (path[i] == '/') ? '\\' : path[i];
    }
    norm[len] = '\0';
    while (len > 3 && norm[len - 1] == '\\') norm[--len] = '\0';
    if (len <= 3) return false; /* Drive root C:\ */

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
    if (seg_count == 0) return false;

    char s0[64] = { 0 }, s1[64] = { 0 }, s2[64] = { 0 }, s3[64] = { 0 };
    if (seg_count > 0 && seg_lens[0] < sizeof s0) {
        memcpy(s0, segs[0], seg_lens[0]);
        s0[seg_lens[0]] = '\0';
    }
    if (seg_count > 1 && seg_lens[1] < sizeof s1) {
        memcpy(s1, segs[1], seg_lens[1]);
        s1[seg_lens[1]] = '\0';
    }
    if (seg_count > 2 && seg_lens[2] < sizeof s2) {
        memcpy(s2, segs[2], seg_lens[2]);
        s2[seg_lens[2]] = '\0';
    }
    if (seg_count > 3 && seg_lens[3] < sizeof s3) {
        memcpy(s3, segs[3], seg_lens[3]);
        s3[seg_lens[3]] = '\0';
    }

    /* Block critical top-level roots and OS system files. */
    if (seg_count == 1) {
        if (winkit_str_eq_ci(s0, "Windows") ||
            winkit_str_eq_ci(s0, "Program Files") ||
            winkit_str_eq_ci(s0, "Program Files (x86)") ||
            winkit_str_eq_ci(s0, "ProgramData") ||
            winkit_str_eq_ci(s0, "Users") ||
            winkit_str_eq_ci(s0, "System Volume Information") ||
            winkit_str_eq_ci(s0, "$Recycle.Bin") ||
            winkit_str_eq_ci(s0, "Recovery") ||
            winkit_str_eq_ci(s0, "Boot") ||
            winkit_str_eq_ci(s0, "EFI") ||
            winkit_str_eq_ci(s0, "PerfLogs") ||
            winkit_str_eq_ci(s0, "pagefile.sys") ||
            winkit_str_eq_ci(s0, "hiberfil.sys") ||
            winkit_str_eq_ci(s0, "swapfile.sys") ||
            winkit_str_eq_ci(s0, "bootmgr") ||
            winkit_str_eq_ci(s0, "BOOTNXT")) {
            return false;
        }
    }

    /* Block system volume metadata / recycle bin trees completely. */
    if (winkit_str_eq_ci(s0, "System Volume Information") ||
        winkit_str_eq_ci(s0, "$Recycle.Bin") ||
        winkit_str_eq_ci(s0, "Recovery") ||
        winkit_str_eq_ci(s0, "Boot") ||
        winkit_str_eq_ci(s0, "EFI")) {
        return false;
    }

    /* Protect critical Windows OS directories & binaries. */
    if (winkit_str_eq_ci(s0, "Windows")) {
        if (seg_count == 1) return false;
        if (winkit_str_eq_ci(s1, "System32") ||
            winkit_str_eq_ci(s1, "SysWOW64") ||
            winkit_str_eq_ci(s1, "WinSxS") ||
            winkit_str_eq_ci(s1, "Boot") ||
            winkit_str_eq_ci(s1, "Fonts") ||
            winkit_str_eq_ci(s1, "INF") ||
            winkit_str_eq_ci(s1, "servicing") ||
            winkit_str_eq_ci(s1, "SystemApps") ||
            winkit_str_eq_ci(s1, "ImmersiveControlPanel") ||
            winkit_str_eq_ci(s1, "explorer.exe") ||
            winkit_str_eq_ci(s1, "regedit.exe")) {
            return false;
        }
    }

    /* Protect Program Files roots & direct WindowsApps. */
    if (winkit_str_eq_ci(s0, "Program Files") ||
        winkit_str_eq_ci(s0, "Program Files (x86)")) {
        if (seg_count <= 2 && winkit_str_eq_ci(s1, "WindowsApps")) return false;
        if (seg_count == 1) return false;
    }

    /* Protect user profile roots and standard shell folder roots (allow children inside them). */
    if (winkit_str_eq_ci(s0, "Users")) {
        if (seg_count <= 2) return false; /* C:\Users\<name> */
        if (seg_count == 3) {
            if (winkit_str_eq_ci(s2, "Desktop") ||
                winkit_str_eq_ci(s2, "Documents") ||
                winkit_str_eq_ci(s2, "Downloads") ||
                winkit_str_eq_ci(s2, "Pictures") ||
                winkit_str_eq_ci(s2, "Videos") ||
                winkit_str_eq_ci(s2, "Music") ||
                winkit_str_eq_ci(s2, "OneDrive") ||
                winkit_str_eq_ci(s2, "Favorites") ||
                winkit_str_eq_ci(s2, "Contacts") ||
                winkit_str_eq_ci(s2, "AppData")) {
                return false;
            }
        }
        if (seg_count == 4 && winkit_str_eq_ci(s2, "AppData")) {
            if (winkit_str_eq_ci(s3, "Local") ||
                winkit_str_eq_ci(s3, "Roaming") ||
                winkit_str_eq_ci(s3, "LocalLow")) {
                return false;
            }
        }
    }

    return true;
}

/* ---------------- Drive & Quick Folder enumeration ---------------- */

size_t cleaner_enumerate_drives(cleaner_drive_info *out, size_t cap) {
    if (!out || cap == 0) return 0;
    DWORD mask = GetLogicalDrives();
    size_t count = 0;

    for (int i = 0; i < 26 && count < cap; ++i) {
        if (!(mask & (1u << i))) continue;
        wchar_t wroot[4] = { (wchar_t)(L'A' + i), L':', L'\\', L'\0' };
        UINT dtype = GetDriveTypeW(wroot);
        if (dtype != DRIVE_FIXED && dtype != DRIVE_REMOVABLE) continue;

        ULARGE_INTEGER avail, total, total_free;
        if (!GetDiskFreeSpaceExW(wroot, &avail, &total, &total_free)) continue;
        if (total.QuadPart == 0) continue;

        cleaner_drive_info *d = &out[count++];
        memset(d, 0, sizeof *d);
        snprintf(d->root, sizeof d->root, "%c:\\", 'A' + i);
        d->total_bytes = total.QuadPart;
        d->free_bytes = total_free.QuadPart;
        d->used_bytes = total.QuadPart >= total_free.QuadPart
            ? total.QuadPart - total_free.QuadPart : 0;

        wchar_t vol_name[64] = { 0 };
        char vol_utf8[48] = { 0 };
        if (GetVolumeInformationW(wroot, vol_name, 64, NULL, NULL, NULL, NULL, 0) && vol_name[0]) {
            wide_to_utf8(vol_name, vol_utf8, sizeof vol_utf8);
        }
        if (vol_utf8[0]) {
            snprintf(d->label, sizeof d->label, "%s (%c:)", vol_utf8, 'A' + i);
        } else {
            snprintf(d->label, sizeof d->label, "%s (%c:)",
                     dtype == DRIVE_REMOVABLE ? "Removable" : "Local Disk", 'A' + i);
        }
    }
    return count;
}

bool cleaner_get_quick_folder(int kind, char *label_out, size_t label_cap,
                              char *path_out, size_t path_cap) {
    if (label_out && label_cap > 0) label_out[0] = '\0';
    if (path_out && path_cap > 0) path_out[0] = '\0';

    wchar_t wbuf[CLEANER_ANALYZER_PATH_MAX] = { 0 };
    char raw[CLEANER_ANALYZER_PATH_MAX] = { 0 };
    const char *label = NULL;

    switch (kind) {
    case 0: /* User Profile */
        label = "User Profile";
        if (GetEnvironmentVariableW(L"USERPROFILE", wbuf, CLEANER_ANALYZER_PATH_MAX) > 0) {
            wide_to_utf8(wbuf, raw, sizeof raw);
        }
        break;
    case 1: /* Downloads */
        label = "Downloads";
        if (GetEnvironmentVariableW(L"USERPROFILE", wbuf, CLEANER_ANALYZER_PATH_MAX) > 0) {
            char prof[CLEANER_ANALYZER_PATH_MAX] = { 0 };
            wide_to_utf8(wbuf, prof, sizeof prof);
            join_path_utf8(prof, "Downloads", raw, sizeof raw);
        }
        break;
    case 2: /* AppData */
        label = "AppData";
        if (GetEnvironmentVariableW(L"USERPROFILE", wbuf, CLEANER_ANALYZER_PATH_MAX) > 0) {
            char prof[CLEANER_ANALYZER_PATH_MAX] = { 0 };
            wide_to_utf8(wbuf, prof, sizeof prof);
            join_path_utf8(prof, "AppData", raw, sizeof raw);
        }
        break;
    case 3: /* Program Files */
        label = "Program Files";
        if (GetEnvironmentVariableW(L"ProgramFiles", wbuf, CLEANER_ANALYZER_PATH_MAX) > 0) {
            wide_to_utf8(wbuf, raw, sizeof raw);
        }
        break;
    case 4: /* Documents */
        label = "Documents";
        if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_PERSONAL, NULL, SHGFP_TYPE_CURRENT, wbuf)) && wbuf[0]) {
            wide_to_utf8(wbuf, raw, sizeof raw);
        } else if (GetEnvironmentVariableW(L"USERPROFILE", wbuf, CLEANER_ANALYZER_PATH_MAX) > 0) {
            char prof[CLEANER_ANALYZER_PATH_MAX] = { 0 };
            wide_to_utf8(wbuf, prof, sizeof prof);
            join_path_utf8(prof, "Documents", raw, sizeof raw);
        }
        break;
    case 5: /* Pictures */
        label = "Pictures";
        if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_MYPICTURES, NULL, SHGFP_TYPE_CURRENT, wbuf)) && wbuf[0]) {
            wide_to_utf8(wbuf, raw, sizeof raw);
        } else if (GetEnvironmentVariableW(L"USERPROFILE", wbuf, CLEANER_ANALYZER_PATH_MAX) > 0) {
            char prof[CLEANER_ANALYZER_PATH_MAX] = { 0 };
            wide_to_utf8(wbuf, prof, sizeof prof);
            join_path_utf8(prof, "Pictures", raw, sizeof raw);
        }
        break;
    case 6: /* Desktop */
        label = "Desktop";
        if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_DESKTOPDIRECTORY, NULL, SHGFP_TYPE_CURRENT, wbuf)) && wbuf[0]) {
            wide_to_utf8(wbuf, raw, sizeof raw);
        } else if (GetEnvironmentVariableW(L"USERPROFILE", wbuf, CLEANER_ANALYZER_PATH_MAX) > 0) {
            char prof[CLEANER_ANALYZER_PATH_MAX] = { 0 };
            wide_to_utf8(wbuf, prof, sizeof prof);
            join_path_utf8(prof, "Desktop", raw, sizeof raw);
        }
        break;
    default:
        return false;
    }

    char norm[CLEANER_ANALYZER_PATH_MAX];
    if (!raw[0] || !normalize_local_path(raw, norm, sizeof norm)) return false;

    wchar_t *wcheck = utf8_to_wide_alloc(norm);
    if (!wcheck) return false;
    DWORD attrs = GetFileAttributesW(wcheck);
    free(wcheck);
    if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY)) return false;

    if (label_out && label_cap > 0) snprintf(label_out, label_cap, "%s", label);
    if (path_out && path_cap > 0) snprintf(path_out, path_cap, "%s", norm);
    return true;
}

/* ---------------- Tree & Entry List lifecycle ---------------- */

void cleaner_disk_tree_init(cleaner_disk_tree *tree) {
    if (!tree) return;
    memset(tree, 0, sizeof *tree);
}

void cleaner_disk_tree_free(cleaner_disk_tree *tree) {
    if (!tree) return;
    free(tree->nodes);
    free(tree->names);
    memset(tree, 0, sizeof *tree);
}

void cleaner_analyzer_entry_list_init(cleaner_analyzer_entry_list *list) {
    if (!list) return;
    memset(list, 0, sizeof *list);
}

void cleaner_analyzer_entry_list_free(cleaner_analyzer_entry_list *list) {
    if (!list) return;
    free(list->items);
    memset(list, 0, sizeof *list);
}

static bool entry_list_push(cleaner_analyzer_entry_list *list, const cleaner_analyzer_entry *e) {
    if (!list || !e) return false;
    if (list->count >= list->cap) {
        size_t new_cap = list->cap ? list->cap * 2 : 32;
        cleaner_analyzer_entry *next = realloc(list->items, new_cap * sizeof *next);
        if (!next) return false;
        list->items = next;
        list->cap = new_cap;
    }
    list->items[list->count++] = *e;
    return true;
}

static int tree_add_node(cleaner_disk_tree *tree, int parent, const char *name) {
    if (!tree || !name) return -1;
    if (tree->node_count >= CLEANER_ANALYZER_MAX_NODES) {
        tree->truncated = true;
        return -1;
    }

    size_t nlen = strlen(name) + 1;
    if (tree->names_len + nlen > tree->names_cap) {
        size_t new_cap = tree->names_cap ? tree->names_cap * 2 : 16384;
        while (new_cap < tree->names_len + nlen) new_cap *= 2;
        char *next_names = realloc(tree->names, new_cap);
        if (!next_names) return -1;
        tree->names = next_names;
        tree->names_cap = new_cap;
    }
    uint32_t name_off = (uint32_t)tree->names_len;
    memcpy(tree->names + name_off, name, nlen);
    tree->names_len += nlen;

    if (tree->node_count >= tree->node_cap) {
        size_t new_cap = tree->node_cap ? tree->node_cap * 2 : 1024;
        if (new_cap > CLEANER_ANALYZER_MAX_NODES) new_cap = CLEANER_ANALYZER_MAX_NODES;
        cleaner_disk_node *next_nodes = realloc(tree->nodes, new_cap * sizeof *next_nodes);
        if (!next_nodes) return -1;
        tree->nodes = next_nodes;
        tree->node_cap = new_cap;
    }

    int idx = (int)tree->node_count++;
    cleaner_disk_node *n = &tree->nodes[idx];
    memset(n, 0, sizeof *n);
    n->parent = parent;
    n->first_child = -1;
    n->next_sibling = -1;
    n->name_off = name_off;

    if (parent >= 0 && (size_t)parent < tree->node_count) {
        n->next_sibling = tree->nodes[parent].first_child;
        tree->nodes[parent].first_child = idx;
    }
    return idx;
}

static void tree_record_large_file(cleaner_disk_tree *tree, const char *dir_utf8,
                                   const char *fname, uint64_t size) {
    if (!tree || size == 0) return;
    if (tree->top_file_count == CLEANER_ANALYZER_TOP_FILES &&
        size <= tree->top_files[CLEANER_ANALYZER_TOP_FILES - 1].size_bytes) {
        return;
    }

    size_t pos = tree->top_file_count;
    while (pos > 0 && tree->top_files[pos - 1].size_bytes < size) {
        if (pos < CLEANER_ANALYZER_TOP_FILES) {
            tree->top_files[pos] = tree->top_files[pos - 1];
        }
        pos--;
    }
    if (pos >= CLEANER_ANALYZER_TOP_FILES) return;

    cleaner_large_file *dst = &tree->top_files[pos];
    memset(dst, 0, sizeof *dst);
    dst->size_bytes = size;
    snprintf(dst->name, sizeof dst->name, "%s", fname);
    join_path_utf8(dir_utf8, fname, dst->path, sizeof dst->path);
    if (tree->top_file_count < CLEANER_ANALYZER_TOP_FILES) {
        tree->top_file_count++;
    }
}

bool cleaner_disk_tree_build_path(const cleaner_disk_tree *tree, int node_idx,
                                  char *out, size_t cap) {
    if (!tree || !out || cap == 0 || node_idx < 0 || (size_t)node_idx >= tree->node_count) {
        if (out && cap > 0) out[0] = '\0';
        return false;
    }
    if (node_idx == 0) {
        snprintf(out, cap, "%s", tree->root_path);
        return true;
    }

    int chain[ANALYZER_MAX_DEPTH + 4];
    int depth = 0;
    int cur = node_idx;
    while (cur > 0 && depth < (int)(sizeof chain / sizeof chain[0])) {
        chain[depth++] = cur;
        cur = tree->nodes[cur].parent;
    }

    size_t pos = (size_t)snprintf(out, cap, "%s", tree->root_path);
    if (pos >= cap) {
        out[cap - 1] = '\0';
        return false;
    }
    for (int i = depth - 1; i >= 0; --i) {
        const char *seg = tree->names + tree->nodes[chain[i]].name_off;
        bool has_slash = pos > 0 && (out[pos - 1] == '\\' || out[pos - 1] == '/');
        int added = snprintf(out + pos, cap - pos, "%s%s", has_slash ? "" : "\\", seg);
        if (added < 0 || pos + (size_t)added >= cap) {
            out[cap - 1] = '\0';
            return false;
        }
        pos += (size_t)added;
    }
    return true;
}

/* ---------------- Recursive scanner ---------------- */

typedef void (*scan_progress_cb)(const char *dir_utf8, uint64_t bytes,
                                 uint64_t files, uint64_t dirs, void *user);

typedef struct {
    cleaner_disk_tree *tree;
    bool *cancel_flag;
    scan_progress_cb on_progress;
    void *progress_user;
    uint64_t dirs_since_report;
} scan_ctx;

static void scan_dir_recursive(scan_ctx *ctx, int node_idx,
                               const wchar_t *dir_w, const char *dir_utf8, int depth) {
    if (depth > ANALYZER_MAX_DEPTH) return;
    if (ctx->cancel_flag && *ctx->cancel_flag) {
        ctx->tree->cancelled = true;
        return;
    }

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
    if (h == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();
        if (err == ERROR_ACCESS_DENIED) {
            ctx->tree->nodes[node_idx].access_denied = true;
            ctx->tree->denied_dirs++;
        }
        return;
    }

    uint64_t direct_bytes = 0;
    uint64_t direct_files = 0;
    uint64_t sub_bytes = 0;
    uint64_t sub_files = 0;
    uint64_t sub_dirs = 0;

    do {
        if (ctx->cancel_flag && *ctx->cancel_flag) {
            ctx->tree->cancelled = true;
            break;
        }
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;

        /* Skip junctions, symlinks, and mount points to prevent cycles and double counting. */
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;

        char name_utf8[260];
        wide_to_utf8(fd.cFileName, name_utf8, sizeof name_utf8);
        if (!name_utf8[0]) continue;

        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            int child_idx = tree_add_node(ctx->tree, node_idx, name_utf8);
            if (child_idx < 0) continue;

            size_t fn_len = wcslen(fd.cFileName);
            size_t cw_cap = wlen + fn_len + 4;
            wchar_t *child_w = malloc(cw_cap * sizeof(wchar_t));
            if (!child_w) continue;
            swprintf(child_w, cw_cap, L"%ls%ls%ls", dir_w, has_slash ? L"" : L"\\", fd.cFileName);

            char child_utf8[CLEANER_ANALYZER_PATH_MAX];
            join_path_utf8(dir_utf8, name_utf8, child_utf8, sizeof child_utf8);

            ctx->tree->total_dirs++;
            ctx->dirs_since_report++;
            if (ctx->on_progress && ctx->dirs_since_report >= 64) {
                ctx->dirs_since_report = 0;
                ctx->on_progress(child_utf8, ctx->tree->total_bytes,
                                 ctx->tree->total_files, ctx->tree->total_dirs,
                                 ctx->progress_user);
            }

            scan_dir_recursive(ctx, child_idx, child_w, child_utf8, depth + 1);
            free(child_w);

            const cleaner_disk_node *cn = &ctx->tree->nodes[child_idx];
            sub_bytes += cn->size_bytes;
            sub_files += cn->file_count;
            sub_dirs += 1 + cn->dir_count;
        } else {
            uint64_t fsz = ((uint64_t)fd.nFileSizeHigh << 32) | (uint64_t)fd.nFileSizeLow;
            direct_bytes += fsz;
            direct_files++;
            ctx->tree->total_bytes += fsz;
            ctx->tree->total_files++;
            tree_record_large_file(ctx->tree, dir_utf8, name_utf8, fsz);
        }
    } while (FindNextFileW(h, &fd));

    FindClose(h);

    cleaner_disk_node *cur = &ctx->tree->nodes[node_idx];
    cur->direct_bytes = direct_bytes;
    cur->direct_files = direct_files;
    cur->size_bytes = direct_bytes + sub_bytes;
    cur->file_count = direct_files + sub_files;
    cur->dir_count = sub_dirs;
}

static bool scan_internal(const char *root_path, bool *cancel_flag,
                          scan_progress_cb on_progress, void *progress_user,
                          cleaner_disk_tree *out) {
    if (!out || !root_path || !root_path[0]) return false;
    cleaner_disk_tree_free(out);
    cleaner_disk_tree_init(out);

    char norm[CLEANER_ANALYZER_PATH_MAX];
    if (!normalize_local_path(root_path, norm, sizeof norm)) return false;

    wchar_t *wroot = utf8_to_wide_alloc(norm);
    if (!wroot) return false;
    DWORD attrs = GetFileAttributesW(wroot);
    if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY)) {
        free(wroot);
        return false;
    }

    snprintf(out->root_path, sizeof out->root_path, "%s", norm);

    /* Root display name: either "C:\" or the folder basename. */
    const char *root_label = norm;
    if (strlen(norm) > 3) {
        const char *slash = strrchr(norm, '\\');
        if (slash && slash[1]) root_label = slash + 1;
    }

    int root_idx = tree_add_node(out, -1, root_label);
    if (root_idx != 0) {
        free(wroot);
        cleaner_disk_tree_free(out);
        return false;
    }

    scan_ctx ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.tree = out;
    ctx.cancel_flag = cancel_flag;
    ctx.on_progress = on_progress;
    ctx.progress_user = progress_user;

    scan_dir_recursive(&ctx, 0, wroot, norm, 0);
    free(wroot);
    return true;
}

bool cleaner_analyzer_scan_sync(const char *root_path, bool *cancel_flag,
                                cleaner_disk_tree *out) {
    return scan_internal(root_path, cancel_flag, NULL, NULL, out);
}

/* ---------------- Listing direct children (subdirs + direct files) ---------------- */

static void append_direct_files(const char *dir_utf8, uint64_t parent_bytes,
                                cleaner_analyzer_entry_list *entries_out) {
    wchar_t *wdir = utf8_to_wide_alloc(dir_utf8);
    if (!wdir) return;

    size_t wlen = wcslen(wdir);
    bool has_slash = wlen > 0 && (wdir[wlen - 1] == L'\\' || wdir[wlen - 1] == L'/');
    size_t pat_cap = wlen + 4;
    wchar_t *pat = malloc(pat_cap * sizeof(wchar_t));
    if (!pat) {
        free(wdir);
        return;
    }
    swprintf(pat, pat_cap, L"%ls%ls*", wdir, has_slash ? L"" : L"\\");
    free(wdir);

    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW(pat, FindExInfoBasic, &fd,
                                FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    free(pat);
    if (h == INVALID_HANDLE_VALUE) return;

    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;

        char fname[260];
        wide_to_utf8(fd.cFileName, fname, sizeof fname);
        if (!fname[0]) continue;

        uint64_t fsz = ((uint64_t)fd.nFileSizeHigh << 32) | (uint64_t)fd.nFileSizeLow;
        cleaner_analyzer_entry e;
        memset(&e, 0, sizeof e);
        snprintf(e.name, sizeof e.name, "%s", fname);
        join_path_utf8(dir_utf8, fname, e.full_path, sizeof e.full_path);
        e.tree_node_index = -1;
        e.size_bytes = fsz;
        e.file_count = 1;
        e.dir_count = 0;
        e.share_percent = parent_bytes > 0
            ? (float)((double)fsz * 100.0 / (double)parent_bytes) : 0.0f;
        e.is_dir = false;
        e.access_denied = false;
        e.can_recycle = cleaner_is_safe_recycle_path(e.full_path);
        if (!entry_list_push(entries_out, &e)) break;
    } while (FindNextFileW(h, &fd));

    FindClose(h);
}

bool cleaner_disk_tree_list_children(const cleaner_disk_tree *tree, int node_idx,
                                     cleaner_analyzer_entry_list *entries_out,
                                     cleaner_analyzer_node_info *node_info_out) {
    if (entries_out) entries_out->count = 0;
    if (node_info_out) memset(node_info_out, 0, sizeof *node_info_out);
    if (!tree || !tree->nodes || node_idx < 0 || (size_t)node_idx >= tree->node_count)
        return false;

    const cleaner_disk_node *cur = &tree->nodes[node_idx];
    char cur_path[CLEANER_ANALYZER_PATH_MAX];
    if (!cleaner_disk_tree_build_path(tree, node_idx, cur_path, sizeof cur_path))
        return false;

    if (node_info_out) {
        node_info_out->valid = true;
        node_info_out->node_index = node_idx;
        node_info_out->parent_index = cur->parent;
        snprintf(node_info_out->full_path, sizeof node_info_out->full_path, "%s", cur_path);
        snprintf(node_info_out->name, sizeof node_info_out->name, "%s", tree->names + cur->name_off);
        node_info_out->size_bytes = cur->size_bytes;
        node_info_out->file_count = cur->file_count;
        node_info_out->dir_count = cur->dir_count;
        node_info_out->direct_bytes = cur->direct_bytes;
        node_info_out->direct_files = cur->direct_files;
        node_info_out->access_denied = cur->access_denied;
    }

    if (!entries_out) return true;

    uint64_t denom = cur->size_bytes;
    for (int c = cur->first_child; c >= 0 && (size_t)c < tree->node_count;
         c = tree->nodes[c].next_sibling) {
        const cleaner_disk_node *cn = &tree->nodes[c];
        if (cn->deleted) continue;

        cleaner_analyzer_entry e;
        memset(&e, 0, sizeof e);
        const char *cname = tree->names + cn->name_off;
        snprintf(e.name, sizeof e.name, "%s", cname);
        join_path_utf8(cur_path, cname, e.full_path, sizeof e.full_path);
        e.tree_node_index = c;
        e.size_bytes = cn->size_bytes;
        e.file_count = cn->file_count;
        e.dir_count = cn->dir_count;
        e.share_percent = denom > 0
            ? (float)((double)cn->size_bytes * 100.0 / (double)denom) : 0.0f;
        e.is_dir = true;
        e.access_denied = cn->access_denied;
        e.can_recycle = cleaner_is_safe_recycle_path(e.full_path);
        if (!entry_list_push(entries_out, &e)) break;
    }

    append_direct_files(cur_path, denom, entries_out);
    return true;
}

/* ---------------- Explorer reveal & Recycle Bin ---------------- */

bool cleaner_analyzer_reveal_in_explorer(const char *path, bool is_dir) {
    if (!path || !path[0]) return false;
    wchar_t *wpath = utf8_to_wide_alloc(path);
    if (!wpath) return false;

    bool ok = false;
    if (is_dir) {
        HINSTANCE r = ShellExecuteW(NULL, L"open", wpath, NULL, NULL, SW_SHOWNORMAL);
        ok = ((INT_PTR)r > 32);
    } else {
        size_t cap = wcslen(wpath) + 32;
        wchar_t *params = malloc(cap * sizeof(wchar_t));
        if (params) {
            swprintf(params, cap, L"/select,\"%ls\"", wpath);
            HINSTANCE r = ShellExecuteW(NULL, L"open", L"explorer.exe", params, NULL, SW_SHOWNORMAL);
            ok = ((INT_PTR)r > 32);
            free(params);
        }
    }
    free(wpath);
    return ok;
}

bool cleaner_send_to_recycle_bin(const char *full_path, char *err_out, size_t err_cap) {
    if (err_out && err_cap > 0) err_out[0] = '\0';
    if (!cleaner_is_safe_recycle_path(full_path)) {
        if (err_out && err_cap > 0) {
            snprintf(err_out, err_cap, "Protected system or profile root cannot be deleted here.");
        }
        return false;
    }

    wchar_t *wpath = utf8_to_wide_alloc(full_path);
    if (!wpath) {
        if (err_out && err_cap > 0) snprintf(err_out, err_cap, "Invalid path encoding.");
        return false;
    }

    size_t wlen = wcslen(wpath);
    wchar_t *zz = calloc(wlen + 2, sizeof(wchar_t)); /* SHFileOperation requires double-NUL */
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
            snprintf(err_out, err_cap, "Could not move item to Recycle Bin (error %d; may be in use or require Admin).", res);
        }
        return false;
    }
    return true;
}

/* ---------------- Async Analyzer Service ---------------- */

struct cleaner_analyzer_service {
    CRITICAL_SECTION mu;
    bool shutdown;

    HANDLE ev_work;
    HANDLE th_worker;

    /* Pending request */
    bool scan_requested;
    char requested_root[CLEANER_ANALYZER_PATH_MAX];
    bool cancel_flag;

    /* Live scan progress */
    bool scan_busy;
    bool scan_loaded;
    uint64_t generation;
    char active_root[CLEANER_ANALYZER_PATH_MAX];
    char current_scan_path[CLEANER_ANALYZER_PATH_MAX];
    uint64_t progress_bytes;
    uint64_t progress_files;
    uint64_t progress_dirs;
    char error[160];

    /* Completed tree */
    cleaner_disk_tree tree;
};

static void lock_an(cleaner_analyzer_service *s) { EnterCriticalSection(&s->mu); }
static void unlock_an(cleaner_analyzer_service *s) { LeaveCriticalSection(&s->mu); }

static void on_worker_progress(const char *dir_utf8, uint64_t bytes,
                               uint64_t files, uint64_t dirs, void *user) {
    cleaner_analyzer_service *s = user;
    lock_an(s);
    s->progress_bytes = bytes;
    s->progress_files = files;
    s->progress_dirs = dirs;
    if (dir_utf8) {
        snprintf(s->current_scan_path, sizeof s->current_scan_path, "%s", dir_utf8);
    }
    unlock_an(s);
}

static DWORD WINAPI analyzer_worker_thread(LPVOID param) {
    cleaner_analyzer_service *s = param;
    for (;;) {
        WaitForSingleObject(s->ev_work, INFINITE);

        for (;;) {
            lock_an(s);
            if (s->shutdown) {
                unlock_an(s);
                return 0;
            }
            if (!s->scan_requested) {
                unlock_an(s);
                break;
            }

            char root[CLEANER_ANALYZER_PATH_MAX];
            snprintf(root, sizeof root, "%s", s->requested_root);
            s->scan_requested = false;
            s->scan_busy = true;
            s->cancel_flag = false;
            s->error[0] = '\0';
            snprintf(s->active_root, sizeof s->active_root, "%s", root);
            snprintf(s->current_scan_path, sizeof s->current_scan_path, "%s", root);
            s->progress_bytes = 0;
            s->progress_files = 0;
            s->progress_dirs = 0;
            unlock_an(s);

            cleaner_disk_tree next_tree;
            cleaner_disk_tree_init(&next_tree);
            bool ok = scan_internal(root, &s->cancel_flag, on_worker_progress, s, &next_tree);

            lock_an(s);
            if (ok) {
                cleaner_disk_tree_free(&s->tree);
                s->tree = next_tree;
                s->scan_loaded = true;
                s->progress_bytes = s->tree.total_bytes;
                s->progress_files = s->tree.total_files;
                s->progress_dirs = s->tree.total_dirs;
                s->error[0] = '\0';
            } else {
                cleaner_disk_tree_free(&next_tree);
                snprintf(s->error, sizeof s->error,
                         "Could not scan '%s' (folder missing or inaccessible).", root);
            }
            s->scan_busy = false;
            s->cancel_flag = false;
            s->current_scan_path[0] = '\0';
            s->generation++;
            unlock_an(s);

            if (ok) {
                char sz[32];
                cleaner_format_bytes(s->tree.total_bytes, sz, sizeof sz);
                app_log_info("Disk Analyzer: scanned %s (%s across %llu files, %llu folders%s)",
                             root, sz,
                             (unsigned long long)s->tree.total_files,
                             (unsigned long long)s->tree.total_dirs,
                             s->tree.cancelled ? ", cancelled" : "");
            }
        }
    }
}

cleaner_analyzer_service *cleaner_analyzer_service_create(void) {
    cleaner_analyzer_service *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    InitializeCriticalSection(&s->mu);
    cleaner_disk_tree_init(&s->tree);
    s->generation = 1;

    s->ev_work = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!s->ev_work) {
        DeleteCriticalSection(&s->mu);
        free(s);
        return NULL;
    }

    s->th_worker = CreateThread(NULL, 0, analyzer_worker_thread, s, 0, NULL);
    if (!s->th_worker) {
        CloseHandle(s->ev_work);
        DeleteCriticalSection(&s->mu);
        free(s);
        return NULL;
    }
    return s;
}

void cleaner_analyzer_service_destroy(cleaner_analyzer_service *svc) {
    if (!svc) return;
    lock_an(svc);
    svc->shutdown = true;
    svc->cancel_flag = true;
    unlock_an(svc);

    SetEvent(svc->ev_work);
    if (svc->th_worker) {
        WaitForSingleObject(svc->th_worker, 5000);
        CloseHandle(svc->th_worker);
    }
    if (svc->ev_work) CloseHandle(svc->ev_work);
    cleaner_disk_tree_free(&svc->tree);
    DeleteCriticalSection(&svc->mu);
    free(svc);
}

bool cleaner_analyzer_service_request_scan(cleaner_analyzer_service *svc, const char *root_path) {
    if (!svc || !root_path || !root_path[0]) return false;
    char norm[CLEANER_ANALYZER_PATH_MAX];
    if (!normalize_local_path(root_path, norm, sizeof norm)) return false;

    lock_an(svc);
    snprintf(svc->requested_root, sizeof svc->requested_root, "%s", norm);
    svc->scan_requested = true;
    if (svc->scan_busy) svc->cancel_flag = true; /* Cancel in-flight scan to switch immediately */
    unlock_an(svc);
    SetEvent(svc->ev_work);
    return true;
}

void cleaner_analyzer_service_cancel(cleaner_analyzer_service *svc) {
    if (!svc) return;
    lock_an(svc);
    svc->cancel_flag = true;
    svc->scan_requested = false;
    unlock_an(svc);
}

void cleaner_analyzer_service_get_status(cleaner_analyzer_service *svc,
                                         cleaner_analyzer_status *out) {
    if (!svc || !out) return;
    memset(out, 0, sizeof *out);
    lock_an(svc);
    out->scan_busy = svc->scan_busy || svc->scan_requested;
    out->scan_loaded = svc->scan_loaded;
    out->cancel_requested = svc->cancel_flag;
    out->cancelled = svc->tree.cancelled;
    out->truncated = svc->tree.truncated;
    out->generation = svc->generation;
    snprintf(out->root_path, sizeof out->root_path, "%s",
             svc->scan_busy ? svc->active_root : svc->tree.root_path);
    snprintf(out->current_scan_path, sizeof out->current_scan_path, "%s", svc->current_scan_path);
    out->scanned_bytes = svc->scan_busy ? svc->progress_bytes : svc->tree.total_bytes;
    out->scanned_files = svc->scan_busy ? svc->progress_files : svc->tree.total_files;
    out->scanned_dirs = svc->scan_busy ? svc->progress_dirs : svc->tree.total_dirs;
    out->denied_dirs = svc->tree.denied_dirs;
    snprintf(out->error, sizeof out->error, "%s", svc->error);
    unlock_an(svc);
}

bool cleaner_analyzer_service_is_busy(cleaner_analyzer_service *svc) {
    if (!svc) return false;
    lock_an(svc);
    bool busy = svc->scan_busy || svc->scan_requested;
    unlock_an(svc);
    return busy;
}

bool cleaner_analyzer_service_copy_children(cleaner_analyzer_service *svc, int node_idx,
                                            cleaner_analyzer_entry_list *entries_out,
                                            cleaner_analyzer_node_info *node_info_out) {
    if (!svc) return false;
    char dir_path[CLEANER_ANALYZER_PATH_MAX] = { 0 };
    uint64_t denom = 0;

    lock_an(svc);
    if (!svc->scan_loaded || !svc->tree.nodes || node_idx < 0 ||
        (size_t)node_idx >= svc->tree.node_count) {
        unlock_an(svc);
        if (entries_out) entries_out->count = 0;
        if (node_info_out) memset(node_info_out, 0, sizeof *node_info_out);
        return false;
    }

    const cleaner_disk_node *cur = &svc->tree.nodes[node_idx];
    if (!cleaner_disk_tree_build_path(&svc->tree, node_idx, dir_path, sizeof dir_path)) {
        unlock_an(svc);
        return false;
    }
    denom = cur->size_bytes;

    if (node_info_out) {
        memset(node_info_out, 0, sizeof *node_info_out);
        node_info_out->valid = true;
        node_info_out->node_index = node_idx;
        node_info_out->parent_index = cur->parent;
        snprintf(node_info_out->full_path, sizeof node_info_out->full_path, "%s", dir_path);
        snprintf(node_info_out->name, sizeof node_info_out->name, "%s",
                 svc->tree.names + cur->name_off);
        node_info_out->size_bytes = cur->size_bytes;
        node_info_out->file_count = cur->file_count;
        node_info_out->dir_count = cur->dir_count;
        node_info_out->direct_bytes = cur->direct_bytes;
        node_info_out->direct_files = cur->direct_files;
        node_info_out->access_denied = cur->access_denied;
    }

    if (entries_out) {
        entries_out->count = 0;
        for (int c = cur->first_child; c >= 0 && (size_t)c < svc->tree.node_count;
             c = svc->tree.nodes[c].next_sibling) {
            const cleaner_disk_node *cn = &svc->tree.nodes[c];
            if (cn->deleted) continue;

            cleaner_analyzer_entry e;
            memset(&e, 0, sizeof e);
            const char *cname = svc->tree.names + cn->name_off;
            snprintf(e.name, sizeof e.name, "%s", cname);
            join_path_utf8(dir_path, cname, e.full_path, sizeof e.full_path);
            e.tree_node_index = c;
            e.size_bytes = cn->size_bytes;
            e.file_count = cn->file_count;
            e.dir_count = cn->dir_count;
            e.share_percent = denom > 0
                ? (float)((double)cn->size_bytes * 100.0 / (double)denom) : 0.0f;
            e.is_dir = true;
            e.access_denied = cn->access_denied;
            e.can_recycle = cleaner_is_safe_recycle_path(e.full_path);
            if (!entry_list_push(entries_out, &e)) break;
        }
    }
    unlock_an(svc);

    /* Append direct files outside lock so UI thread never blocks the worker. */
    if (entries_out && dir_path[0]) {
        append_direct_files(dir_path, denom, entries_out);
    }
    return true;
}

bool cleaner_analyzer_service_get_breadcrumbs(cleaner_analyzer_service *svc, int node_idx,
                                              cleaner_analyzer_breadcrumbs *out) {
    if (!out) return false;
    memset(out, 0, sizeof *out);
    if (!svc) return false;

    lock_an(svc);
    if (!svc->scan_loaded || !svc->tree.nodes || node_idx < 0 ||
        (size_t)node_idx >= svc->tree.node_count) {
        unlock_an(svc);
        return false;
    }

    int chain[CLEANER_ANALYZER_MAX_BREADCRUMBS];
    size_t count = 0;
    int cur = node_idx;
    while (cur >= 0 && (size_t)cur < svc->tree.node_count &&
           count < CLEANER_ANALYZER_MAX_BREADCRUMBS) {
        chain[count++] = cur;
        cur = svc->tree.nodes[cur].parent;
    }

    for (size_t i = 0; i < count; ++i) {
        int idx = chain[count - 1 - i];
        out->node_indices[i] = idx;
        if (idx == 0) {
            snprintf(out->labels[i], sizeof out->labels[i], "%s", svc->tree.root_path);
        } else {
            snprintf(out->labels[i], sizeof out->labels[i], "%s",
                     svc->tree.names + svc->tree.nodes[idx].name_off);
        }
    }
    out->count = count;
    unlock_an(svc);
    return count > 0;
}

size_t cleaner_analyzer_service_copy_top_files(cleaner_analyzer_service *svc,
                                               cleaner_large_file *out, size_t cap) {
    if (!svc || !out || cap == 0) return 0;
    lock_an(svc);
    size_t n = svc->tree.top_file_count < cap ? svc->tree.top_file_count : cap;
    if (n > 0) memcpy(out, svc->tree.top_files, n * sizeof(cleaner_large_file));
    unlock_an(svc);
    return n;
}

int cleaner_analyzer_service_find_path(cleaner_analyzer_service *svc, const char *path) {
    if (!svc || !path || !path[0]) return -1;
    char norm[CLEANER_ANALYZER_PATH_MAX];
    if (!normalize_local_path(path, norm, sizeof norm)) return -1;

    lock_an(svc);
    if (!svc->scan_loaded || !svc->tree.nodes || !svc->tree.root_path[0]) {
        unlock_an(svc);
        return -1;
    }

    size_t rlen = strlen(svc->tree.root_path);
    if (!winkit_str_starts_with_ci(norm, svc->tree.root_path)) {
        unlock_an(svc);
        return -1;
    }
    if (norm[rlen] == '\0') {
        unlock_an(svc);
        return 0;
    }

    const char *rel = norm + rlen;
    if (*rel == '\\') ++rel;
    else if (rlen > 0 && svc->tree.root_path[rlen - 1] != '\\') {
        /* Prefix matched mid-segment (e.g. C:\Temp vs C:\Temp2). */
        unlock_an(svc);
        return -1;
    }

    int cur = 0;
    while (*rel) {
        const char *start = rel;
        while (*rel && *rel != '\\') ++rel;
        size_t slen = (size_t)(rel - start);
        if (*rel == '\\') ++rel;
        if (slen == 0) continue;

        char seg[260];
        if (slen >= sizeof seg) {
            unlock_an(svc);
            return -1;
        }
        memcpy(seg, start, slen);
        seg[slen] = '\0';

        int found = -1;
        for (int c = svc->tree.nodes[cur].first_child;
             c >= 0 && (size_t)c < svc->tree.node_count;
             c = svc->tree.nodes[c].next_sibling) {
            if (svc->tree.nodes[c].deleted) continue;
            if (winkit_str_eq_ci(svc->tree.names + svc->tree.nodes[c].name_off, seg)) {
                found = c;
                break;
            }
        }
        if (found < 0) {
            unlock_an(svc);
            return -1;
        }
        cur = found;
    }

    unlock_an(svc);
    return cur;
}

bool cleaner_analyzer_service_recycle(cleaner_analyzer_service *svc,
                                      const char *full_path,
                                      int tree_node_index,
                                      int parent_node_index,
                                      uint64_t known_size_bytes,
                                      char *err_out, size_t err_cap) {
    if (!svc || !full_path || !full_path[0]) return false;
    if (!cleaner_send_to_recycle_bin(full_path, err_out, err_cap)) return false;

    lock_an(svc);
    if (svc->scan_loaded && svc->tree.nodes) {
        uint64_t sub_bytes = known_size_bytes;
        uint64_t sub_files = 1;
        uint64_t sub_dirs = 0;
        int walk = parent_node_index;

        if (tree_node_index > 0 && (size_t)tree_node_index < svc->tree.node_count) {
            cleaner_disk_node *dn = &svc->tree.nodes[tree_node_index];
            dn->deleted = true;
            sub_bytes = dn->size_bytes;
            sub_files = dn->file_count;
            sub_dirs = 1 + dn->dir_count;
            walk = dn->parent;
        } else if (parent_node_index >= 0 && (size_t)parent_node_index < svc->tree.node_count) {
            cleaner_disk_node *pn = &svc->tree.nodes[parent_node_index];
            pn->direct_bytes = pn->direct_bytes >= sub_bytes ? pn->direct_bytes - sub_bytes : 0;
            pn->direct_files = pn->direct_files > 0 ? pn->direct_files - 1 : 0;
        }

        while (walk >= 0 && (size_t)walk < svc->tree.node_count) {
            cleaner_disk_node *anc = &svc->tree.nodes[walk];
            anc->size_bytes = anc->size_bytes >= sub_bytes ? anc->size_bytes - sub_bytes : 0;
            anc->file_count = anc->file_count >= sub_files ? anc->file_count - sub_files : 0;
            anc->dir_count = anc->dir_count >= sub_dirs ? anc->dir_count - sub_dirs : 0;
            walk = anc->parent;
        }
        svc->tree.total_bytes = svc->tree.total_bytes >= sub_bytes ? svc->tree.total_bytes - sub_bytes : 0;
        svc->tree.total_files = svc->tree.total_files >= sub_files ? svc->tree.total_files - sub_files : 0;
        svc->tree.total_dirs = svc->tree.total_dirs >= sub_dirs ? svc->tree.total_dirs - sub_dirs : 0;

        /* Remove from top_files list if present */
        for (size_t i = 0; i < svc->tree.top_file_count; ++i) {
            if (winkit_str_eq_ci(svc->tree.top_files[i].path, full_path) ||
                (tree_node_index > 0 && winkit_str_starts_with_ci(svc->tree.top_files[i].path, full_path))) {
                for (size_t j = i + 1; j < svc->tree.top_file_count; ++j) {
                    svc->tree.top_files[j - 1] = svc->tree.top_files[j];
                }
                svc->tree.top_file_count--;
                --i;
            }
        }
        svc->generation++;
    }
    unlock_an(svc);
    return true;
}
