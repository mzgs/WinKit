#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0600
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif

#include <windows.h>
#include <objbase.h>
#include <shlobj.h>
#include <shobjidl.h>

#include "disk_virus.h"
#include "app_log.h"
#include "winkit_common.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- Report lifecycle ---------------- */

void disk_virus_report_init(disk_virus_report *rep) {
    if (!rep) return;
    memset(rep, 0, sizeof *rep);
}

void disk_virus_report_clear(disk_virus_report *rep) {
    if (!rep) return;
    rep->volume_root[0] = '\0';
    rep->count = 0;
    rep->threat_count = 0;
    rep->unhide_count = 0;
    rep->scanned_entries = 0;
    rep->error[0] = '\0';
}

void disk_virus_report_free(disk_virus_report *rep) {
    if (!rep) return;
    free(rep->items);
    disk_virus_report_init(rep);
}

bool disk_virus_report_push(disk_virus_report *rep, const disk_virus_finding *item) {
    if (!rep || !item) return false;
    if (rep->count >= rep->cap) {
        size_t ncap = rep->cap ? rep->cap * 2 : 16;
        disk_virus_finding *next = realloc(rep->items, ncap * sizeof *next);
        if (!next) return false;
        rep->items = next;
        rep->cap = ncap;
    }
    rep->items[rep->count++] = *item;
    if (item->action == DISK_THREAT_ACTION_DELETE) rep->threat_count++;
    else rep->unhide_count++;
    return true;
}

bool disk_virus_report_copy(disk_virus_report *dst, const disk_virus_report *src) {
    if (!dst || !src) return false;
    disk_virus_report_clear(dst);
    snprintf(dst->volume_root, sizeof dst->volume_root, "%s", src->volume_root);
    dst->scanned_entries = src->scanned_entries;
    snprintf(dst->error, sizeof dst->error, "%s", src->error);
    for (size_t i = 0; i < src->count; ++i) {
        if (!disk_virus_report_push(dst, &src->items[i])) return false;
    }
    return true;
}

/* ---------------- UTF-8 / Wide helpers ---------------- */

static void wide_to_utf8(const wchar_t *w, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!w || !w[0]) return;
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL);
    if (n <= 0) out[0] = '\0';
    else out[cap - 1] = '\0';
}

static bool utf8_to_wide(const char *s, wchar_t *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = L'\0';
    if (!s || !s[0]) return true;
    return MultiByteToWideChar(CP_UTF8, 0, s, -1, out, (int)cap) > 0;
}

static char get_system_drive_letter(void) {
    wchar_t sys_dir[MAX_PATH] = { 0 };
    if (GetSystemDirectoryW(sys_dir, MAX_PATH) >= 2 && sys_dir[1] == L':') {
        return (char)toupper((unsigned char)sys_dir[0]);
    }
    return 'C';
}

/* ---------------- Pure Detection & Safety Rules ---------------- */

const char *disk_threat_kind_label(disk_threat_kind kind) {
    switch (kind) {
    case DISK_THREAT_AUTORUN:           return "Autorun Malware";
    case DISK_THREAT_SHORTCUT_WORM:     return "Shortcut Virus (.lnk)";
    case DISK_THREAT_FOLDER_CLONE:      return "Folder-Clone Trojan";
    case DISK_THREAT_DOUBLE_EXT:        return "Fake Extension Malware";
    case DISK_THREAT_SUSPICIOUS_SCRIPT: return "Suspicious USB Script";
    case DISK_THREAT_HIDDEN_PAYLOAD:    return "Hidden Worm Payload";
    case DISK_THREAT_HIDDEN_USER_ITEM:  return "Hidden User File";
    default:                            return "Suspicious Item";
    }
}

bool disk_virus_is_safe_volume_root(const char *root_path, char sys_drive_letter) {
    if (!root_path) return false;
    size_t len = strlen(root_path);
    if (len < 2 || len > 3) return false;
    if (!isalpha((unsigned char)root_path[0]) || root_path[1] != ':') return false;
    if (len == 3 && root_path[2] != '\\' && root_path[2] != '/') return false;
    char drv = (char)toupper((unsigned char)root_path[0]);
    char sys = sys_drive_letter ? (char)toupper((unsigned char)sys_drive_letter) : 'C';
    if (drv == sys) return false;
    return true;
}

bool disk_virus_is_system_metadata_name(const char *name) {
    if (!name || !name[0]) return true;
    static const char *const k_safe_meta[] = {
        "System Volume Information",
        "$RECYCLE.BIN",
        ".Spotlight-V100",
        ".fseventsd",
        ".TemporaryItems",
        ".DS_Store",
        ".Trashes",
        "desktop.ini",
        "Thumbs.db",
        "bootmgr",
        "BOOTNXT",
        "bootsect.bak",
        "pagefile.sys",
        "hiberfil.sys",
        "swapfile.sys",
        "WPSettings.dat",
        "IndexerVolumeGuid",
    };
    for (size_t i = 0; i < sizeof k_safe_meta / sizeof k_safe_meta[0]; ++i) {
        if (winkit_str_eq_ci(name, k_safe_meta[i])) return true;
    }
    if (winkit_str_starts_with_ci(name, ".winkit_")) return true;
    return false;
}

static bool is_exec_or_script_ext(const char *ext) {
    if (!ext || ext[0] != '.') return false;
    static const char *const k_exec[] = {
        ".exe", ".scr", ".pif", ".com", ".bat", ".cmd",
        ".vbs", ".vbe", ".js", ".jse", ".wsf", ".wsh", ".hta", ".lnk"
    };
    for (size_t i = 0; i < sizeof k_exec / sizeof k_exec[0]; ++i) {
        if (winkit_str_eq_ci(ext, k_exec[i])) return true;
    }
    return false;
}

static bool is_lure_document_ext(const char *ext) {
    if (!ext || ext[0] != '.') return false;
    static const char *const k_lure[] = {
        ".pdf", ".doc", ".docx", ".xls", ".xlsx", ".ppt", ".pptx", ".txt", ".rtf",
        ".jpg", ".jpeg", ".png", ".gif", ".bmp", ".webp",
        ".mp3", ".wav", ".mp4", ".avi", ".mkv", ".mov",
        ".zip", ".rar", ".7z", ".iso", ".db", ".ini", ".folder"
    };
    for (size_t i = 0; i < sizeof k_lure / sizeof k_lure[0]; ++i) {
        if (winkit_str_eq_ci(ext, k_lure[i])) return true;
    }
    return false;
}

bool disk_virus_has_double_extension(const char *filename) {
    if (!filename || !filename[0]) return false;
    const char *last_dot = strrchr(filename, '.');
    if (!last_dot || last_dot == filename) return false;
    if (!is_exec_or_script_ext(last_dot)) return false;

    /* Find preceding dot (ignoring trailing spaces between extensions like "doc.pdf   .exe") */
    const char *p = last_dot - 1;
    while (p > filename && *p == ' ') --p;
    const char *end_prev = p + 1;
    const char *prev_dot = NULL;
    while (p >= filename) {
        if (*p == '.') {
            prev_dot = p;
            break;
        }
        if (*p == '\\' || *p == '/') break;
        --p;
    }
    if (!prev_dot || prev_dot == filename) return false;

    size_t prev_len = (size_t)(end_prev - prev_dot);
    if (prev_len < 2 || prev_len >= 16) return false;
    char prev_ext[16];
    memcpy(prev_ext, prev_dot, prev_len);
    prev_ext[prev_len] = '\0';
    return is_lure_document_ext(prev_ext);
}

bool disk_virus_is_known_worm_name(const char *filename) {
    if (!filename || !filename[0]) return false;
    static const char *const k_worms[] = {
        "new folder.exe", "folder.exe", "svchost.exe", "explorer.exe",
        "csrss.exe", "lsass.exe", "smss.exe", "winlogon.exe", "services.exe",
        "recycler.exe", "recycle.exe", "ravmon.exe", "ravmone.exe",
        "kavo.exe", "tavo.exe", "sxs.exe", "copy.exe", "host.exe",
        "autorun.exe", "thumbs.exe", "desktop.exe", "system.exe",
        "drive.exe", "usb.exe", "usb drive.exe", "removable disk.exe",
        "passwords.exe", "secret.exe", "sexy.exe", "photo.scr", "photos.scr",
        "autorun.vbs", "helper.vbs", "windows.vbs", "system.vbs",
    };
    for (size_t i = 0; i < sizeof k_worms / sizeof k_worms[0]; ++i) {
        if (winkit_str_eq_ci(filename, k_worms[i])) return true;
    }
    return false;
}

bool disk_virus_is_suspicious_root_script(const char *filename) {
    if (!filename || !filename[0]) return false;
    const char *dot = strrchr(filename, '.');
    if (!dot) return false;
    static const char *const k_root_scripts[] = {
        ".vbs", ".vbe", ".js", ".jse", ".wsf", ".wsh", ".hta", ".pif", ".scr"
    };
    for (size_t i = 0; i < sizeof k_root_scripts / sizeof k_root_scripts[0]; ++i) {
        if (winkit_str_eq_ci(dot, k_root_scripts[i])) return true;
    }
    return false;
}

bool disk_virus_inspect_autorun_content(const char *content, char *reason_out, size_t reason_cap) {
    if (reason_out && reason_cap > 0) reason_out[0] = '\0';
    if (!content || !content[0]) return false;

    const char *p = content;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
        if (!*p) break;
        const char *line_start = p;
        while (*p && *p != '\r' && *p != '\n') ++p;
        size_t len = (size_t)(p - line_start);
        if (len == 0 || line_start[0] == ';' || line_start[0] == '#') continue;

        char line[256];
        size_t take = len < sizeof line - 1 ? len : sizeof line - 1;
        memcpy(line, line_start, take);
        line[take] = '\0';

        /* Trim trailing whitespace */
        while (take > 0 && (line[take - 1] == ' ' || line[take - 1] == '\t')) {
            line[--take] = '\0';
        }

        if (winkit_str_starts_with_ci(line, "open=") ||
            winkit_str_starts_with_ci(line, "open =") ||
            winkit_str_starts_with_ci(line, "shellexecute=") ||
            winkit_str_starts_with_ci(line, "shellexecute =") ||
            winkit_str_starts_with_ci(line, "shell\\")) {
            if (reason_out && reason_cap > 0) {
                snprintf(reason_out, reason_cap, "autorun.inf executes command: %.96s", line);
            }
            return true;
        }
    }
    return false;
}

static const char *path_basename(const char *path) {
    if (!path) return "";
    const char *last = path;
    for (const char *p = path; *p; ++p) {
        if (*p == '\\' || *p == '/') last = p + 1;
    }
    return last;
}

bool disk_virus_is_malicious_lnk_target(const char *target_path, const char *args,
                                        char *reason_out, size_t reason_cap) {
    if (reason_out && reason_cap > 0) reason_out[0] = '\0';
    const char *t = target_path ? target_path : "";
    const char *a = args ? args : "";
    const char *base = path_basename(t);

    static const char *const k_lolbins[] = {
        "cmd.exe", "powershell.exe", "pwsh.exe", "wscript.exe", "cscript.exe",
        "mshta.exe", "rundll32.exe", "regsvr32.exe", "bitsadmin.exe",
        "certutil.exe", "forfiles.exe", "conhost.exe", "msiexec.exe"
    };
    for (size_t i = 0; i < sizeof k_lolbins / sizeof k_lolbins[0]; ++i) {
        if (winkit_str_eq_ci(base, k_lolbins[i]) ||
            winkit_str_contains_ci(t, k_lolbins[i])) {
            if (reason_out && reason_cap > 0) {
                snprintf(reason_out, reason_cap, "Malicious shortcut launches %s", k_lolbins[i]);
            }
            return true;
        }
    }

    /* Check if shortcut directly targets a script / worm payload */
    const char *dot = strrchr(base, '.');
    if (dot && (winkit_str_eq_ci(dot, ".vbs") || winkit_str_eq_ci(dot, ".vbe") ||
                winkit_str_eq_ci(dot, ".js")  || winkit_str_eq_ci(dot, ".jse") ||
                winkit_str_eq_ci(dot, ".wsf") || winkit_str_eq_ci(dot, ".wsh") ||
                winkit_str_eq_ci(dot, ".hta") || winkit_str_eq_ci(dot, ".bat") ||
                winkit_str_eq_ci(dot, ".cmd") || winkit_str_eq_ci(dot, ".scr") ||
                winkit_str_eq_ci(dot, ".pif"))) {
        if (reason_out && reason_cap > 0) {
            snprintf(reason_out, reason_cap, "Malicious shortcut points to script/payload (%s)", base);
        }
        return true;
    }

    /* Check suspicious arguments (e.g. obfuscated /c or script invocation) */
    if (a[0] && (winkit_str_contains_ci(a, ".vbs") || winkit_str_contains_ci(a, ".vbe") ||
                 winkit_str_contains_ci(a, ".js")  || winkit_str_contains_ci(a, ".jse") ||
                 winkit_str_contains_ci(a, ".wsf") || winkit_str_contains_ci(a, ".hta") ||
                 winkit_str_contains_ci(a, "powershell") || winkit_str_contains_ci(a, "wscript") ||
                 winkit_str_contains_ci(a, "mshta") || winkit_str_contains_ci(a, "-enc") ||
                 winkit_str_contains_ci(a, "cmd /c") || winkit_str_contains_ci(a, "cmd.exe"))) {
        if (reason_out && reason_cap > 0) {
            snprintf(reason_out, reason_cap, "Malicious shortcut passes suspicious command arguments");
        }
        return true;
    }

    return false;
}

/* ---------------- Safe .lnk Inspector (Read-Only COM IShellLinkW + fallback) ---------------- */

static bool inspect_lnk_file(const wchar_t *wpath, char *reason_out, size_t reason_cap) {
    char target[520] = { 0 };
    char args[520] = { 0 };

    IShellLinkW *psl = NULL;
    HRESULT hr = CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER,
                                  &IID_IShellLinkW, (void **)&psl);
    if (SUCCEEDED(hr) && psl) {
        IPersistFile *ppf = NULL;
        hr = IShellLinkW_QueryInterface(psl, &IID_IPersistFile, (void **)&ppf);
        if (SUCCEEDED(hr) && ppf) {
            if (SUCCEEDED(IPersistFile_Load(ppf, wpath, STGM_READ))) {
                wchar_t wtarget[MAX_PATH] = { 0 };
                wchar_t wargs[512] = { 0 };
                IShellLinkW_GetPath(psl, wtarget, MAX_PATH, NULL, SLGP_RAWPATH);
                IShellLinkW_GetArguments(psl, wargs, 512);
                wide_to_utf8(wtarget, target, sizeof target);
                wide_to_utf8(wargs, args, sizeof args);
            }
            IPersistFile_Release(ppf);
        }
        IShellLinkW_Release(psl);
    }

    if (disk_virus_is_malicious_lnk_target(target, args, reason_out, reason_cap)) {
        return true;
    }

    /* Fallback raw scan of small .lnk binary for env-expanded LOLBins (e.g. %windir%\system32\cmd.exe) */
    HANDLE h = CreateFileW(wpath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    BYTE raw[8192];
    DWORD got = 0;
    BOOL ok = ReadFile(h, raw, sizeof raw, &got, NULL);
    CloseHandle(h);
    if (!ok || got < 64) return false;

    /* Extract printable ASCII runs (covering both ASCII and UTF-16LE low bytes) */
    char flat[4096];
    size_t flen = 0;
    for (DWORD i = 0; i < got && flen + 1 < sizeof flat; ++i) {
        BYTE c = raw[i];
        if (c >= 0x20 && c < 0x7F) {
            flat[flen++] = (char)c;
        } else if (c == 0x00 && i + 1 < got && raw[i + 1] >= 0x20 && raw[i + 1] < 0x7F) {
            /* Skip UTF-16LE high zero byte */
        } else if (flen > 0 && flat[flen - 1] != ' ') {
            flat[flen++] = ' ';
        }
    }
    flat[flen] = '\0';

    static const char *const k_raw_sigs[] = {
        "cmd.exe", "powershell.exe", "wscript.exe", "cscript.exe",
        "mshta.exe", "rundll32.exe", "regsvr32.exe", ".vbs", ".vbe", ".jse", ".wsf", ".hta"
    };
    for (size_t i = 0; i < sizeof k_raw_sigs / sizeof k_raw_sigs[0]; ++i) {
        if (winkit_str_contains_ci(flat, k_raw_sigs[i])) {
            if (reason_out && reason_cap > 0) {
                snprintf(reason_out, reason_cap, "Shortcut references suspicious interpreter/payload (%s)", k_raw_sigs[i]);
            }
            return true;
        }
    }
    return false;
}

static bool is_suspicious_worm_folder_name(const char *name) {
    if (!name || !name[0]) return false;
    /* Whitespace-only or NBSP nameless folders created by USB shortcut worms */
    bool all_blank = true;
    for (const unsigned char *p = (const unsigned char *)name; *p; ++p) {
        if (*p != ' ' && *p != '\t' && *p != 0xA0 && *p != 0xC2 && *p != '_' && *p != '~') {
            all_blank = false;
            break;
        }
    }
    if (all_blank) return true;
    return winkit_str_eq_ci(name, "RECYCLER") ||
           winkit_str_eq_ci(name, "RECYCLED") ||
           winkit_str_eq_ci(name, "Drive");
}

static bool is_valid_clean_target_path(const char *path, bool enforce_non_system_volume) {
    if (!path || !path[0]) return false;
    if (strstr(path, "..") != NULL) return false;
    if (path[0] == '\\' && path[1] == '\\') return false; /* Reject UNC */
    if (strlen(path) < 4 || !isalpha((unsigned char)path[0]) || path[1] != ':' || path[2] != '\\') {
        return false;
    }
    if (enforce_non_system_volume) {
        char root[4] = { path[0], ':', '\\', '\0' };
        if (!disk_virus_is_safe_volume_root(root, get_system_drive_letter())) {
            return false;
        }
    }
    return true;
}

/* ---------------- Scanner ---------------- */

typedef struct {
    char name[260];
    wchar_t wname[260];
    DWORD attrs;
    uint64_t size;
    bool is_dir;
} root_entry;

static bool has_matching_hidden_dir(const root_entry *entries, size_t count, const char *exe_name) {
    const char *dot = strrchr(exe_name, '.');
    if (!dot || dot == exe_name) return false;
    size_t base_len = (size_t)(dot - exe_name);
    if (base_len == 0 || base_len >= 256) return false;
    char base[260];
    memcpy(base, exe_name, base_len);
    base[base_len] = '\0';

    for (size_t i = 0; i < count; ++i) {
        if (!entries[i].is_dir) continue;
        if (winkit_str_eq_ci(entries[i].name, base) &&
            (entries[i].attrs & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM))) {
            return true;
        }
    }
    return false;
}

static void scan_suspicious_subfolder(const wchar_t *root_clean, const char *root_utf8,
                                      const root_entry *sub, disk_virus_report *out) {
    wchar_t pattern[MAX_PATH + 128];
    swprintf(pattern, MAX_PATH + 128, L"%ls\\%ls\\*", root_clean, sub->wname);

    WIN32_FIND_DATAW fd;
    HANDLE hf = FindFirstFileW(pattern, &fd);
    if (hf == INVALID_HANDLE_VALUE) return;

    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        out->scanned_entries++;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;

        char fname[260];
        wide_to_utf8(fd.cFileName, fname, sizeof fname);
        if (disk_virus_is_system_metadata_name(fname)) continue;

        bool is_hidden_sys = (fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) != 0;
        const char *dot = strrchr(fname, '.');
        bool danger_ext = dot && (winkit_str_eq_ci(dot, ".vbs") || winkit_str_eq_ci(dot, ".vbe") ||
                                  winkit_str_eq_ci(dot, ".js")  || winkit_str_eq_ci(dot, ".jse") ||
                                  winkit_str_eq_ci(dot, ".wsf") || winkit_str_eq_ci(dot, ".hta") ||
                                  winkit_str_eq_ci(dot, ".scr") || winkit_str_eq_ci(dot, ".pif") ||
                                  winkit_str_eq_ci(dot, ".bat") || winkit_str_eq_ci(dot, ".cmd") ||
                                  winkit_str_eq_ci(dot, ".exe"));
        if (!danger_ext) continue;
        if (winkit_str_eq_ci(dot, ".exe") && !is_hidden_sys &&
            !disk_virus_is_known_worm_name(fname) && !disk_virus_has_double_extension(fname)) {
            continue;
        }

        disk_virus_finding f;
        memset(&f, 0, sizeof f);
        f.kind = DISK_THREAT_HIDDEN_PAYLOAD;
        f.action = DISK_THREAT_ACTION_DELETE;
        snprintf(f.rel_path, sizeof f.rel_path, "%s\\%s", sub->name, fname);
        snprintf(f.full_path, sizeof f.full_path, "%s\\%s\\%s", root_utf8, sub->name, fname);
        snprintf(f.reason, sizeof f.reason, "Suspicious payload inside hidden folder \"%s\"", sub->name);
        f.size_bytes = ((uint64_t)fd.nFileSizeHigh << 32) | (uint64_t)fd.nFileSizeLow;
        f.selected = true;
        disk_virus_report_push(out, &f);
    } while (FindNextFileW(hf, &fd));

    FindClose(hf);
}

bool disk_virus_scan_directory(const char *root_dir, bool enforce_non_system_volume,
                               disk_virus_report *out) {
    if (!out) return false;
    disk_virus_report_clear(out);
    if (!root_dir || !root_dir[0]) {
        snprintf(out->error, sizeof out->error, "Invalid target path.");
        return false;
    }

    if (enforce_non_system_volume &&
        !disk_virus_is_safe_volume_root(root_dir, get_system_drive_letter())) {
        snprintf(out->error, sizeof out->error,
                 "USB Virus Cleaner only runs on non-system drives (cannot scan the Windows system drive).");
        return false;
    }

    char clean_utf8[512];
    snprintf(clean_utf8, sizeof clean_utf8, "%s", root_dir);
    size_t clen = strlen(clean_utf8);
    while (clen > 0 && (clean_utf8[clen - 1] == '\\' || clean_utf8[clen - 1] == '/')) {
        clean_utf8[--clen] = '\0';
    }
    snprintf(out->volume_root, sizeof out->volume_root, "%s\\", clean_utf8);

    wchar_t wroot[MAX_PATH] = { 0 };
    if (!utf8_to_wide(clean_utf8, wroot, MAX_PATH) || !wroot[0]) {
        snprintf(out->error, sizeof out->error, "Invalid target path encoding.");
        return false;
    }

    wchar_t pattern[MAX_PATH + 16];
    swprintf(pattern, MAX_PATH + 16, L"%ls\\*", wroot);

    WIN32_FIND_DATAW fd;
    HANDLE hf = FindFirstFileW(pattern, &fd);
    if (hf == INVALID_HANDLE_VALUE) {
        DWORD le = GetLastError();
        if (le == ERROR_FILE_NOT_FOUND) {
            return true; /* Empty drive */
        }
        snprintf(out->error, sizeof out->error, "Could not open %s (Windows error %lu).",
                 out->volume_root, (unsigned long)le);
        return false;
    }

    root_entry *entries = NULL;
    size_t entry_count = 0;
    size_t entry_cap = 0;

    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        if (entry_count >= entry_cap) {
            size_t ncap = entry_cap ? entry_cap * 2 : 64;
            root_entry *next = realloc(entries, ncap * sizeof *next);
            if (!next) break;
            entries = next;
            entry_cap = ncap;
        }
        root_entry *e = &entries[entry_count++];
        memset(e, 0, sizeof *e);
        wcsncpy(e->wname, fd.cFileName, 259);
        wide_to_utf8(fd.cFileName, e->name, sizeof e->name);
        e->attrs = fd.dwFileAttributes;
        e->is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        e->size = ((uint64_t)fd.nFileSizeHigh << 32) | (uint64_t)fd.nFileSizeLow;
    } while (FindNextFileW(hf, &fd));
    FindClose(hf);

    out->scanned_entries = entry_count;

    HRESULT com_hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    bool com_inited = SUCCEEDED(com_hr);

    for (size_t i = 0; i < entry_count; ++i) {
        const root_entry *e = &entries[i];
        bool is_hidden = (e->attrs & FILE_ATTRIBUTE_HIDDEN) != 0;
        bool is_system = (e->attrs & FILE_ATTRIBUTE_SYSTEM) != 0;

        /* Skip genuine OS / macOS drive metadata */
        if (disk_virus_is_system_metadata_name(e->name)) {
            continue;
        }

        wchar_t wfull[MAX_PATH + 128];
        swprintf(wfull, MAX_PATH + 128, L"%ls\\%ls", wroot, e->wname);

        char full_utf8[520];
        snprintf(full_utf8, sizeof full_utf8, "%s\\%s", clean_utf8, e->name);

        if (e->is_dir) {
            /* Check inside known worm/nameless hiding directories for payloads */
            if (is_suspicious_worm_folder_name(e->name)) {
                scan_suspicious_subfolder(wroot, clean_utf8, e, out);
            }
            /* Flag hidden/system user folders for UNHIDE (never delete user folders!) */
            if (is_hidden || is_system) {
                disk_virus_finding f;
                memset(&f, 0, sizeof f);
                f.kind = DISK_THREAT_HIDDEN_USER_ITEM;
                f.action = DISK_THREAT_ACTION_UNHIDE;
                snprintf(f.rel_path, sizeof f.rel_path, "%s", e->name);
                snprintf(f.full_path, sizeof f.full_path, "%s", full_utf8);
                snprintf(f.reason, sizeof f.reason,
                         is_system ? "Folder marked Hidden + System (classic USB virus symptom) — restores visibility"
                                   : "Hidden folder on USB root — restores visibility");
                f.is_dir = true;
                f.selected = true;
                disk_virus_report_push(out, &f);
            }
            continue;
        }

        /* File analysis */
        bool flagged_threat = false;
        disk_virus_finding f;
        memset(&f, 0, sizeof f);
        f.action = DISK_THREAT_ACTION_DELETE;
        snprintf(f.rel_path, sizeof f.rel_path, "%s", e->name);
        snprintf(f.full_path, sizeof f.full_path, "%s", full_utf8);
        f.size_bytes = e->size;
        f.selected = true;

        /* 1. autorun.inf */
        if (winkit_str_eq_ci(e->name, "autorun.inf")) {
            HANDLE ha = CreateFileW(wfull, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                    NULL, OPEN_EXISTING, 0, NULL);
            if (ha != INVALID_HANDLE_VALUE) {
                char abuf[16384];
                DWORD got = 0;
                if (ReadFile(ha, abuf, sizeof abuf - 1, &got, NULL)) {
                    abuf[got] = '\0';
                    if (disk_virus_inspect_autorun_content(abuf, f.reason, sizeof f.reason)) {
                        f.kind = DISK_THREAT_AUTORUN;
                        flagged_threat = true;
                    }
                }
                CloseHandle(ha);
            }
        }
        /* 2. Malicious .lnk shortcut worm */
        else if (winkit_str_ends_with_ci(e->name, ".lnk")) {
            if (inspect_lnk_file(wfull, f.reason, sizeof f.reason)) {
                f.kind = DISK_THREAT_SHORTCUT_WORM;
                flagged_threat = true;
            }
        }
        /* 3. Double-extension masquerade (e.g. Report.pdf.exe, Photo.jpg.vbs) */
        else if (disk_virus_has_double_extension(e->name)) {
            f.kind = DISK_THREAT_DOUBLE_EXT;
            snprintf(f.reason, sizeof f.reason,
                     "Disguised executable/script using double file extension");
            flagged_threat = true;
        }
        /* 4. Folder-clone trojan (.exe/.scr/.pif matching a hidden folder) or known USB worm name */
        else if ((winkit_str_ends_with_ci(e->name, ".exe") ||
                  winkit_str_ends_with_ci(e->name, ".scr") ||
                  winkit_str_ends_with_ci(e->name, ".pif")) &&
                 has_matching_hidden_dir(entries, entry_count, e->name)) {
            f.kind = DISK_THREAT_FOLDER_CLONE;
            snprintf(f.reason, sizeof f.reason,
                     "Executable masquerades as a hidden folder with the same name");
            flagged_threat = true;
        }
        else if (disk_virus_is_known_worm_name(e->name)) {
            f.kind = DISK_THREAT_FOLDER_CLONE;
            snprintf(f.reason, sizeof f.reason,
                     "Matches a well-known USB worm / fake system executable name");
            flagged_threat = true;
        }
        /* 5. Suspicious root-level scripts (.vbs, .vbe, .js, .jse, .wsf, .hta, .scr, .pif) */
        else if (disk_virus_is_suspicious_root_script(e->name)) {
            f.kind = DISK_THREAT_SUSPICIOUS_SCRIPT;
            snprintf(f.reason, sizeof f.reason,
                     "Suspicious script/dropper on USB root (commonly dropped by shortcut worms)");
            flagged_threat = true;
        }
        /* 6. Hidden + System .exe / .bat / .cmd / .com on USB root */
        else if (is_hidden && is_system &&
                 (winkit_str_ends_with_ci(e->name, ".exe") ||
                  winkit_str_ends_with_ci(e->name, ".bat") ||
                  winkit_str_ends_with_ci(e->name, ".cmd") ||
                  winkit_str_ends_with_ci(e->name, ".com"))) {
            f.kind = DISK_THREAT_HIDDEN_PAYLOAD;
            snprintf(f.reason, sizeof f.reason,
                     "Executable/batch file marked Hidden + System on USB root");
            flagged_threat = true;
        }

        if (flagged_threat) {
            disk_virus_report_push(out, &f);
        } else if (is_hidden || is_system) {
            /* Legitimate user file hidden by virus -> UNHIDE ONLY */
            f.kind = DISK_THREAT_HIDDEN_USER_ITEM;
            f.action = DISK_THREAT_ACTION_UNHIDE;
            snprintf(f.reason, sizeof f.reason,
                     is_system ? "User file marked Hidden + System — restores visibility (file is kept)"
                               : "Hidden file on USB root — restores visibility (file is kept)");
            disk_virus_report_push(out, &f);
        }
    }

    if (com_inited) CoUninitialize();
    free(entries);
    return true;
}

/* ---------------- Cleaner & Unhider ---------------- */

static bool unhide_single_path(const wchar_t *wpath) {
    DWORD attrs = GetFileAttributesW(wpath);
    if (attrs == INVALID_FILE_ATTRIBUTES) return false;
    DWORD clean = attrs & ~(DWORD)(FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_READONLY);
    if (clean == 0) clean = FILE_ATTRIBUTE_NORMAL;
    return SetFileAttributesW(wpath, clean) != 0;
}

static void unhide_direct_children(const wchar_t *dir_path) {
    wchar_t pattern[MAX_PATH + 64];
    swprintf(pattern, MAX_PATH + 64, L"%ls\\*", dir_path);
    WIN32_FIND_DATAW fd;
    HANDLE hf = FindFirstFileW(pattern, &fd);
    if (hf == INVALID_HANDLE_VALUE) return;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        char fname[260];
        wide_to_utf8(fd.cFileName, fname, sizeof fname);
        if (disk_virus_is_system_metadata_name(fname)) continue;
        if (fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) {
            wchar_t child[MAX_PATH + 128];
            swprintf(child, MAX_PATH + 128, L"%ls\\%ls", dir_path, fd.cFileName);
            unhide_single_path(child);
        }
    } while (FindNextFileW(hf, &fd));
    FindClose(hf);
}

bool disk_virus_clean_selected(const disk_virus_report *report, const bool *selected_flags,
                               size_t flag_count, bool enforce_non_system_volume,
                               disk_virus_clean_result *out) {
    if (!out) return false;
    memset(out, 0, sizeof *out);
    if (!report) {
        snprintf(out->error, sizeof out->error, "Invalid scan report.");
        return false;
    }

    for (size_t i = 0; i < report->count; ++i) {
        bool sel = (selected_flags && i < flag_count) ? selected_flags[i] : report->items[i].selected;
        if (!sel) continue;

        const disk_virus_finding *item = &report->items[i];
        if (!is_valid_clean_target_path(item->full_path, enforce_non_system_volume)) {
            out->failed_count++;
            continue;
        }

        wchar_t wpath[MAX_PATH + 128] = { 0 };
        if (!utf8_to_wide(item->full_path, wpath, MAX_PATH + 128) || !wpath[0]) {
            out->failed_count++;
            continue;
        }

        if (item->action == DISK_THREAT_ACTION_DELETE) {
            if (item->is_dir) {
                /* Safety invariant: never recursively delete user directories */
                out->failed_count++;
                continue;
            }
            SetFileAttributesW(wpath, FILE_ATTRIBUTE_NORMAL);
            if (DeleteFileW(wpath)) {
                out->threats_removed++;
                app_log_info("USB Virus Cleaner removed threat: %s", item->full_path);
            } else {
                out->failed_count++;
                app_log_warn("USB Virus Cleaner could not delete %s (err=%lu)",
                             item->full_path, (unsigned long)GetLastError());
            }
        } else if (item->action == DISK_THREAT_ACTION_UNHIDE) {
            if (unhide_single_path(wpath)) {
                if (item->is_dir) {
                    unhide_direct_children(wpath);
                }
                out->items_unhidden++;
                app_log_info("USB Virus Cleaner restored visibility: %s", item->full_path);
            } else {
                out->failed_count++;
            }
        }
    }

    if (out->threats_removed > 0 && out->items_unhidden > 0) {
        snprintf(out->summary, sizeof out->summary,
                 "Removed %zu threat%s and restored %zu hidden item%s%s.",
                 out->threats_removed, out->threats_removed == 1 ? "" : "s",
                 out->items_unhidden, out->items_unhidden == 1 ? "" : "s",
                 out->failed_count > 0 ? " (some locked items failed)" : "");
    } else if (out->threats_removed > 0) {
        snprintf(out->summary, sizeof out->summary,
                 "Removed %zu USB threat%s%s.",
                 out->threats_removed, out->threats_removed == 1 ? "" : "s",
                 out->failed_count > 0 ? " (some locked items failed)" : "");
    } else if (out->items_unhidden > 0) {
        snprintf(out->summary, sizeof out->summary,
                 "Restored visibility on %zu hidden file%s/folder%s.",
                 out->items_unhidden, out->items_unhidden == 1 ? "" : "s",
                 out->items_unhidden == 1 ? "" : "s");
    } else if (out->failed_count > 0) {
        snprintf(out->error, sizeof out->error,
                 "Could not modify %zu item(s) — check if the drive is write-protected or files are open.",
                 out->failed_count);
        return false;
    } else {
        snprintf(out->summary, sizeof out->summary, "No items were selected.");
    }

    return out->failed_count == 0 || (out->threats_removed + out->items_unhidden) > 0;
}

/* ---------------- Microsoft Defender Antivirus CLI Integration ---------------- */

static bool find_mpcmdrun_path(wchar_t *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = L'\0';
    wchar_t pf[MAX_PATH] = { 0 };
    if (GetEnvironmentVariableW(L"ProgramFiles", pf, MAX_PATH) > 0) {
        swprintf(out, cap, L"%ls\\Windows Defender\\MpCmdRun.exe", pf);
        DWORD a = GetFileAttributesW(out);
        if (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY)) {
            return true;
        }
    }
    swprintf(out, cap, L"C:\\Program Files\\Windows Defender\\MpCmdRun.exe");
    DWORD a = GetFileAttributesW(out);
    if (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY)) {
        return true;
    }
    out[0] = L'\0';
    return false;
}

bool disk_virus_defender_available(void) {
    wchar_t path[MAX_PATH];
    return find_mpcmdrun_path(path, MAX_PATH);
}

bool disk_virus_run_defender_scan(const char *target_path, const volatile bool *cancel_flag,
                                  disk_defender_result *out) {
    if (!out) return false;
    memset(out, 0, sizeof *out);

    wchar_t exe[MAX_PATH] = { 0 };
    if (!find_mpcmdrun_path(exe, MAX_PATH)) {
        snprintf(out->summary, sizeof out->summary,
                 "Microsoft Defender CLI (MpCmdRun.exe) was not found on this PC.");
        return false;
    }
    out->available = true;

    if (!target_path || !target_path[0] || strstr(target_path, "\"") != NULL) {
        snprintf(out->summary, sizeof out->summary, "Invalid target path for Defender scan.");
        return false;
    }
    wchar_t wtarget[MAX_PATH] = { 0 };
    if (!utf8_to_wide(target_path, wtarget, MAX_PATH)) {
        snprintf(out->summary, sizeof out->summary, "Invalid target path encoding.");
        return false;
    }

    /* Strip trailing backslash before closing quote so Windows CLI doesn't escape the quote */
    size_t tlen = wcslen(wtarget);
    if (tlen == 3 && wtarget[1] == L':' && wtarget[2] == L'\\') {
        /* Keep "E:\\" doubled as "E:\\" -> safer to pass E:\ without quotes! */
    }
    wchar_t cmd[MAX_PATH * 3];
    if (tlen >= 2 && wtarget[tlen - 1] == L'\\') {
        swprintf(cmd, MAX_PATH * 3, L"\"%ls\" -Scan -ScanType 3 -File \"%ls\\\"", exe, wtarget);
    } else {
        swprintf(cmd, MAX_PATH * 3, L"\"%ls\" -Scan -ScanType 3 -File \"%ls\"", exe, wtarget);
    }

    SECURITY_ATTRIBUTES sa = { .nLength = sizeof sa, .bInheritHandle = TRUE };
    HANDLE rd = NULL, wr = NULL;
    if (!CreatePipe(&rd, &wr, &sa, 0)) {
        snprintf(out->summary, sizeof out->summary, "Could not create pipe for Defender scan.");
        return false;
    }
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = wr;
    si.hStdError = wr;

    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof pi);
    BOOL started = CreateProcessW(NULL, cmd, NULL, NULL, TRUE,
                                  CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(wr);
    if (!started) {
        CloseHandle(rd);
        snprintf(out->summary, sizeof out->summary, "Could not launch Microsoft Defender scan.");
        return false;
    }

    char acc[2048] = { 0 };
    size_t acc_len = 0;
    char buf[512];
    for (;;) {
        DWORD avail = 0;
        if (PeekNamedPipe(rd, NULL, 0, NULL, &avail, NULL) && avail > 0) {
            DWORD got = 0;
            if (ReadFile(rd, buf, sizeof buf, &got, NULL) && got > 0) {
                size_t room = sizeof acc - 1 - acc_len;
                size_t take = got < room ? got : room;
                if (take > 0) {
                    memcpy(acc + acc_len, buf, take);
                    acc_len += take;
                    acc[acc_len] = '\0';
                }
            }
        } else {
            DWORD w = WaitForSingleObject(pi.hProcess, 80);
            if (w == WAIT_OBJECT_0) {
                for (;;) {
                    DWORD got = 0;
                    if (!ReadFile(rd, buf, sizeof buf, &got, NULL) || got == 0) break;
                    size_t room = sizeof acc - 1 - acc_len;
                    size_t take = got < room ? got : room;
                    if (take > 0) {
                        memcpy(acc + acc_len, buf, take);
                        acc_len += take;
                        acc[acc_len] = '\0';
                    }
                }
                break;
            }
            if (cancel_flag && *cancel_flag) {
                TerminateProcess(pi.hProcess, 1);
                WaitForSingleObject(pi.hProcess, 1000);
                CloseHandle(rd);
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
                snprintf(out->summary, sizeof out->summary, "Microsoft Defender scan cancelled.");
                return false;
            }
        }
    }

    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(rd);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    out->exit_code = (uint32_t)code;
    /* Trim trailing whitespace from detail */
    size_t dlen = acc_len < sizeof out->detail - 1 ? acc_len : sizeof out->detail - 1;
    memcpy(out->detail, acc, dlen);
    out->detail[dlen] = '\0';

    if (code == 0) {
        out->succeeded = true;
        out->threats_found = false;
        snprintf(out->summary, sizeof out->summary,
                 "Microsoft Defender finished scanning %s — no threats found.", target_path);
        return true;
    }
    if (code == 2) {
        out->succeeded = true;
        out->threats_found = true;
        snprintf(out->summary, sizeof out->summary,
                 "Microsoft Defender detected and quarantined/remediated threats on %s.", target_path);
        return true;
    }

    snprintf(out->summary, sizeof out->summary,
             "Microsoft Defender scan ended with code %lu (Defender may be disabled or managed by another antivirus).",
             (unsigned long)code);
    return false;
}
