#include "filetools_model.h"
#include "winkit_common.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- Dynamic List Implementation ---------------- */

void filetools_lock_list_init(filetools_lock_list *list) {
    if (!list) return;
    list->items = NULL;
    list->count = 0;
    list->capacity = 0;
}

void filetools_lock_list_free(filetools_lock_list *list) {
    if (!list) return;
    free(list->items);
    list->items = NULL;
    list->count = 0;
    list->capacity = 0;
}

bool filetools_lock_list_push(filetools_lock_list *list, const filetools_lock_entry *item) {
    if (!list || !item) return false;
    if (list->count >= list->capacity) {
        size_t next_cap = list->capacity ? list->capacity * 2 : 32;
        filetools_lock_entry *grown = realloc(list->items, next_cap * sizeof *grown);
        if (!grown) return false;
        list->items = grown;
        list->capacity = next_cap;
    }
    list->items[list->count++] = *item;
    return true;
}

bool filetools_lock_list_copy(filetools_lock_list *dst, const filetools_lock_list *src) {
    if (!dst || !src) return false;
    dst->count = 0;
    if (src->count == 0) return true;
    if (dst->capacity < src->count) {
        filetools_lock_entry *grown = realloc(dst->items, src->count * sizeof *grown);
        if (!grown) return false;
        dst->items = grown;
        dst->capacity = src->count;
    }
    memcpy(dst->items, src->items, src->count * sizeof *src->items);
    dst->count = src->count;
    return true;
}

/* ---------------- Labels ---------------- */

const char *filetools_proc_type_label(filetools_proc_type type) {
    switch (type) {
    case FILETOOLS_PROC_APPLICATION: return "Application";
    case FILETOOLS_PROC_SERVICE:     return "Service";
    case FILETOOLS_PROC_EXPLORER:    return "Explorer";
    case FILETOOLS_PROC_CRITICAL:    return "Critical";
    default:                         return "Unknown";
    }
}

/* ---------------- Critical Process Guard ---------------- */

static const char *path_basename_c(const char *path) {
    if (!path) return "";
    const char *last_bs = strrchr(path, '\\');
    const char *last_fs = strrchr(path, '/');
    const char *sep = last_bs;
    if (last_fs && (!sep || last_fs > sep)) sep = last_fs;
    return sep ? (sep + 1) : path;
}

static bool matches_critical_proc_name(const char *name) {
    if (!name || !name[0]) return false;

    while (*name && isspace((unsigned char)*name)) ++name;
    size_t len = strlen(name);
    while (len > 0 && isspace((unsigned char)name[len - 1])) --len;
    if (len == 0 || len >= 128) return false;

    char clean[128];
    memcpy(clean, name, len);
    clean[len] = '\0';

    char stem[128];
    memcpy(stem, clean, len + 1);
    if (len > 4 && winkit_str_eq_ci(stem + len - 4, ".exe")) {
        stem[len - 4] = '\0';
    }

    static const char *const k_critical[] = {
        "system",
        "system idle process",
        "idle",
        "registry",
        "memory compression",
        "secure system",
        "ntoskrnl",
        "smss",
        "csrss",
        "wininit",
        "winlogon",
        "services",
        "lsass",
        "lsaiso",
        "lsm",
    };

    for (size_t i = 0; i < sizeof k_critical / sizeof k_critical[0]; ++i) {
        if (winkit_str_eq_ci(clean, k_critical[i]) ||
            winkit_str_eq_ci(stem, k_critical[i])) {
            return true;
        }
    }
    return false;
}

bool filetools_is_critical_process(uint32_t pid,
                                   uint32_t self_pid,
                                   const char *app_name,
                                   const char *image_path,
                                   filetools_proc_type proc_type) {
    if (pid == 0 || pid == 4) return true;
    if (self_pid != 0 && pid == self_pid) return true;
    if (proc_type == FILETOOLS_PROC_CRITICAL) return true;

    if (image_path && image_path[0]) {
        const char *base = path_basename_c(image_path);
        if (matches_critical_proc_name(base)) return true;
    }
    if (app_name && app_name[0]) {
        if (matches_critical_proc_name(app_name)) return true;
    }
    return false;
}

/* ---------------- Protected Path Guard ---------------- */

static void set_reason(char *out, size_t cap, const char *msg) {
    if (!out || cap == 0) return;
    snprintf(out, cap, "%s", msg ? msg : "");
}

static bool seg_eq_ci(const char *seg, size_t len, const char *lit) {
    size_t lit_len = strlen(lit);
    if (len != lit_len) return false;
    for (size_t i = 0; i < len; ++i) {
        if (tolower((unsigned char)seg[i]) != tolower((unsigned char)lit[i])) {
            return false;
        }
    }
    return true;
}

static bool normalize_local_abs_path(const char *path, char *norm, size_t norm_cap,
                                     char *reason_out, size_t reason_cap) {
    if (!path || !norm || norm_cap < 8) {
        set_reason(reason_out, reason_cap, "Path is empty.");
        return false;
    }

    const char *s = path;
    while (*s && isspace((unsigned char)*s)) ++s;
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) --len;
    if (len >= 2 && s[0] == '"' && s[len - 1] == '"') {
        ++s;
        len -= 2;
    }
    if (len == 0) {
        set_reason(reason_out, reason_cap, "Path is empty.");
        return false;
    }

    if (len >= 6 &&
        ((s[0] == '\\' && s[1] == '\\' && s[2] == '?' && s[3] == '\\') ||
         (s[0] == '\\' && s[1] == '?'  && s[2] == '?' && s[3] == '\\'))) {
        if (isalpha((unsigned char)s[4]) && s[5] == ':') {
            s += 4;
            len -= 4;
        } else {
            set_reason(reason_out, reason_cap, "Device or volume paths are not allowed.");
            return false;
        }
    }

    if (len >= 2 && ((s[0] == '\\' && s[1] == '\\') || (s[0] == '/' && s[1] == '/'))) {
        set_reason(reason_out, reason_cap, "Network (UNC) or device paths are not allowed.");
        return false;
    }

    if (len < 2 || !isalpha((unsigned char)s[0]) || s[1] != ':') {
        set_reason(reason_out, reason_cap, "Path must be an absolute local drive path (e.g. C:\\Folder).");
        return false;
    }
    if (len == 2) {
        norm[0] = (char)toupper((unsigned char)s[0]);
        norm[1] = ':';
        norm[2] = '\\';
        norm[3] = '\0';
        return true;
    }
    if (s[2] != '\\' && s[2] != '/') {
        set_reason(reason_out, reason_cap, "Drive-relative paths are not allowed.");
        return false;
    }

    if (len >= norm_cap) {
        set_reason(reason_out, reason_cap, "Path exceeds maximum supported length.");
        return false;
    }

    size_t out_len = 0;
    norm[out_len++] = (char)toupper((unsigned char)s[0]);
    norm[out_len++] = ':';
    norm[out_len++] = '\\';

    for (size_t i = 3; i < len; ++i) {
        char c = (s[i] == '/') ? '\\' : s[i];
        if (c == '\\' && out_len > 0 && norm[out_len - 1] == '\\') {
            continue;
        }
        if (out_len + 1 >= norm_cap) {
            set_reason(reason_out, reason_cap, "Path exceeds maximum supported length.");
            return false;
        }
        norm[out_len++] = c;
    }
    while (out_len > 3 && norm[out_len - 1] == '\\') {
        --out_len;
    }
    norm[out_len] = '\0';

    const char *p = norm + 3;
    while (*p) {
        const char *seg_start = p;
        while (*p && *p != '\\') ++p;
        size_t slen = (size_t)(p - seg_start);
        if ((slen == 1 && seg_start[0] == '.') ||
            (slen == 2 && seg_start[0] == '.' && seg_start[1] == '.')) {
            set_reason(reason_out, reason_cap, "Relative traversal segments (. or ..) are not allowed.");
            return false;
        }
        if (*p == '\\') ++p;
    }

    return true;
}

bool filetools_is_protected_path(const char *path, char *reason_out, size_t reason_cap) {
    set_reason(reason_out, reason_cap, "");

    char norm[FILETOOLS_PATH_MAX];
    if (!normalize_local_abs_path(path, norm, sizeof norm, reason_out, reason_cap)) {
        return true;
    }

    if (strlen(norm) <= 3) {
        set_reason(reason_out, reason_cap, "Drive root paths (e.g. C:\\) are protected.");
        return true;
    }

    const char *segs[32];
    size_t seg_lens[32];
    size_t seg_count = 0;

    const char *p = norm + 3;
    while (*p && seg_count < 32) {
        const char *start = p;
        while (*p && *p != '\\') ++p;
        segs[seg_count] = start;
        seg_lens[seg_count] = (size_t)(p - start);
        seg_count++;
        if (*p == '\\') ++p;
    }

    if (seg_count == 0) {
        set_reason(reason_out, reason_cap, "Drive root paths are protected.");
        return true;
    }

    static const char *const k_blocked_trees[] = {
        "Windows",
        "System Volume Information",
        "$Recycle.Bin",
        "Recovery",
        "Boot",
        "EFI",
        "MSOCache",
    };
    for (size_t i = 0; i < sizeof k_blocked_trees / sizeof k_blocked_trees[0]; ++i) {
        if (seg_eq_ci(segs[0], seg_lens[0], k_blocked_trees[i])) {
            set_reason(reason_out, reason_cap,
                       "Protected Windows OS system directory cannot be modified or deleted.");
            return true;
        }
    }

    if (seg_count == 1) {
        static const char *const k_blocked_roots[] = {
            "Users",
            "Program Files",
            "Program Files (x86)",
            "ProgramData",
            "pagefile.sys",
            "hiberfil.sys",
            "swapfile.sys",
            "bootmgr",
            "BOOTNXT",
            "DumpStack.log.tmp",
        };
        for (size_t i = 0; i < sizeof k_blocked_roots / sizeof k_blocked_roots[0]; ++i) {
            if (seg_eq_ci(segs[0], seg_lens[0], k_blocked_roots[i])) {
                set_reason(reason_out, reason_cap,
                           "System root folder or critical OS file is protected.");
                return true;
            }
        }
    }

    if (seg_count == 2 && seg_eq_ci(segs[0], seg_lens[0], "Users")) {
        set_reason(reason_out, reason_cap,
                   "User profile root folders (e.g. C:\\Users\\Name) are protected; select a subfolder instead.");
        return true;
    }

    if (seg_count >= 2) {
        if (seg_eq_ci(segs[0], seg_lens[0], "Program Files") ||
            seg_eq_ci(segs[0], seg_lens[0], "Program Files (x86)")) {
            static const char *const k_pf_protected[] = {
                "WindowsApps",
                "Windows Defender",
                "Windows NT",
                "Common Files",
            };
            for (size_t i = 0; i < sizeof k_pf_protected / sizeof k_pf_protected[0]; ++i) {
                if (seg_eq_ci(segs[1], seg_lens[1], k_pf_protected[i])) {
                    set_reason(reason_out, reason_cap,
                               "Protected Windows system program directory cannot be modified.");
                    return true;
                }
            }
        }
        if (seg_eq_ci(segs[0], seg_lens[0], "ProgramData") &&
            seg_eq_ci(segs[1], seg_lens[1], "Microsoft")) {
            set_reason(reason_out, reason_cap,
                       "Protected Windows ProgramData\\Microsoft directory cannot be modified.");
            return true;
        }
    }

    return false;
}
