#include "startup_model.h"
#include "winkit_common.h"
#include <yyjson.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- Dynamic List Implementation ---------------- */

#define DEFINE_LIST_OPS(ITEM_TYPE, LIST_TYPE)                                            \
    void LIST_TYPE##_init(LIST_TYPE *list) {                                             \
        if (!list) return;                                                               \
        list->items = NULL;                                                              \
        list->count = 0;                                                                 \
        list->capacity = 0;                                                              \
    }                                                                                    \
    void LIST_TYPE##_free(LIST_TYPE *list) {                                             \
        if (!list) return;                                                               \
        free(list->items);                                                               \
        list->items = NULL;                                                              \
        list->count = 0;                                                                 \
        list->capacity = 0;                                                              \
    }                                                                                    \
    bool LIST_TYPE##_push(LIST_TYPE *list, const ITEM_TYPE *item) {                      \
        if (!list || !item) return false;                                                \
        if (list->count >= list->capacity) {                                             \
            size_t next_cap = list->capacity ? list->capacity * 2 : 32;                  \
            ITEM_TYPE *grown = realloc(list->items, next_cap * sizeof(ITEM_TYPE));       \
            if (!grown) return false;                                                    \
            list->items = grown;                                                         \
            list->capacity = next_cap;                                                   \
        }                                                                                \
        list->items[list->count++] = *item;                                              \
        return true;                                                                     \
    }                                                                                    \
    bool LIST_TYPE##_copy(LIST_TYPE *dst, const LIST_TYPE *src) {                        \
        if (!dst || !src) return false;                                                  \
        dst->count = 0;                                                                  \
        if (src->count == 0) return true;                                                \
        if (dst->capacity < src->count) {                                                \
            ITEM_TYPE *grown = realloc(dst->items, src->count * sizeof(ITEM_TYPE));      \
            if (!grown) return false;                                                    \
            dst->items = grown;                                                          \
            dst->capacity = src->count;                                                  \
        }                                                                                \
        memcpy(dst->items, src->items, src->count * sizeof(ITEM_TYPE));                  \
        dst->count = src->count;                                                         \
        return true;                                                                     \
    }

DEFINE_LIST_OPS(startup_item, startup_item_list)
DEFINE_LIST_OPS(sched_task_item, sched_task_list)
DEFINE_LIST_OPS(win_service_item, win_service_list)
DEFINE_LIST_OPS(win_process_item, win_process_list)

#undef DEFINE_LIST_OPS

/* ---------------- Labels & Classification ---------------- */

const char *startup_source_label(startup_source src) {
    switch (src) {
    case STARTUP_SRC_HKCU_RUN:        return "Registry (User Run)";
    case STARTUP_SRC_HKCU_RUN_ONCE:   return "Registry (User RunOnce)";
    case STARTUP_SRC_HKLM_RUN:        return "Registry (Machine Run)";
    case STARTUP_SRC_HKLM_RUN_ONCE:   return "Registry (Machine RunOnce)";
    case STARTUP_SRC_HKLM_RUN32:      return "Registry (32-bit Run)";
    case STARTUP_SRC_HKLM_RUN_ONCE32: return "Registry (32-bit RunOnce)";
    case STARTUP_SRC_FOLDER_USER:     return "Startup Folder (User)";
    case STARTUP_SRC_FOLDER_COMMON:   return "Startup Folder (All Users)";
    case STARTUP_SRC_UWP:             return "Store App (UWP)";
    case STARTUP_SRC_WINLOGON:        return "Registry (Winlogon)";
    case STARTUP_SRC_IFEO:            return "Registry (IFEO Debugger)";
    case STARTUP_SRC_BHO:             return "Registry (Browser Helper Object)";
    default:                          return "Unknown";
    }
}

const char *startup_source_short_label(startup_source src) {
    switch (src) {
    case STARTUP_SRC_HKCU_RUN:        return "HKCU Run";
    case STARTUP_SRC_HKCU_RUN_ONCE:   return "HKCU Once";
    case STARTUP_SRC_HKLM_RUN:        return "HKLM Run";
    case STARTUP_SRC_HKLM_RUN_ONCE:   return "HKLM Once";
    case STARTUP_SRC_HKLM_RUN32:      return "HKLM 32-bit";
    case STARTUP_SRC_HKLM_RUN_ONCE32: return "HKLM32 Once";
    case STARTUP_SRC_FOLDER_USER:     return "User Folder";
    case STARTUP_SRC_FOLDER_COMMON:   return "All Users";
    case STARTUP_SRC_UWP:             return "Store App";
    case STARTUP_SRC_WINLOGON:        return "Winlogon";
    case STARTUP_SRC_IFEO:            return "IFEO";
    case STARTUP_SRC_BHO:             return "BHO";
    default:                          return "Other";
    }
}

bool startup_source_is_machine(startup_source src) {
    return src == STARTUP_SRC_HKLM_RUN ||
           src == STARTUP_SRC_HKLM_RUN_ONCE ||
           src == STARTUP_SRC_HKLM_RUN32 ||
           src == STARTUP_SRC_HKLM_RUN_ONCE32 ||
           src == STARTUP_SRC_FOLDER_COMMON ||
           src == STARTUP_SRC_WINLOGON ||
           src == STARTUP_SRC_IFEO ||
           src == STARTUP_SRC_BHO;
}

bool startup_source_is_registry(startup_source src) {
    return src == STARTUP_SRC_HKCU_RUN ||
           src == STARTUP_SRC_HKCU_RUN_ONCE ||
           src == STARTUP_SRC_HKLM_RUN ||
           src == STARTUP_SRC_HKLM_RUN_ONCE ||
           src == STARTUP_SRC_HKLM_RUN32 ||
           src == STARTUP_SRC_HKLM_RUN_ONCE32 ||
           src == STARTUP_SRC_WINLOGON ||
           src == STARTUP_SRC_IFEO ||
           src == STARTUP_SRC_BHO;
}

bool startup_source_is_folder(startup_source src) {
    return src == STARTUP_SRC_FOLDER_USER || src == STARTUP_SRC_FOLDER_COMMON;
}

bool startup_source_is_advanced_autorun(startup_source src) {
    return src == STARTUP_SRC_WINLOGON ||
           src == STARTUP_SRC_IFEO ||
           src == STARTUP_SRC_BHO;
}

bool startup_winlogon_is_nonstandard(const char *value_name, const char *value_data) {
    if (!value_name || !value_name[0]) return false;
    bool is_userinit = winkit_str_eq_ci(value_name, "Userinit");
    bool is_shell = winkit_str_eq_ci(value_name, "Shell");
    if (!is_userinit && !is_shell) return false;
    if (!value_data) return true;

    const char *p = value_data;
    while (*p && isspace((unsigned char)*p)) ++p;
    size_t len = strlen(p);
    while (len > 0 && isspace((unsigned char)p[len - 1])) --len;
    if (len == 0) return true;

    char buf[512];
    if (len >= sizeof buf) return true;
    memcpy(buf, p, len);
    buf[len] = '\0';

    if (is_userinit) {
        /* Standard Windows Userinit has one optional trailing comma (e.g. C:\Windows\system32\userinit.exe,). */
        if (len > 0 && buf[len - 1] == ',') {
            buf[--len] = '\0';
            while (len > 0 && isspace((unsigned char)buf[len - 1])) buf[--len] = '\0';
        }
        if (len == 0 || strchr(buf, ',') != NULL) return true;

        if (winkit_str_eq_ci(buf, "userinit.exe") ||
            winkit_str_eq_ci(buf, "%SystemRoot%\\System32\\userinit.exe") ||
            winkit_str_eq_ci(buf, "%windir%\\System32\\userinit.exe")) {
            return false;
        }
        if (len >= 3 && isalpha((unsigned char)buf[0]) && buf[1] == ':' &&
            winkit_str_eq_ci(buf + 2, "\\Windows\\System32\\userinit.exe")) {
            return false;
        }
        return true;
    }

    /* Shell */
    if (strchr(buf, ',') != NULL) return true;
    if (winkit_str_eq_ci(buf, "explorer.exe") ||
        winkit_str_eq_ci(buf, "%SystemRoot%\\explorer.exe") ||
        winkit_str_eq_ci(buf, "%windir%\\explorer.exe")) {
        return false;
    }
    if (len >= 3 && isalpha((unsigned char)buf[0]) && buf[1] == ':' &&
        winkit_str_eq_ci(buf + 2, "\\Windows\\explorer.exe")) {
        return false;
    }
    return true;
}

bool startup_sig_is_unsigned(winkit_sig_status status) {
    return status == WINKIT_SIG_UNSIGNED || status == WINKIT_SIG_INVALID;
}

const char *sched_state_label(sched_task_state st) {
    switch (st) {
    case SCHED_STATE_DISABLED: return "Disabled";
    case SCHED_STATE_QUEUED:   return "Queued";
    case SCHED_STATE_READY:    return "Ready";
    case SCHED_STATE_RUNNING:  return "Running";
    default:                   return "Unknown";
    }
}

const char *win_service_state_label(win_service_state st) {
    switch (st) {
    case SVC_STATE_STOPPED:          return "Stopped";
    case SVC_STATE_START_PENDING:    return "Starting";
    case SVC_STATE_STOP_PENDING:     return "Stopping";
    case SVC_STATE_RUNNING:          return "Running";
    case SVC_STATE_CONTINUE_PENDING: return "Resuming";
    case SVC_STATE_PAUSE_PENDING:    return "Pausing";
    case SVC_STATE_PAUSED:           return "Paused";
    default:                         return "Unknown";
    }
}

const char *win_service_start_label(win_service_start_type st) {
    switch (st) {
    case SVC_START_BOOT:         return "Boot";
    case SVC_START_SYSTEM:       return "System";
    case SVC_START_AUTO:         return "Automatic";
    case SVC_START_AUTO_DELAYED: return "Auto (Delayed)";
    case SVC_START_MANUAL:       return "Manual";
    case SVC_START_DISABLED:     return "Disabled";
    default:                     return "Unknown";
    }
}

/* ---------------- Executable Path & Command Line Helpers ---------------- */

static bool has_known_exec_ext_at(const char *s, size_t len) {
    static const char *const k_exts[] = {
        ".exe", ".com", ".bat", ".cmd", ".vbs", ".js", ".wsf",
        ".msc", ".scr", ".ps1", ".lnk", ".dll", ".cpl", ".msi"
    };
    for (size_t i = 0; i < sizeof k_exts / sizeof k_exts[0]; ++i) {
        size_t elen = strlen(k_exts[i]);
        if (len >= elen) {
            bool match = true;
            for (size_t k = 0; k < elen; ++k) {
                if (tolower((unsigned char)s[len - elen + k]) !=
                    tolower((unsigned char)k_exts[i][k])) {
                    match = false;
                    break;
                }
            }
            if (match) return true;
        }
    }
    return false;
}

bool startup_extract_exe_path(const char *command, char *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = '\0';
    if (!command) return false;

    const char *p = command;
    while (*p && isspace((unsigned char)*p)) ++p;
    if (!*p) return false;

    /* Strip Windows NT kernel path prefix \??\ if present (common in some services). */
    if (strncmp(p, "\\??\\", 4) == 0) {
        p += 4;
    }

    size_t len = 0;
    if (*p == '"') {
        ++p;
        const char *end = strchr(p, '"');
        len = end ? (size_t)(end - p) : strlen(p);
    } else {
        /* Unquoted command line: scan until whitespace after a recognized executable
         * extension so paths with spaces (like C:\Program Files\Foo\app.exe -arg) work. */
        const char *scan = p;
        const char *best_end = NULL;
        while (*scan) {
            if (isspace((unsigned char)*scan) || *scan == ',') {
                size_t seg_len = (size_t)(scan - p);
                if (has_known_exec_ext_at(p, seg_len)) {
                    best_end = scan;
                    break;
                }
            }
            ++scan;
        }
        if (best_end) {
            len = (size_t)(best_end - p);
        } else {
            size_t full_len = strlen(p);
            while (full_len > 0 && isspace((unsigned char)p[full_len - 1])) --full_len;
            if (has_known_exec_ext_at(p, full_len)) {
                len = full_len;
            } else {
                const char *sp = p;
                while (*sp && !isspace((unsigned char)*sp)) ++sp;
                len = (size_t)(sp - p);
            }
        }
    }

    while (len > 0 && isspace((unsigned char)p[len - 1])) --len;
    if (len == 0) return false;
    if (len >= cap) len = cap - 1;
    memcpy(out, p, len);
    out[len] = '\0';
    return true;
}

bool startup_build_command_line(const char *exe_path, const char *args, char *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = '\0';
    if (!exe_path) return false;

    while (*exe_path && isspace((unsigned char)*exe_path)) ++exe_path;
    size_t elen = strlen(exe_path);
    while (elen > 0 && isspace((unsigned char)exe_path[elen - 1])) --elen;
    if (elen == 0) return false;

    bool already_quoted = (elen >= 2 && exe_path[0] == '"' && exe_path[elen - 1] == '"');
    bool needs_quote = !already_quoted && (memchr(exe_path, ' ', elen) != NULL ||
                                           memchr(exe_path, '\t', elen) != NULL);

    const char *a = args ? args : "";
    while (*a && isspace((unsigned char)*a)) ++a;
    size_t alen = strlen(a);
    while (alen > 0 && isspace((unsigned char)a[alen - 1])) --alen;

    int n = 0;
    if (needs_quote) {
        if (alen > 0) {
            n = snprintf(out, cap, "\"%.*s\" %.*s", (int)elen, exe_path, (int)alen, a);
        } else {
            n = snprintf(out, cap, "\"%.*s\"", (int)elen, exe_path);
        }
    } else {
        if (alen > 0) {
            n = snprintf(out, cap, "%.*s %.*s", (int)elen, exe_path, (int)alen, a);
        } else {
            n = snprintf(out, cap, "%.*s", (int)elen, exe_path);
        }
    }
    return n > 0 && (size_t)n < cap;
}

/* ---------------- StartupApproved & UWP State Helpers ---------------- */

bool startup_approved_is_enabled(const uint8_t *data, size_t len) {
    if (!data || len < 4) return true;
    /* Task Manager uses an even first byte (0x02, 0x06, 0x00) for Enabled and
     * an odd first byte (0x03, 0x01, 0x07) for Disabled. */
    return (data[0] & 0x01u) == 0;
}

void startup_approved_build(bool enabled, uint64_t filetime_100ns, uint8_t out[12]) {
    if (!out) return;
    memset(out, 0, 12);
    if (enabled) {
        out[0] = 0x02;
    } else {
        out[0] = 0x03;
        for (int i = 0; i < 8; ++i) {
            out[4 + i] = (uint8_t)((filetime_100ns >> (i * 8)) & 0xFFu);
        }
    }
}

void startup_uwp_state_info(uint32_t state_dword, bool *enabled_out, bool *policy_locked_out) {
    bool enabled = false;
    bool locked = false;
    switch (state_dword) {
    case 0: /* Disabled */
    case 1: /* DisabledByUser */
        enabled = false;
        locked = false;
        break;
    case 2: /* Enabled */
        enabled = true;
        locked = false;
        break;
    case 3: /* DisabledByPolicy */
        enabled = false;
        locked = true;
        break;
    case 4: /* EnabledByPolicy */
        enabled = true;
        locked = true;
        break;
    default:
        enabled = (state_dword & 1u) == 0;
        locked = false;
        break;
    }
    if (enabled_out) *enabled_out = enabled;
    if (policy_locked_out) *policy_locked_out = locked;
}

/* ---------------- Safety Guards & Heuristics ---------------- */

static const char *const k_protected_services[] = {
    "RpcSs", "RpcEptMapper", "DcomLaunch", "LSM", "SamSs", "BrokerInfrastructure",
    "CoreMessagingRegistrar", "SystemEventsBroker", "StateRepository", "Power",
    "PlugPlay", "ProfSvc", "UserManager", "EventLog", "EventSystem", "CryptSvc",
    "BFE", "MpsSvc", "Dhcp", "Dnscache", "nsi", "netprofm", "NlaSvc", "Schedule",
    "Winmgmt", "LanmanWorkstation", "LanmanServer", "gpsvc", "KeyIso", "VaultSvc",
    "WinDefend", "WdNisSvc", "SecurityHealthService", "Sense", "mpsdrv",
    "TrustedInstaller", "wuauserv", "Appinfo", "Themes", "AudioSrv", "AudioEndpointBuilder",
    "FontCache", "TimeBrokerSvc", "DeviceInstall", "DsmSvc", "Wcmsvc", "wlidsvc",
    "ClipSVC", "LicenseManager", "sppsvc", "SgrmBroker", "SystemGuard", "Wininit",
};

bool startup_is_protected_service(const char *service_name) {
    if (!service_name || !service_name[0]) return false;
    for (size_t i = 0; i < sizeof k_protected_services / sizeof k_protected_services[0]; ++i) {
        if (winkit_str_eq_ci(service_name, k_protected_services[i])) return true;
    }
    return false;
}

static const char *const k_critical_processes[] = {
    "System", "System Idle Process", "Registry", "Memory Compression",
    "Secure System", "smss.exe", "csrss.exe", "wininit.exe", "winlogon.exe",
    "services.exe", "lsass.exe", "lsaiso.exe", "dwm.exe", "fontdrvhost.exe",
    "sihost.exe", "ntoskrnl.exe",
};

bool startup_is_critical_process(uint32_t pid, const char *exe_name) {
    if (pid == 0 || pid == 4) return true;
    if (!exe_name || !exe_name[0]) return false;
    for (size_t i = 0; i < sizeof k_critical_processes / sizeof k_critical_processes[0]; ++i) {
        if (winkit_str_eq_ci(exe_name, k_critical_processes[i])) return true;
    }
    return false;
}

bool startup_is_microsoft_publisher(const char *publisher, const char *path_or_folder) {
    if (publisher && publisher[0]) {
        if (winkit_str_contains_ci(publisher, "Microsoft") ||
            winkit_str_contains_ci(publisher, "Windows")) {
            return true;
        }
        return false;
    }
    if (path_or_folder && path_or_folder[0]) {
        if (winkit_str_starts_with_ci(path_or_folder, "\\Microsoft\\") ||
            winkit_str_eq_ci(path_or_folder, "\\Microsoft") ||
            winkit_str_contains_ci(path_or_folder, "\\Windows\\System32\\") ||
            winkit_str_contains_ci(path_or_folder, "\\Windows\\SysWOW64\\") ||
            winkit_str_contains_ci(path_or_folder, "\\Windows\\SystemApps\\") ||
            winkit_str_contains_ci(path_or_folder, "%SystemRoot%\\") ||
            winkit_str_contains_ci(path_or_folder, "%windir%\\") ||
            winkit_str_starts_with_ci(path_or_folder, "Microsoft.")) {
            return true;
        }
    }
    return false;
}

/* ---------------- Formatting Helpers ---------------- */

void startup_format_task_result(uint32_t code, char *out, size_t cap) {
    if (!out || cap == 0) return;
    switch (code) {
    case 0x00000000u: snprintf(out, cap, "0x0 (Success)"); break;
    case 0x00041300u: snprintf(out, cap, "Ready (0x41300)"); break;
    case 0x00041301u: snprintf(out, cap, "Running (0x41301)"); break;
    case 0x00041302u: snprintf(out, cap, "Disabled (0x41302)"); break;
    case 0x00041303u: snprintf(out, cap, "Never run (0x41303)"); break;
    case 0x00041304u: snprintf(out, cap, "No more runs (0x41304)"); break;
    case 0x00041306u: snprintf(out, cap, "Stopped by user (0x41306)"); break;
    case 0x00041325u: snprintf(out, cap, "Queued (0x41325)"); break;
    case 0x80070002u: snprintf(out, cap, "File not found (0x80070002)"); break;
    case 0x80070005u: snprintf(out, cap, "Access denied (0x80070005)"); break;
    case 0x800710E0u: snprintf(out, cap, "Refused (0x800710E0)"); break;
    default:          snprintf(out, cap, "0x%X", code); break;
    }
}

float startup_compute_cpu_percent(uint64_t proc_delta_100ns, uint64_t sys_total_delta_100ns) {
    if (sys_total_delta_100ns == 0 || proc_delta_100ns == 0) return 0.0f;
    double pct = (100.0 * (double)proc_delta_100ns) / (double)sys_total_delta_100ns;
    if (pct < 0.0) pct = 0.0;
    if (pct > 100.0) pct = 100.0;
    return (float)pct;
}

void startup_format_cpu_percent(float pct, bool valid, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (!valid) {
        snprintf(out, cap, "—");
        return;
    }
    if (pct < 0.05f) {
        snprintf(out, cap, "0.0%%");
    } else if (pct >= 99.95f) {
        snprintf(out, cap, "100%%");
    } else {
        snprintf(out, cap, "%.1f%%", (double)pct);
    }
}

void startup_format_cpu_time(uint64_t ms, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (ms == 0) {
        snprintf(out, cap, "0.0 s");
        return;
    }
    if (ms < 60000ull) {
        snprintf(out, cap, "%.1f s", (double)ms / 1000.0);
    } else if (ms < 3600000ull) {
        uint64_t secs = ms / 1000ull;
        snprintf(out, cap, "%llum %02llus",
                 (unsigned long long)(secs / 60ull),
                 (unsigned long long)(secs % 60ull));
    } else {
        uint64_t mins = ms / 60000ull;
        snprintf(out, cap, "%lluh %02llum",
                 (unsigned long long)(mins / 60ull),
                 (unsigned long long)(mins % 60ull));
    }
}

/* ---------------- Process Priority, Affinity & Tree Helpers ---------------- */

enum {
    WIN_PRIO_NORMAL       = 0x00000020u,
    WIN_PRIO_IDLE         = 0x00000040u,
    WIN_PRIO_HIGH         = 0x00000080u,
    WIN_PRIO_REALTIME     = 0x00000100u,
    WIN_PRIO_BELOW_NORMAL = 0x00004000u,
    WIN_PRIO_ABOVE_NORMAL = 0x00008000u,
};

const char *startup_priority_class_label(uint32_t priority_class) {
    switch (priority_class) {
    case WIN_PRIO_IDLE:         return "Idle";
    case WIN_PRIO_BELOW_NORMAL: return "Below Normal";
    case WIN_PRIO_NORMAL:       return "Normal";
    case WIN_PRIO_ABOVE_NORMAL: return "Above Normal";
    case WIN_PRIO_HIGH:         return "High";
    case WIN_PRIO_REALTIME:     return "Realtime";
    default:                    return "Unknown";
    }
}

bool startup_priority_class_is_allowed(uint32_t priority_class) {
    switch (priority_class) {
    case WIN_PRIO_IDLE:
    case WIN_PRIO_BELOW_NORMAL:
    case WIN_PRIO_NORMAL:
    case WIN_PRIO_ABOVE_NORMAL:
    case WIN_PRIO_HIGH:
        return true;
    default:
        return false;
    }
}

int startup_priority_class_to_index(uint32_t priority_class) {
    switch (priority_class) {
    case WIN_PRIO_IDLE:         return 0;
    case WIN_PRIO_BELOW_NORMAL: return 1;
    case WIN_PRIO_NORMAL:       return 2;
    case WIN_PRIO_ABOVE_NORMAL: return 3;
    case WIN_PRIO_HIGH:         return 4;
    case WIN_PRIO_REALTIME:     return 4;
    default:                    return 2;
    }
}

uint32_t startup_index_to_priority_class(int index) {
    switch (index) {
    case 0:  return WIN_PRIO_IDLE;
    case 1:  return WIN_PRIO_BELOW_NORMAL;
    case 2:  return WIN_PRIO_NORMAL;
    case 3:  return WIN_PRIO_ABOVE_NORMAL;
    case 4:  return WIN_PRIO_HIGH;
    default: return WIN_PRIO_NORMAL;
    }
}

bool startup_affinity_mask_is_valid(uint64_t requested_mask, uint64_t system_mask) {
    if (system_mask == 0 || requested_mask == 0) return false;
    return (requested_mask & ~system_mask) == 0;
}

uint32_t startup_affinity_mask_count_cores(uint64_t mask) {
    uint32_t count = 0;
    while (mask != 0) {
        mask &= (mask - 1ULL);
        count++;
    }
    return count;
}

void startup_format_affinity_mask(uint64_t proc_mask, uint64_t sys_mask, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (proc_mask == 0) {
        snprintf(out, cap, "—");
        return;
    }
    uint32_t sel = startup_affinity_mask_count_cores(proc_mask);
    uint32_t total = startup_affinity_mask_count_cores(sys_mask);
    if (sys_mask != 0 && (proc_mask & sys_mask) == sys_mask) {
        snprintf(out, cap, "All %u core%s", total, total == 1u ? "" : "s");
    } else if (total > 0) {
        snprintf(out, cap, "%u / %u cores (0x%llX)",
                 sel, total, (unsigned long long)proc_mask);
    } else {
        snprintf(out, cap, "%u core%s (0x%llX)",
                 sel, sel == 1u ? "" : "s", (unsigned long long)proc_mask);
    }
}

size_t startup_collect_descendant_pids(const startup_pid_node *nodes, size_t node_count,
                                       uint32_t root_pid, uint32_t self_pid,
                                       uint32_t *out_pids, size_t out_cap) {
    if (!nodes || node_count == 0 || !out_pids || out_cap == 0) return 0;
    if (root_pid == 0 || root_pid == 4 || root_pid == self_pid) return 0;

    bool found_root = false;
    for (size_t i = 0; i < node_count; ++i) {
        if (nodes[i].pid == root_pid) {
            if (startup_is_critical_process(nodes[i].pid, nodes[i].name)) {
                return 0;
            }
            found_root = true;
            break;
        }
    }
    if (!found_root) return 0;

    size_t count = 0;
    out_pids[count++] = root_pid;

    for (size_t q = 0; q < count && count < out_cap; ++q) {
        uint32_t cur = out_pids[q];
        for (size_t i = 0; i < node_count && count < out_cap; ++i) {
            uint32_t cpid = nodes[i].pid;
            if (nodes[i].parent_pid != cur) continue;
            if (cpid == 0 || cpid == 4 || cpid == self_pid || cpid == cur) continue;
            if (startup_is_critical_process(cpid, nodes[i].name)) continue;

            bool seen = false;
            for (size_t k = 0; k < count; ++k) {
                if (out_pids[k] == cpid) {
                    seen = true;
                    break;
                }
            }
            if (!seen) {
                out_pids[count++] = cpid;
            }
        }
    }

    /* Reverse so deepest descendants are terminated before their parents and root last. */
    for (size_t lo = 0, hi = count - 1; lo < hi; ++lo, --hi) {
        uint32_t tmp = out_pids[lo];
        out_pids[lo] = out_pids[hi];
        out_pids[hi] = tmp;
    }

    return count;
}

/* ---------------- JSON Snapshot Export ---------------- */

char *startup_export_snapshot_json(const startup_item_list *startups,
                                   const sched_task_list *tasks,
                                   const win_service_list *services,
                                   const win_process_list *processes) {
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    if (!doc) return NULL;
    yyjson_mut_val *root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);

    yyjson_mut_obj_add_int(doc, root, "schema_version", 1);

    yyjson_mut_val *arr_startup = yyjson_mut_arr(doc);
    yyjson_mut_obj_add_val(doc, root, "startup_entries", arr_startup);
    if (startups) {
        for (size_t i = 0; i < startups->count; ++i) {
            const startup_item *it = &startups->items[i];
            yyjson_mut_val *o = yyjson_mut_obj(doc);
            yyjson_mut_obj_add_str(doc, o, "name", it->name);
            yyjson_mut_obj_add_str(doc, o, "source", startup_source_label(it->source));
            yyjson_mut_obj_add_bool(doc, o, "enabled", it->enabled);
            yyjson_mut_obj_add_str(doc, o, "publisher", it->publisher);
            yyjson_mut_obj_add_str(doc, o, "location", it->location);
            yyjson_mut_obj_add_str(doc, o, "command", it->command);
            yyjson_mut_obj_add_str(doc, o, "target_path", it->target_path);
            yyjson_mut_obj_add_bool(doc, o, "target_missing", it->target_missing);
            yyjson_mut_obj_add_bool(doc, o, "is_nonstandard", it->is_nonstandard);
            yyjson_mut_obj_add_str(doc, o, "sig_status", winkit_sig_status_label(it->sig_status));
            yyjson_mut_obj_add_str(doc, o, "sig_signer", it->sig_signer);
            yyjson_mut_arr_append(arr_startup, o);
        }
    }

    yyjson_mut_val *arr_tasks = yyjson_mut_arr(doc);
    yyjson_mut_obj_add_val(doc, root, "scheduled_tasks", arr_tasks);
    if (tasks) {
        for (size_t i = 0; i < tasks->count; ++i) {
            const sched_task_item *t = &tasks->items[i];
            yyjson_mut_val *o = yyjson_mut_obj(doc);
            yyjson_mut_obj_add_str(doc, o, "name", t->name);
            yyjson_mut_obj_add_str(doc, o, "path", t->full_path);
            yyjson_mut_obj_add_str(doc, o, "state", sched_state_label(t->state));
            yyjson_mut_obj_add_bool(doc, o, "enabled", t->enabled);
            yyjson_mut_obj_add_str(doc, o, "author", t->author);
            yyjson_mut_obj_add_str(doc, o, "triggers", t->triggers);
            yyjson_mut_obj_add_str(doc, o, "command", t->command);
            yyjson_mut_obj_add_str(doc, o, "arguments", t->arguments);
            yyjson_mut_obj_add_str(doc, o, "last_run", t->last_run);
            yyjson_mut_obj_add_str(doc, o, "next_run", t->next_run);
            yyjson_mut_obj_add_uint(doc, o, "last_result", t->last_result);
            yyjson_mut_obj_add_str(doc, o, "sig_status", winkit_sig_status_label(t->sig_status));
            yyjson_mut_obj_add_str(doc, o, "sig_signer", t->sig_signer);
            yyjson_mut_arr_append(arr_tasks, o);
        }
    }

    yyjson_mut_val *arr_svcs = yyjson_mut_arr(doc);
    yyjson_mut_obj_add_val(doc, root, "services", arr_svcs);
    if (services) {
        for (size_t i = 0; i < services->count; ++i) {
            const win_service_item *s = &services->items[i];
            yyjson_mut_val *o = yyjson_mut_obj(doc);
            yyjson_mut_obj_add_str(doc, o, "name", s->name);
            yyjson_mut_obj_add_str(doc, o, "display_name", s->display_name);
            yyjson_mut_obj_add_str(doc, o, "state", win_service_state_label(s->state));
            yyjson_mut_obj_add_str(doc, o, "startup_type", win_service_start_label(s->start_type));
            yyjson_mut_obj_add_uint(doc, o, "pid", s->pid);
            yyjson_mut_obj_add_str(doc, o, "account", s->account);
            yyjson_mut_obj_add_str(doc, o, "publisher", s->publisher);
            yyjson_mut_obj_add_str(doc, o, "binary_path", s->binary_path);
            yyjson_mut_obj_add_str(doc, o, "sig_status", winkit_sig_status_label(s->sig_status));
            yyjson_mut_obj_add_str(doc, o, "sig_signer", s->sig_signer);
            yyjson_mut_arr_append(arr_svcs, o);
        }
    }

    yyjson_mut_val *arr_procs = yyjson_mut_arr(doc);
    yyjson_mut_obj_add_val(doc, root, "processes", arr_procs);
    if (processes) {
        for (size_t i = 0; i < processes->count; ++i) {
            const win_process_item *p = &processes->items[i];
            yyjson_mut_val *o = yyjson_mut_obj(doc);
            yyjson_mut_obj_add_uint(doc, o, "pid", p->pid);
            yyjson_mut_obj_add_uint(doc, o, "parent_pid", p->parent_pid);
            yyjson_mut_obj_add_str(doc, o, "name", p->name);
            yyjson_mut_obj_add_uint(doc, o, "threads", p->thread_count);
            yyjson_mut_obj_add_real(doc, o, "cpu_percent", p->has_cpu_percent ? (double)p->cpu_percent : 0.0);
            yyjson_mut_obj_add_uint(doc, o, "cpu_time_ms", p->cpu_time_ms);
            yyjson_mut_obj_add_uint(doc, o, "working_set_bytes", p->working_set_bytes);
            yyjson_mut_obj_add_uint(doc, o, "private_bytes", p->private_bytes);
            yyjson_mut_obj_add_str(doc, o, "priority", startup_priority_class_label(p->priority_class));
            yyjson_mut_obj_add_uint(doc, o, "affinity_mask", p->affinity_mask);
            yyjson_mut_obj_add_str(doc, o, "publisher", p->publisher);
            yyjson_mut_obj_add_str(doc, o, "image_path", p->image_path);
            yyjson_mut_obj_add_str(doc, o, "sig_status", winkit_sig_status_label(p->sig_status));
            yyjson_mut_obj_add_str(doc, o, "sig_signer", p->sig_signer);
            yyjson_mut_arr_append(arr_procs, o);
        }
    }

    char *json = yyjson_mut_write(doc, YYJSON_WRITE_PRETTY, NULL);
    yyjson_mut_doc_free(doc);
    return json;
}
