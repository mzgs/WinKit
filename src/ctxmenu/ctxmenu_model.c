#include "ctxmenu_model.h"
#include "winkit_common.h"
#include <yyjson.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- Dynamic List Implementation ---------------- */

#define DEFINE_CTXMENU_LIST_OPS(ITEM_T, LIST_T) \
void LIST_T##_init(LIST_T *list) { \
    if (!list) return; \
    list->items = NULL; \
    list->count = 0; \
    list->capacity = 0; \
} \
void LIST_T##_free(LIST_T *list) { \
    if (!list) return; \
    free(list->items); \
    list->items = NULL; \
    list->count = 0; \
    list->capacity = 0; \
} \
bool LIST_T##_push(LIST_T *list, const ITEM_T *item) { \
    if (!list || !item) return false; \
    if (list->count >= list->capacity) { \
        size_t next = list->capacity ? list->capacity * 2 : 32; \
        ITEM_T *grown = realloc(list->items, next * sizeof(ITEM_T)); \
        if (!grown) return false; \
        list->items = grown; \
        list->capacity = next; \
    } \
    list->items[list->count++] = *item; \
    return true; \
} \
bool LIST_T##_copy(LIST_T *dst, const LIST_T *src) { \
    if (!dst || !src) return false; \
    if (src->count == 0) { \
        dst->count = 0; \
        return true; \
    } \
    if (dst->capacity < src->count) { \
        ITEM_T *grown = realloc(dst->items, src->count * sizeof(ITEM_T)); \
        if (!grown) return false; \
        dst->items = grown; \
        dst->capacity = src->count; \
    } \
    memcpy(dst->items, src->items, src->count * sizeof(ITEM_T)); \
    dst->count = src->count; \
    return true; \
}

DEFINE_CTXMENU_LIST_OPS(ctxmenu_verb_item, ctxmenu_verb_list)
DEFINE_CTXMENU_LIST_OPS(ctxmenu_subitem, ctxmenu_subitem_list)
DEFINE_CTXMENU_LIST_OPS(ctxmenu_ext_item, ctxmenu_ext_list)
DEFINE_CTXMENU_LIST_OPS(ctxmenu_sendto_item, ctxmenu_sendto_list)
DEFINE_CTXMENU_LIST_OPS(ctxmenu_shellnew_item, ctxmenu_shellnew_list)

/* ---------------- Labels & Target Metadata ---------------- */

const char *ctxmenu_target_label(ctxmenu_target target) {
    switch (target) {
    case CTXMENU_TARGET_FILES:          return "All Files (*)";
    case CTXMENU_TARGET_ALL_FS:         return "Files & Folders";
    case CTXMENU_TARGET_FOLDER:         return "Folders (Directory)";
    case CTXMENU_TARGET_FOLDER_BG:      return "Folder Background";
    case CTXMENU_TARGET_DESKTOP_BG:     return "Desktop Background";
    case CTXMENU_TARGET_DRIVE:          return "Drives";
    case CTXMENU_TARGET_VIRTUAL_FOLDER: return "All Folders (Virtual)";
    case CTXMENU_TARGET_SHORTCUT:       return "Shortcuts (.lnk)";
    default:                            return "Unknown";
    }
}

const char *ctxmenu_target_short_label(ctxmenu_target target) {
    switch (target) {
    case CTXMENU_TARGET_FILES:          return "Files";
    case CTXMENU_TARGET_ALL_FS:         return "Files & Folders";
    case CTXMENU_TARGET_FOLDER:         return "Folders";
    case CTXMENU_TARGET_FOLDER_BG:      return "Folder BG";
    case CTXMENU_TARGET_DESKTOP_BG:     return "Desktop BG";
    case CTXMENU_TARGET_DRIVE:          return "Drives";
    case CTXMENU_TARGET_VIRTUAL_FOLDER: return "All Folders";
    case CTXMENU_TARGET_SHORTCUT:       return "Shortcuts";
    default:                            return "Other";
    }
}

const char *ctxmenu_target_reg_prefix(ctxmenu_target target) {
    switch (target) {
    case CTXMENU_TARGET_FILES:          return "*";
    case CTXMENU_TARGET_ALL_FS:         return "AllFilesystemObjects";
    case CTXMENU_TARGET_FOLDER:         return "Directory";
    case CTXMENU_TARGET_FOLDER_BG:      return "Directory\\Background";
    case CTXMENU_TARGET_DESKTOP_BG:     return "DesktopBackground";
    case CTXMENU_TARGET_DRIVE:          return "Drive";
    case CTXMENU_TARGET_VIRTUAL_FOLDER: return "Folder";
    case CTXMENU_TARGET_SHORTCUT:       return "lnkfile";
    default:                            return "*";
    }
}

const char *ctxmenu_target_default_arg(ctxmenu_target target) {
    switch (target) {
    case CTXMENU_TARGET_FOLDER_BG:
    case CTXMENU_TARGET_DESKTOP_BG:
        return "\"%V\"";
    default:
        return "\"%1\"";
    }
}

const char *ctxmenu_hive_label(ctxmenu_hive hive) {
    return hive == CTXMENU_HIVE_HKLM ? "HKLM" : "HKCU";
}

const char *ctxmenu_ext_kind_label(ctxmenu_ext_kind kind) {
    switch (kind) {
    case CTXMENU_EXT_CLASSIC_COM:    return "Classic COM";
    case CTXMENU_EXT_WIN11_PACKAGED: return "Win11 Packaged";
    case CTXMENU_EXT_BLOCKED_ONLY:   return "Blocked Policy";
    default:                         return "Extension";
    }
}

void ctxmenu_format_targets_mask(uint32_t mask, const char *custom_types, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    size_t pos = 0;

    for (int i = 0; i < CTXMENU_TARGET_COUNT; ++i) {
        if (!(mask & (1u << i))) continue;
        const char *lbl = ctxmenu_target_short_label((ctxmenu_target)i);
        int n = snprintf(out + pos, cap - pos, "%s%s", pos > 0 ? ", " : "", lbl);
        if (n > 0) {
            size_t add = (size_t)n;
            pos = (pos + add < cap) ? (pos + add) : (cap - 1);
        }
    }
    if (custom_types && custom_types[0]) {
        int n = snprintf(out + pos, cap - pos, "%s%s", pos > 0 ? ", " : "", custom_types);
        if (n > 0) {
            size_t add = (size_t)n;
            pos = (pos + add < cap) ? (pos + add) : (cap - 1);
        }
    }
    if (!out[0]) {
        snprintf(out, cap, "System / Policy");
    }
}

/* ---------------- Mnemonic & CLSID Normalization ---------------- */

void ctxmenu_strip_mnemonic(const char *src, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!src) return;

    size_t w = 0;
    for (const char *p = src; *p && w + 1 < cap; ++p) {
        if (*p == '&') {
            if (p[1] == '&') {
                out[w++] = '&';
                ++p;
            }
            /* Single '&' is an accelerator prefix — drop it */
            continue;
        }
        out[w++] = *p;
    }
    out[w] = '\0';

    /* Trim leading/trailing whitespace */
    char *s = out;
    while (*s && isspace((unsigned char)*s)) ++s;
    if (s != out) memmove(out, s, strlen(s) + 1);
    size_t len = strlen(out);
    while (len > 0 && isspace((unsigned char)out[len - 1])) out[--len] = '\0';
}

bool ctxmenu_normalize_clsid(const char *raw, char *out, size_t cap, bool *was_dashed_out) {
    if (was_dashed_out) *was_dashed_out = false;
    if (!raw || !out || cap < 39) return false;
    out[0] = '\0';

    const char *p = raw;
    while (*p && isspace((unsigned char)*p)) ++p;

    bool dashed = false;
    if (*p == '-') {
        dashed = true;
        ++p;
        while (*p && isspace((unsigned char)*p)) ++p;
    }

    bool braced = false;
    if (*p == '{') {
        braced = true;
        ++p;
    }

    /* Validate canonical 8-4-4-4-12 UUID layout (36 chars) */
    char body[37];
    for (int i = 0; i < 36; ++i) {
        char c = p[i];
        if (!c) return false;
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (c != '-') return false;
            body[i] = '-';
        } else {
            if (!isxdigit((unsigned char)c)) return false;
            body[i] = (char)toupper((unsigned char)c);
        }
    }
    body[36] = '\0';
    p += 36;

    if (braced) {
        if (*p != '}') return false;
        ++p;
    }
    while (*p && isspace((unsigned char)*p)) ++p;
    if (*p != '\0') return false;

    snprintf(out, cap, "{%s}", body);
    if (was_dashed_out) *was_dashed_out = dashed;
    return true;
}

/* ---------------- Well-Known Shell Extension Catalog ---------------- */

typedef struct {
    const char *clsid;
    const char *name;
    const char *publisher;
    const char *description;
    bool core_shell;
} known_clsid_entry;

static const known_clsid_entry k_known_clsids[] = {
    { "{CB3B0003-8088-4EDE-8769-8B354AB2FF8C}", "Ask Copilot", "Microsoft Corporation",
      "Windows 11 Copilot context menu entry.", false },
    { "{7AD84985-87B4-4A16-BE58-8B72A5B390F7}", "Cast to Device (Play To)", "Microsoft Corporation",
      "Streams media files to DLNA / Miracast devices on the network.", false },
    { "{F81E9010-6EA4-11CE-A7FF-00AA003CA9F6}", "Give access to (Sharing)", "Microsoft Corporation",
      "Classic network folder and file sharing submenu.", false },
    { "{596AB062-B4D2-4215-9F74-E9109B0A8153}", "Restore previous versions", "Microsoft Corporation",
      "Shadow Copy / File History previous versions shell handler.", false },
    { "{E2BF9676-5F8F-435C-97EB-11607A5BEDF7}", "Share (Modern Sharing)", "Microsoft Corporation",
      "Windows 10/11 modern Share flyout menu item.", false },
    { "{9F156763-7844-4DC4-B2B1-901F640F5155}", "Open in Terminal", "Microsoft Corporation",
      "Windows Terminal right-click menu for folders and directory backgrounds.", false },
    { "{7BA4C740-9E81-11CF-99D3-00AA004AE837}", "Send to", "Microsoft Corporation",
      "Built-in Send to submenu handler.", true },
    { "{09799AFB-AD67-11D1-ABCD-00C04FC30936}", "Open With", "Microsoft Corporation",
      "Built-in Open with application chooser submenu.", true },
    { "{D969A300-E7FF-11D0-A93B-00A0C90F2719}", "New (Context Submenu)", "Microsoft Corporation",
      "Built-in New folder / file creation submenu.", true },
    { "{A470F8CF-A1E8-4F65-8335-227475AA5C46}", "Encrypt / Decrypt (EFS)", "Microsoft Corporation",
      "Encrypting File System context menu item.", false },
    { "{09A47860-11B0-4DA5-AFA5-26D86198A780}", "Scan with Microsoft Defender", "Microsoft Corporation",
      "On-demand Microsoft Defender Antivirus scan action.", false },
    { "{90AA3A4E-1CBA-4233-B8BB-535773D48449}", "Pin to Taskbar", "Microsoft Corporation",
      "Pin applications and shortcuts to the Windows Taskbar.", false },
    { "{A2A9545D-A0C2-42B4-9708-A0B2BADD77C8}", "Pin to Start", "Microsoft Corporation",
      "Pin items to the Windows Start menu.", false },
    { "{470C0EBD-5D73-4D58-9CED-E91E22E23282}", "Pin to Start (Modern)", "Microsoft Corporation",
      "Windows 11 Start menu pinning handler.", false },
    { "{CA6CC9F1-867A-481E-951E-A28C5E4F01EA}", "Edit in Notepad", "Microsoft Corporation",
      "Windows 11 packaged Notepad right-click entry.", false },
    { "{2430F218-B743-4FD6-97BF-5C76541B4EC9}", "Edit with Paint", "Microsoft Corporation",
      "Windows 11 packaged Paint right-click entry for images.", false },
    { "{BFE0E2A4-C70C-4AD7-AC3D-10D1ECEBB5B4}", "Edit with Photos", "Microsoft Corporation",
      "Windows 11 Photos right-click entry for images.", false },
    { "{8AB635F8-9A67-4698-AB99-784AD929F3B4}", "Edit with Clipchamp", "Microsoft Corporation",
      "Windows 11 Clipchamp video editor context menu entry.", false },
    { "{CB3D0F55-BC2C-4C1A-85ED-23ED75B5106B}", "OneDrive", "Microsoft Corporation",
      "Microsoft OneDrive sync and sharing menu items.", false },
    { "{E6950302-61F0-48A3-90DB-3E1700915295}", "Work Folders", "Microsoft Corporation",
      "Windows Work Folders enterprise sync context menu handler.", false },
    { "{F3D06E7C-1E45-4A26-847E-F9FCDEE59BE0}", "Include in library", "Microsoft Corporation",
      "Adds folders to Windows Explorer Libraries.", false },
    { "{02CA794D-94C7-44C4-8418-502B3256B7C6}", "PowerRename", "Microsoft Corporation",
      "Microsoft PowerToys bulk file rename extension.", false },
    { "{51B4D7E5-7568-4234-B4BB-47FB3C016A69}", "Image Resizer", "Microsoft Corporation",
      "Microsoft PowerToys Image Resizer shell extension.", false },
    { "{84D68575-E186-46AD-B0CB-BAEB45EE29C0}", "File Locksmith", "Microsoft Corporation",
      "Microsoft PowerToys File Locksmith handler.", false },
    { "{23170F69-40C1-278A-1000-000100020000}", "7-Zip", "Igor Pavlov",
      "7-Zip archive extraction and compression menu.", false },
    { "{B41DB860-64E4-11D2-9906-E49FADC173CA}", "WinRAR", "win.rar GmbH",
      "WinRAR archive extraction and compression menu.", false },
    { "{B41DB860-8EE4-11D2-9906-E49FADC173CA}", "WinRAR (32-bit)", "win.rar GmbH",
      "WinRAR 32-bit archive shell extension.", false },
    { "{7765BB70-6162-11D5-8810-000102A968DE}", "NVIDIA Control Panel", "NVIDIA Corporation",
      "NVIDIA desktop background display settings menu.", false },
    { "{1D27F844-3A1F-4410-85AC-14651078412D}", "WinDbg / Debug", "Microsoft Corporation",
      "Windows debugging shell handler.", false },
};

bool ctxmenu_lookup_known_clsid(const char *clsid, const char **name_out,
                                const char **publisher_out, const char **desc_out,
                                bool *core_shell_out) {
    if (!clsid || !clsid[0]) return false;
    for (size_t i = 0; i < sizeof k_known_clsids / sizeof k_known_clsids[0]; ++i) {
        if (winkit_str_eq_ci(k_known_clsids[i].clsid, clsid)) {
            if (name_out) *name_out = k_known_clsids[i].name;
            if (publisher_out) *publisher_out = k_known_clsids[i].publisher;
            if (desc_out) *desc_out = k_known_clsids[i].description;
            if (core_shell_out) *core_shell_out = k_known_clsids[i].core_shell;
            return true;
        }
    }
    return false;
}

/* ---------------- Safety Guards & Validators ---------------- */

bool ctxmenu_is_protected_verb(const char *verb_key) {
    if (!verb_key || !verb_key[0]) return false;
    static const char *const protected_verbs[] = {
        "open", "opennewprocess", "opennewwindow", "opennewtab",
        "explore", "find", "properties", "edit", "print", "printto",
        "runas", "runasuser", "delete", "rename", "cut", "copy", "paste",
        "preview", "play", "pintohome", "cmd", "powershell",
    };
    for (size_t i = 0; i < sizeof protected_verbs / sizeof protected_verbs[0]; ++i) {
        if (winkit_str_eq_ci(verb_key, protected_verbs[i])) return true;
    }
    return false;
}

bool ctxmenu_is_protected_shellnew_ext(const char *ext) {
    if (!ext || !ext[0]) return false;
    return winkit_str_eq_ci(ext, ".lnk") || winkit_str_eq_ci(ext, ".library-ms");
}

bool ctxmenu_is_builtin_sendto(const char *file_name) {
    if (!file_name || !file_name[0]) return false;
    if (winkit_str_ends_with_ci(file_name, ".DeskLink") ||
        winkit_str_ends_with_ci(file_name, ".MAPIMail") ||
        winkit_str_ends_with_ci(file_name, ".ZFSendToTarget") ||
        winkit_str_ends_with_ci(file_name, ".mydocs")) {
        return true;
    }
    if (winkit_str_eq_ci(file_name, "Bluetooth File Transfer.lnk") ||
        winkit_str_eq_ci(file_name, "Fax Recipient.lnk")) {
        return true;
    }
    return false;
}

bool ctxmenu_is_disabled_shellnew_key(const char *subkey_name) {
    if (!subkey_name || !subkey_name[0]) return false;
    return winkit_str_eq_ci(subkey_name, "ShellNew-") ||
           winkit_str_eq_ci(subkey_name, "ShellNew.disabled") ||
           winkit_str_eq_ci(subkey_name, "_ShellNew") ||
           winkit_str_eq_ci(subkey_name, "ShellNew_disabled");
}

bool ctxmenu_sanitize_key_name(const char *label, char *out, size_t cap) {
    if (!label || !out || cap < 2) return false;
    out[0] = '\0';

    size_t w = 0;
    for (const char *p = label; *p && w + 1 < cap; ++p) {
        unsigned char c = (unsigned char)*p;
        if (c < 0x20 || c == 0x7F) continue;
        if (c == '\\' || c == '/' || c == ':' || c == '*' || c == '?' ||
            c == '"' || c == '<' || c == '>' || c == '|') {
            if (w > 0 && out[w - 1] != '_') out[w++] = '_';
            continue;
        }
        out[w++] = (char)c;
    }
    out[w] = '\0';

    /* Trim leading/trailing spaces and underscores */
    char *s = out;
    while (*s && (isspace((unsigned char)*s) || *s == '.' || *s == '_')) ++s;
    if (s != out) memmove(out, s, strlen(s) + 1);
    size_t len = strlen(out);
    while (len > 0 && (isspace((unsigned char)out[len - 1]) || out[len - 1] == '.')) {
        out[--len] = '\0';
    }
    return out[0] != '\0';
}

bool ctxmenu_format_subitem_key(size_t one_based_index, const char *label, char *out, size_t cap) {
    if (!out || cap < 6) return false;
    out[0] = '\0';
    char clean[128] = { 0 };
    if (!ctxmenu_sanitize_key_name(label, clean, sizeof clean)) return false;
    for (char *p = clean; *p; ++p) {
        if (*p == ' ') *p = '_';
    }
    int n = snprintf(out, cap, "%02zu_%s", one_based_index, clean);
    return n > 0 && (size_t)n < cap;
}

bool ctxmenu_normalize_extension(const char *raw, char *out, size_t cap) {
    if (!raw || !out || cap < 3) return false;
    out[0] = '\0';

    const char *p = raw;
    while (*p && isspace((unsigned char)*p)) ++p;
    if (*p == '.') ++p;

    char body[60];
    size_t w = 0;
    while (*p && !isspace((unsigned char)*p) && w + 1 < sizeof body) {
        unsigned char c = (unsigned char)*p;
        if (!(isalnum(c) || c == '-' || c == '_' || c == '+')) return false;
        body[w++] = (char)tolower(c);
        ++p;
    }
    while (*p && isspace((unsigned char)*p)) ++p;
    if (*p != '\0' || w == 0) return false;
    body[w] = '\0';

    if (w + 2 > cap) return false;
    out[0] = '.';
    memcpy(out + 1, body, w + 1);
    return true;
}

/* ---------------- Command Line & Publisher Helpers ---------------- */

bool ctxmenu_extract_exe_path(const char *command, char *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = '\0';
    if (!command) return false;

    const char *p = command;
    while (*p && isspace((unsigned char)*p)) ++p;
    if (!*p) return false;

    if (strncmp(p, "\\??\\", 4) == 0) p += 4;

    if (*p == '"') {
        ++p;
        const char *end = strchr(p, '"');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        if (len == 0) return false;
        if (len >= cap) len = cap - 1;
        memcpy(out, p, len);
        out[len] = '\0';
        return out[0] != '\0';
    }

    static const char *const exts[] = {
        ".exe", ".com", ".bat", ".cmd", ".vbs", ".js", ".wsf",
        ".msc", ".msi", ".ps1", ".dll", ".cpl", ".scr", ".lnk",
    };
    const char *best_end = NULL;
    for (const char *q = p; *q; ++q) {
        if (*q != '.') continue;
        for (size_t i = 0; i < sizeof exts / sizeof exts[0]; ++i) {
            size_t elen = strlen(exts[i]);
            if (winkit_str_starts_with_ci(q, exts[i])) {
                char after = q[elen];
                if (after == '\0' || isspace((unsigned char)after) || after == ',') {
                    best_end = q + elen;
                    break;
                }
            }
        }
        if (best_end) break;
    }

    const char *end = best_end;
    if (!end) {
        end = p;
        while (*end && !isspace((unsigned char)*end)) ++end;
    }

    size_t len = (size_t)(end - p);
    while (len > 0 && isspace((unsigned char)p[len - 1])) --len;
    if (len == 0) return false;
    if (len >= cap) len = cap - 1;
    memcpy(out, p, len);
    out[len] = '\0';
    return out[0] != '\0';
}

bool ctxmenu_build_command_line(const char *exe_path, const char *args, char *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = '\0';
    if (!exe_path) return false;

    const char *s = exe_path;
    while (*s && isspace((unsigned char)*s)) ++s;
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) --len;
    if (len == 0) return false;

    bool already_quoted = (len >= 2 && s[0] == '"' && s[len - 1] == '"');
    bool needs_quote = !already_quoted && (memchr(s, ' ', len) != NULL);

    const char *a = args ? args : "";
    while (*a && isspace((unsigned char)*a)) ++a;
    size_t alen = strlen(a);
    while (alen > 0 && isspace((unsigned char)a[alen - 1])) --alen;

    int n = 0;
    if (needs_quote) {
        if (alen > 0) n = snprintf(out, cap, "\"%.*s\" %.*s", (int)len, s, (int)alen, a);
        else          n = snprintf(out, cap, "\"%.*s\"", (int)len, s);
    } else {
        if (alen > 0) n = snprintf(out, cap, "%.*s %.*s", (int)len, s, (int)alen, a);
        else          n = snprintf(out, cap, "%.*s", (int)len, s);
    }
    return n > 0 && (size_t)n < cap;
}

bool ctxmenu_is_microsoft_publisher(const char *publisher, const char *path_or_pkg) {
    if (publisher && publisher[0]) {
        if (winkit_str_contains_ci(publisher, "Microsoft") ||
            winkit_str_contains_ci(publisher, "Windows")) {
            return true;
        }
    }
    if (path_or_pkg && path_or_pkg[0]) {
        if (winkit_str_starts_with_ci(path_or_pkg, "Microsoft.") ||
            winkit_str_starts_with_ci(path_or_pkg, "MicrosoftWindows.") ||
            winkit_str_contains_ci(path_or_pkg, "\\Windows\\System32\\") ||
            winkit_str_contains_ci(path_or_pkg, "\\Windows\\SysWOW64\\") ||
            winkit_str_contains_ci(path_or_pkg, "\\Windows\\Explorer.exe") ||
            winkit_str_contains_ci(path_or_pkg, "\\Windows\\SystemApps\\") ||
            winkit_str_contains_ci(path_or_pkg, "\\Windows\\ImmersiveControlPanel\\") ||
            winkit_str_contains_ci(path_or_pkg, "%SystemRoot%\\")) {
            return true;
        }
    }
    return false;
}

/* ---------------- AppxManifest XML Parsing ---------------- */

uint32_t ctxmenu_target_bit_from_type(const char *item_type) {
    if (!item_type || !item_type[0]) return 0;
    if (winkit_str_eq_ci(item_type, "*"))                    return 1u << CTXMENU_TARGET_FILES;
    if (winkit_str_eq_ci(item_type, "AllFilesystemObjects")) return 1u << CTXMENU_TARGET_ALL_FS;
    if (winkit_str_eq_ci(item_type, "Directory"))            return 1u << CTXMENU_TARGET_FOLDER;
    if (winkit_str_eq_ci(item_type, "Directory\\Background")) return 1u << CTXMENU_TARGET_FOLDER_BG;
    if (winkit_str_eq_ci(item_type, "DesktopBackground"))    return 1u << CTXMENU_TARGET_DESKTOP_BG;
    if (winkit_str_eq_ci(item_type, "Drive"))                return 1u << CTXMENU_TARGET_DRIVE;
    if (winkit_str_eq_ci(item_type, "Folder"))               return 1u << CTXMENU_TARGET_VIRTUAL_FOLDER;
    if (winkit_str_eq_ci(item_type, "lnkfile"))              return 1u << CTXMENU_TARGET_SHORTCUT;
    return 0;
}

static const char *find_ci_substr(const char *hay, const char *end, const char *needle) {
    size_t nlen = strlen(needle);
    if (nlen == 0) return hay;
    for (const char *p = hay; p + nlen <= end; ++p) {
        size_t i = 0;
        while (i < nlen && tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
            ++i;
        }
        if (i == nlen) return p;
    }
    return NULL;
}

static bool extract_xml_attr(const char *tag_start, const char *tag_end,
                             const char *attr_name, char *out, size_t cap) {
    if (!tag_start || !tag_end || !attr_name || !out || cap == 0) return false;
    out[0] = '\0';
    size_t alen = strlen(attr_name);
    for (const char *p = tag_start; p + alen + 2 < tag_end; ++p) {
        if (p > tag_start && !isspace((unsigned char)p[-1])) continue;
        size_t i = 0;
        while (i < alen && tolower((unsigned char)p[i]) == tolower((unsigned char)attr_name[i])) {
            ++i;
        }
        if (i != alen) continue;
        const char *q = p + alen;
        while (q < tag_end && isspace((unsigned char)*q)) ++q;
        if (q >= tag_end || *q != '=') continue;
        ++q;
        while (q < tag_end && isspace((unsigned char)*q)) ++q;
        if (q >= tag_end || (*q != '"' && *q != '\'')) continue;
        char quote = *q++;
        const char *val_start = q;
        while (q < tag_end && *q != quote) ++q;
        if (q >= tag_end) return false;
        size_t vlen = (size_t)(q - val_start);
        if (vlen >= cap) vlen = cap - 1;
        memcpy(out, val_start, vlen);
        out[vlen] = '\0';
        return true;
    }
    return false;
}

static bool extract_xml_elem_text(const char *xml, const char *xml_end,
                                  const char *elem_name, char *out, size_t cap) {
    if (!xml || !xml_end || !elem_name || !out || cap == 0) return false;
    out[0] = '\0';
    char open_pat[96];
    char close_pat[96];
    snprintf(open_pat, sizeof open_pat, "<%s>", elem_name);
    snprintf(close_pat, sizeof close_pat, "</%s>", elem_name);
    const char *s = find_ci_substr(xml, xml_end, open_pat);
    if (!s) return false;
    s += strlen(open_pat);
    const char *e = find_ci_substr(s, xml_end, close_pat);
    if (!e || e <= s) return false;
    size_t len = (size_t)(e - s);
    if (len >= cap) len = cap - 1;
    memcpy(out, s, len);
    out[len] = '\0';
    return true;
}

typedef struct {
    char clsid[64];
    char path[260];
} com_class_map;

size_t ctxmenu_parse_appx_context_menus(const char *xml, ctxmenu_appx_verb *out, size_t cap) {
    if (!xml || !out || cap == 0) return 0;
    size_t xml_len = strlen(xml);
    const char *xml_end = xml + xml_len;

    const char *fe_open = find_ci_substr(xml, xml_end, "FileExplorerContextMenus");
    if (!fe_open) return 0;

    char identity_name[160] = { 0 };
    char publisher[160] = { 0 };

    const char *id_tag = find_ci_substr(xml, xml_end, "<Identity");
    if (id_tag) {
        const char *id_end = memchr(id_tag, '>', (size_t)(xml_end - id_tag));
        if (id_end) extract_xml_attr(id_tag + 9, id_end, "Name", identity_name, sizeof identity_name);
    }
    extract_xml_elem_text(xml, xml_end, "PublisherDisplayName", publisher, sizeof publisher);

    /* Collect COM Class Id -> Path mappings from <com:Class ...> / <desktop:ComClass ...> */
    com_class_map classes[64];
    size_t class_count = 0;
    const char *scan = xml;
    while (scan < xml_end && class_count < 64) {
        const char *lt = memchr(scan, '<', (size_t)(xml_end - scan));
        if (!lt) break;
        const char *gt = memchr(lt, '>', (size_t)(xml_end - lt));
        if (!gt) break;

        /* Match tags ending in :Class, Class, :ComClass, ComClass */
        const char *name_s = lt + 1;
        if (*name_s != '/' && *name_s != '!' && *name_s != '?') {
            const char *name_e = name_s;
            while (name_e < gt && !isspace((unsigned char)*name_e) && *name_e != '/') ++name_e;
            const char *local = name_s;
            for (const char *c = name_s; c < name_e; ++c) {
                if (*c == ':') local = c + 1;
            }
            size_t llen = (size_t)(name_e - local);
            if ((llen == 5 && winkit_str_starts_with_ci(local, "Class")) ||
                (llen == 8 && winkit_str_starts_with_ci(local, "ComClass"))) {
                char raw_id[64] = { 0 };
                char path_v[260] = { 0 };
                if (extract_xml_attr(name_e, gt, "Id", raw_id, sizeof raw_id)) {
                    extract_xml_attr(name_e, gt, "Path", path_v, sizeof path_v);
                    if (!path_v[0]) extract_xml_attr(name_e, gt, "Server", path_v, sizeof path_v);
                    char norm[64] = { 0 };
                    if (ctxmenu_normalize_clsid(raw_id, norm, sizeof norm, NULL) && path_v[0]) {
                        snprintf(classes[class_count].clsid, sizeof classes[class_count].clsid, "%s", norm);
                        snprintf(classes[class_count].path, sizeof classes[class_count].path, "%s", path_v);
                        class_count++;
                    }
                }
            }
        }
        scan = gt + 1;
    }

    /* Walk all <...FileExplorerContextMenus> blocks */
    size_t count = 0;
    const char *cursor = xml;
    while (cursor < xml_end && count < cap) {
        const char *lt = memchr(cursor, '<', (size_t)(xml_end - cursor));
        if (!lt) break;
        const char *gt = memchr(lt, '>', (size_t)(xml_end - lt));
        if (!gt) break;

        const char *name_s = lt + 1;
        if (*name_s != '/' && *name_s != '!' && *name_s != '?') {
            const char *name_e = name_s;
            while (name_e < gt && !isspace((unsigned char)*name_e) && *name_e != '/') ++name_e;
            const char *local = name_s;
            for (const char *c = name_s; c < name_e; ++c) {
                if (*c == ':') local = c + 1;
            }
            size_t llen = (size_t)(name_e - local);
            if (llen == 24 && winkit_str_starts_with_ci(local, "FileExplorerContextMenus")) {
                const char *block_end = find_ci_substr(gt + 1, xml_end, "FileExplorerContextMenus>");
                if (!block_end) block_end = xml_end;

                char cur_type[128] = "*";
                const char *inner = gt + 1;
                while (inner < block_end && count < cap) {
                    const char *ilt = memchr(inner, '<', (size_t)(block_end - inner));
                    if (!ilt) break;
                    const char *igt = memchr(ilt, '>', (size_t)(block_end - ilt));
                    if (!igt) break;

                    const char *in_s = ilt + 1;
                    if (*in_s != '/' && *in_s != '!' && *in_s != '?') {
                        const char *in_e = in_s;
                        while (in_e < igt && !isspace((unsigned char)*in_e) && *in_e != '/') ++in_e;
                        const char *iloc = in_s;
                        for (const char *c = in_s; c < in_e; ++c) {
                            if (*c == ':') iloc = c + 1;
                        }
                        size_t illen = (size_t)(in_e - iloc);
                        if (illen == 8 && winkit_str_starts_with_ci(iloc, "ItemType")) {
                            char tbuf[128] = { 0 };
                            if (extract_xml_attr(in_e, igt, "Type", tbuf, sizeof tbuf) && tbuf[0]) {
                                snprintf(cur_type, sizeof cur_type, "%s", tbuf);
                            }
                        } else if (illen == 4 && winkit_str_starts_with_ci(iloc, "Verb")) {
                            char vid[128] = { 0 };
                            char raw_clsid[64] = { 0 };
                            extract_xml_attr(in_e, igt, "Id", vid, sizeof vid);
                            extract_xml_attr(in_e, igt, "Clsid", raw_clsid, sizeof raw_clsid);
                            char norm[64] = { 0 };
                            if (ctxmenu_normalize_clsid(raw_clsid, norm, sizeof norm, NULL)) {
                                ctxmenu_appx_verb *v = &out[count++];
                                memset(v, 0, sizeof *v);
                                snprintf(v->verb_id, sizeof v->verb_id, "%s", vid);
                                snprintf(v->clsid, sizeof v->clsid, "%s", norm);
                                snprintf(v->item_type, sizeof v->item_type, "%s", cur_type);
                                snprintf(v->identity_name, sizeof v->identity_name, "%s", identity_name);
                                snprintf(v->publisher, sizeof v->publisher, "%s", publisher);
                                for (size_t ci = 0; ci < class_count; ++ci) {
                                    if (winkit_str_eq_ci(classes[ci].clsid, norm)) {
                                        snprintf(v->dll_rel_path, sizeof v->dll_rel_path, "%s",
                                                 classes[ci].path);
                                        break;
                                    }
                                }
                            }
                        }
                    }
                    inner = igt + 1;
                }
                cursor = block_end;
                continue;
            }
        }
        cursor = gt + 1;
    }

    return count;
}

/* ---------------- JSON Snapshot Export ---------------- */

char *ctxmenu_export_snapshot_json(bool classic_menu_enabled,
                                   const ctxmenu_verb_list *verbs,
                                   const ctxmenu_subitem_list *subitems,
                                   const ctxmenu_ext_list *exts,
                                   const ctxmenu_sendto_list *sendto,
                                   const ctxmenu_shellnew_list *shellnew) {
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    if (!doc) return NULL;
    yyjson_mut_val *root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);

    yyjson_mut_obj_add_int(doc, root, "schema_version", 1);
    yyjson_mut_obj_add_bool(doc, root, "classic_context_menu", classic_menu_enabled);

    yyjson_mut_val *arr_verbs = yyjson_mut_arr(doc);
    yyjson_mut_obj_add_val(doc, root, "shell_verbs", arr_verbs);
    if (verbs) {
        for (size_t i = 0; i < verbs->count; ++i) {
            const ctxmenu_verb_item *v = &verbs->items[i];
            yyjson_mut_val *o = yyjson_mut_obj(doc);
            yyjson_mut_obj_add_str(doc, o, "display_name", v->display_name);
            yyjson_mut_obj_add_str(doc, o, "key_name", v->key_name);
            yyjson_mut_obj_add_str(doc, o, "target", ctxmenu_target_label(v->target));
            yyjson_mut_obj_add_str(doc, o, "hive", ctxmenu_hive_label(v->hive));
            yyjson_mut_obj_add_bool(doc, o, "enabled", v->enabled);
            yyjson_mut_obj_add_bool(doc, o, "extended_shift", v->extended_shift);
            yyjson_mut_obj_add_bool(doc, o, "programmatic_only", v->programmatic_only);
            yyjson_mut_obj_add_bool(doc, o, "is_submenu", v->has_subcommands);
            yyjson_mut_obj_add_str(doc, o, "command", v->command);
            yyjson_mut_obj_add_str(doc, o, "reg_path", v->reg_path);
            yyjson_mut_obj_add_str(doc, o, "publisher", v->publisher);
            if (subitems && v->subitem_count > 0) {
                yyjson_mut_val *arr_sub = yyjson_mut_arr(doc);
                yyjson_mut_obj_add_val(doc, o, "subitems", arr_sub);
                for (size_t si = 0; si < subitems->count; ++si) {
                    const ctxmenu_subitem *sub = &subitems->items[si];
                    if (!winkit_str_eq_ci(sub->parent_id, v->id)) continue;
                    yyjson_mut_val *so = yyjson_mut_obj(doc);
                    yyjson_mut_obj_add_str(doc, so, "display_name", sub->display_name);
                    yyjson_mut_obj_add_str(doc, so, "key_name", sub->key_name);
                    yyjson_mut_obj_add_bool(doc, so, "enabled", sub->enabled);
                    yyjson_mut_obj_add_str(doc, so, "command", sub->command);
                    yyjson_mut_obj_add_str(doc, so, "reg_path", sub->reg_path);
                    yyjson_mut_arr_append(arr_sub, so);
                }
            }
            yyjson_mut_arr_append(arr_verbs, o);
        }
    }

    yyjson_mut_val *arr_exts = yyjson_mut_arr(doc);
    yyjson_mut_obj_add_val(doc, root, "shell_extensions", arr_exts);
    if (exts) {
        for (size_t i = 0; i < exts->count; ++i) {
            const ctxmenu_ext_item *e = &exts->items[i];
            char targets_buf[256];
            ctxmenu_format_targets_mask(e->targets_mask, e->custom_types, targets_buf, sizeof targets_buf);
            yyjson_mut_val *o = yyjson_mut_obj(doc);
            yyjson_mut_obj_add_str(doc, o, "name", e->name);
            yyjson_mut_obj_add_str(doc, o, "clsid", e->clsid);
            yyjson_mut_obj_add_str(doc, o, "kind", ctxmenu_ext_kind_label(e->kind));
            yyjson_mut_obj_add_strcpy(doc, o, "targets", targets_buf);
            yyjson_mut_obj_add_bool(doc, o, "enabled", e->enabled);
            yyjson_mut_obj_add_bool(doc, o, "blocked_hkcu", e->blocked_hkcu);
            yyjson_mut_obj_add_bool(doc, o, "blocked_hklm", e->blocked_hklm);
            yyjson_mut_obj_add_str(doc, o, "dll_path", e->dll_path);
            yyjson_mut_obj_add_str(doc, o, "publisher", e->publisher);
            yyjson_mut_arr_append(arr_exts, o);
        }
    }

    yyjson_mut_val *arr_sendto = yyjson_mut_arr(doc);
    yyjson_mut_obj_add_val(doc, root, "send_to", arr_sendto);
    if (sendto) {
        for (size_t i = 0; i < sendto->count; ++i) {
            const ctxmenu_sendto_item *s = &sendto->items[i];
            yyjson_mut_val *o = yyjson_mut_obj(doc);
            yyjson_mut_obj_add_str(doc, o, "display_name", s->display_name);
            yyjson_mut_obj_add_str(doc, o, "file_name", s->file_name);
            yyjson_mut_obj_add_bool(doc, o, "enabled", s->enabled);
            yyjson_mut_obj_add_bool(doc, o, "is_builtin", s->is_builtin);
            yyjson_mut_obj_add_str(doc, o, "target_path", s->target_path);
            yyjson_mut_obj_add_str(doc, o, "publisher", s->publisher);
            yyjson_mut_arr_append(arr_sendto, o);
        }
    }

    yyjson_mut_val *arr_new = yyjson_mut_arr(doc);
    yyjson_mut_obj_add_val(doc, root, "new_menu", arr_new);
    if (shellnew) {
        for (size_t i = 0; i < shellnew->count; ++i) {
            const ctxmenu_shellnew_item *n = &shellnew->items[i];
            yyjson_mut_val *o = yyjson_mut_obj(doc);
            yyjson_mut_obj_add_str(doc, o, "extension", n->extension);
            yyjson_mut_obj_add_str(doc, o, "display_name", n->display_name);
            yyjson_mut_obj_add_str(doc, o, "prog_id", n->prog_id);
            yyjson_mut_obj_add_str(doc, o, "hive", ctxmenu_hive_label(n->hive));
            yyjson_mut_obj_add_bool(doc, o, "enabled", n->enabled);
            yyjson_mut_obj_add_str(doc, o, "handler_kind", n->handler_kind);
            yyjson_mut_obj_add_str(doc, o, "detail", n->detail);
            yyjson_mut_obj_add_str(doc, o, "reg_path", n->reg_path);
            yyjson_mut_arr_append(arr_new, o);
        }
    }

    char *json = yyjson_mut_write(doc, YYJSON_WRITE_PRETTY_TWO_SPACES, NULL);
    yyjson_mut_doc_free(doc);
    return json;
}
