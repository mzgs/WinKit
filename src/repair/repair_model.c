#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0600
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif

#include <windows.h>
#include <cui/cui.h>
#include <yyjson.h>
#include "repair_model.h"
#include "winkit_common.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static const repair_task_def k_repair_tasks[REPAIR_TASK_COUNT] = {
    {
        .id = REPAIR_TASK_DISM_CHECK,
        .slug = "dism_check",
        .name = "DISM CheckHealth",
        .description = "Fast read-only check for whether Windows has flagged the component store as corrupted.",
        .command_preview = "dism.exe /Online /Cleanup-Image /CheckHealth",
        .duration_hint = "~5 sec",
        .category = REPAIR_CAT_INTEGRITY,
        .risk = REPAIR_RISK_SAFE,
        .needs_admin = true,
        .needs_confirm = false,
        .recommends_reboot = false,
    },
    {
        .id = REPAIR_TASK_DISM_SCAN,
        .slug = "dism_scan",
        .name = "DISM ScanHealth",
        .description = "Deep read-only scan of the Windows component store (WinSxS) to detect image corruption.",
        .command_preview = "dism.exe /Online /Cleanup-Image /ScanHealth",
        .duration_hint = "2–5 min",
        .category = REPAIR_CAT_INTEGRITY,
        .risk = REPAIR_RISK_SAFE,
        .needs_admin = true,
        .needs_confirm = false,
        .recommends_reboot = false,
    },
    {
        .id = REPAIR_TASK_DISM_RESTORE,
        .slug = "dism_restore",
        .name = "DISM RestoreHealth",
        .description = "Repairs corrupted Windows component store files using Windows Update servicing sources.",
        .command_preview = "dism.exe /Online /Cleanup-Image /RestoreHealth",
        .duration_hint = "5–15 min",
        .category = REPAIR_CAT_INTEGRITY,
        .risk = REPAIR_RISK_MODERATE,
        .needs_admin = true,
        .needs_confirm = false,
        .recommends_reboot = false,
    },
    {
        .id = REPAIR_TASK_SFC_SCANNOW,
        .slug = "sfc_scannow",
        .name = "System File Checker (sfc /scannow)",
        .description = "Scans all protected Windows system files and automatically replaces damaged versions from the cache.",
        .command_preview = "sfc.exe /scannow",
        .duration_hint = "3–10 min",
        .category = REPAIR_CAT_INTEGRITY,
        .risk = REPAIR_RISK_SAFE,
        .needs_admin = true,
        .needs_confirm = false,
        .recommends_reboot = false,
    },
    {
        .id = REPAIR_TASK_FULL_INTEGRITY,
        .slug = "full_integrity",
        .name = "Full Integrity Repair (DISM + SFC)",
        .description = "Runs DISM /RestoreHealth to repair the component image first, then runs sfc /scannow to verify and restore OS files.",
        .command_preview = "dism /Online /Cleanup-Image /RestoreHealth && sfc /scannow",
        .duration_hint = "10–20 min",
        .category = REPAIR_CAT_INTEGRITY,
        .risk = REPAIR_RISK_MODERATE,
        .needs_admin = true,
        .needs_confirm = false,
        .recommends_reboot = false,
    },
    {
        .id = REPAIR_TASK_WU_RESET,
        .slug = "wu_reset",
        .name = "Reset Windows Update Cache & Services",
        .description = "Stops wuauserv, cryptsvc, bits, and msiserver, resets SoftwareDistribution and catroot2 caches (backing up old folders), and restarts services.",
        .command_preview = "stop wuauserv/bits/cryptsvc/msiserver -> reset SoftwareDistribution & catroot2 -> start services",
        .duration_hint = "~20 sec",
        .category = REPAIR_CAT_UPDATE,
        .risk = REPAIR_RISK_DISRUPTIVE,
        .needs_admin = true,
        .needs_confirm = true,
        .recommends_reboot = true,
    },
    {
        .id = REPAIR_TASK_NET_FLUSH_DNS,
        .slug = "net_flush_dns",
        .name = "Flush DNS Resolver Cache",
        .description = "Clears cached DNS lookups to fix stale hostnames or website resolution issues.",
        .command_preview = "ipconfig.exe /flushdns",
        .duration_hint = "Instant",
        .category = REPAIR_CAT_NETWORK,
        .risk = REPAIR_RISK_SAFE,
        .needs_admin = false,
        .needs_confirm = false,
        .recommends_reboot = false,
    },
    {
        .id = REPAIR_TASK_NET_RENEW_IP,
        .slug = "net_renew_ip",
        .name = "Release & Renew IP Address",
        .description = "Releases the current DHCP lease and requests a fresh IP configuration (causes a brief disconnect).",
        .command_preview = "ipconfig.exe /release && ipconfig.exe /renew",
        .duration_hint = "~5 sec",
        .category = REPAIR_CAT_NETWORK,
        .risk = REPAIR_RISK_MODERATE,
        .needs_admin = false,
        .needs_confirm = true,
        .recommends_reboot = false,
    },
    {
        .id = REPAIR_TASK_NET_STACK_RESET,
        .slug = "net_stack_reset",
        .name = "Full Network Stack Reset (Winsock / TCP-IP / DNS)",
        .description = "Resets the Winsock catalog, TCP/IP protocol stack, and DNS cache to fix broken networking. Reboot recommended afterward.",
        .command_preview = "ipconfig /flushdns && netsh winsock reset && netsh int ip reset",
        .duration_hint = "~10 sec",
        .category = REPAIR_CAT_NETWORK,
        .risk = REPAIR_RISK_DISRUPTIVE,
        .needs_admin = true,
        .needs_confirm = true,
        .recommends_reboot = true,
    },
    {
        .id = REPAIR_TASK_ICON_THUMB_CACHE,
        .slug = "icon_thumb_cache",
        .name = "Rebuild Icon & Thumbnail Cache",
        .description = "Restarts Windows Explorer and clears corrupted IconCache.db, iconcache_*.db, and thumbcache_*.db files to fix blank or broken icons.",
        .command_preview = "stop explorer.exe -> delete iconcache_*.db & thumbcache_*.db -> start explorer.exe",
        .duration_hint = "~5 sec",
        .category = REPAIR_CAT_SHELL,
        .risk = REPAIR_RISK_MODERATE,
        .needs_admin = false,
        .needs_confirm = true,
        .recommends_reboot = false,
    },
    {
        .id = REPAIR_TASK_PRINT_SPOOLER,
        .slug = "print_spooler_reset",
        .name = "Clear Stuck Print Spooler Queue",
        .description = "Stops the Print Spooler service, removes stuck print job files from System32\\spool\\PRINTERS, and restarts the service.",
        .command_preview = "stop Spooler -> delete %SystemRoot%\\System32\\spool\\PRINTERS\\* -> start Spooler",
        .duration_hint = "~5 sec",
        .category = REPAIR_CAT_SHELL,
        .risk = REPAIR_RISK_MODERATE,
        .needs_admin = true,
        .needs_confirm = true,
        .recommends_reboot = false,
    },
    {
        .id = REPAIR_TASK_STORE_CACHE,
        .slug = "store_cache_reset",
        .name = "Reset Microsoft Store & WinGet Cache",
        .description = "Clears the Microsoft Store local cache (wsreset.exe with timeout guard) and refreshes WinGet package sources.",
        .command_preview = "clear Store LocalCache -> wsreset.exe -> winget source update",
        .duration_hint = "~15 sec",
        .category = REPAIR_CAT_UPDATE,
        .risk = REPAIR_RISK_SAFE,
        .needs_admin = false,
        .needs_confirm = false,
        .recommends_reboot = false,
    },
    {
        .id = REPAIR_TASK_TIME_SYNC,
        .slug = "time_sync",
        .name = "Force Windows Time (NTP) Sync",
        .description = "Starts the Windows Time service (w32time) if stopped and forces an NTP clock resync to resolve clock skew and TLS/certificate errors.",
        .command_preview = "start w32time -> w32tm.exe /resync /force",
        .duration_hint = "~5 sec",
        .category = REPAIR_CAT_SHELL,
        .risk = REPAIR_RISK_SAFE,
        .needs_admin = true,
        .needs_confirm = false,
        .recommends_reboot = false,
    },
    {
        .id = REPAIR_TASK_CHKDSK_CHECK,
        .slug = "chkdsk_check",
        .name = "Check System Drive Integrity & Dirty Bit",
        .description = "Queries the NTFS dirty bit and runs a safe read-only CHKDSK verification on the Windows system drive without forcing a reboot.",
        .command_preview = "fsutil.exe dirty query C: && chkdsk.exe C:",
        .duration_hint = "1–3 min",
        .category = REPAIR_CAT_INTEGRITY,
        .risk = REPAIR_RISK_SAFE,
        .needs_admin = true,
        .needs_confirm = false,
        .recommends_reboot = false,
    },
};

size_t repair_task_count(void) {
    return (size_t)REPAIR_TASK_COUNT;
}

const repair_task_def *repair_task_get(size_t index) {
    if (index >= (size_t)REPAIR_TASK_COUNT) return NULL;
    return &k_repair_tasks[index];
}

int repair_task_find(const char *slug) {
    if (!slug || !slug[0]) return -1;
    for (size_t i = 0; i < (size_t)REPAIR_TASK_COUNT; ++i) {
        if (winkit_str_eq_ci(k_repair_tasks[i].slug, slug)) return (int)i;
    }
    return -1;
}

const char *repair_category_label(repair_category cat) {
    switch (cat) {
    case REPAIR_CAT_INTEGRITY: return "System Integrity";
    case REPAIR_CAT_UPDATE:    return "Windows Update";
    case REPAIR_CAT_NETWORK:   return "Network Stack";
    case REPAIR_CAT_SHELL:     return "Shell & System";
    default:                   return "Repair";
    }
}

const char *repair_category_icon(repair_category cat) {
    switch (cat) {
    case REPAIR_CAT_INTEGRITY: return CUI_ICON_SHIELD;
    case REPAIR_CAT_UPDATE:    return CUI_ICON_REFRESH_CW;
    case REPAIR_CAT_NETWORK:   return CUI_ICON_WIFI;
    case REPAIR_CAT_SHELL:     return CUI_ICON_SETTINGS;
    default:                   return CUI_ICON_SHIELD;
    }
}

const char *repair_risk_label(repair_risk risk) {
    switch (risk) {
    case REPAIR_RISK_SAFE:       return "Safe";
    case REPAIR_RISK_MODERATE:   return "Moderate";
    case REPAIR_RISK_DISRUPTIVE: return "Reset";
    default:                     return "Safe";
    }
}

const char *repair_rp_type_label(uint32_t rp_type) {
    switch (rp_type) {
    case 0:  return "App Install";
    case 1:  return "App Uninstall";
    case 6:  return "System Restore";
    case 7:  return "Manual / Checkpoint";
    case 10: return "Device Driver";
    case 12: return "Modify Settings";
    case 13: return "Cancelled Op";
    case 16: return "Windows Update";
    default: return "System Point";
    }
}

/* ---------------- Restore Point list lifecycle ---------------- */

void repair_rp_list_init(repair_restore_point_list *list) {
    if (!list) return;
    memset(list, 0, sizeof *list);
}

void repair_rp_list_free(repair_restore_point_list *list) {
    if (!list) return;
    free(list->items);
    memset(list, 0, sizeof *list);
}

bool repair_rp_list_push(repair_restore_point_list *list, const repair_restore_point *rp) {
    if (!list || !rp) return false;
    if (list->count >= list->cap) {
        size_t ncap = list->cap ? list->cap * 2 : 16;
        repair_restore_point *next = realloc(list->items, ncap * sizeof *next);
        if (!next) return false;
        list->items = next;
        list->cap = ncap;
    }
    list->items[list->count++] = *rp;
    return true;
}

bool repair_rp_list_copy(repair_restore_point_list *dst, const repair_restore_point_list *src) {
    if (!dst || !src) return false;
    dst->count = 0;
    if (src->count == 0) return true;
    if (src->count > dst->cap) {
        repair_restore_point *next = realloc(dst->items, src->count * sizeof *next);
        if (!next) return false;
        dst->items = next;
        dst->cap = src->count;
    }
    memcpy(dst->items, src->items, src->count * sizeof *src->items);
    dst->count = src->count;
    return true;
}

/* ---------------- Timestamp & JSON parsers ---------------- */

bool repair_format_timestamp(const char *raw, char *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = '\0';
    if (!raw || !raw[0]) return false;

    /* 1. .NET / PowerShell JSON epoch format: /Date(1734500000000)/ or /Date(1734500000000+0300)/ */
    if (strncmp(raw, "/Date(", 6) == 0) {
        char *end = NULL;
        long long ms = strtoll(raw + 6, &end, 10);
        if (end && end != raw + 6 && ms > 0) {
            time_t sec = (time_t)(ms / 1000LL);
            struct tm local_tm;
            if (localtime_s(&local_tm, &sec) == 0) {
                snprintf(out, cap, "%04d-%02d-%02d %02d:%02d",
                         local_tm.tm_year + 1900, local_tm.tm_mon + 1, local_tm.tm_mday,
                         local_tm.tm_hour, local_tm.tm_min);
                return true;
            }
        }
    }

    /* 2. WMI DMTF format: YYYYMMDDHHMMSS.ffffff+zzz (14 leading digits) */
    bool dmtf = true;
    for (int i = 0; i < 14; ++i) {
        if (!isdigit((unsigned char)raw[i])) {
            dmtf = false;
            break;
        }
    }
    if (dmtf) {
        int y = (raw[0] - '0') * 1000 + (raw[1] - '0') * 100 + (raw[2] - '0') * 10 + (raw[3] - '0');
        int mo = (raw[4] - '0') * 10 + (raw[5] - '0');
        int d = (raw[6] - '0') * 10 + (raw[7] - '0');
        int h = (raw[8] - '0') * 10 + (raw[9] - '0');
        int mi = (raw[10] - '0') * 10 + (raw[11] - '0');
        if (y >= 1990 && y <= 2200 && mo >= 1 && mo <= 12 && d >= 1 && d <= 31 &&
            h >= 0 && h <= 23 && mi >= 0 && mi <= 59) {
            snprintf(out, cap, "%04d-%02d-%02d %02d:%02d", y, mo, d, h, mi);
            return true;
        }
    }

    /* 3. ISO 8601 format: YYYY-MM-DDTHH:MM:SS... or YYYY-MM-DD HH:MM... */
    if (strlen(raw) >= 16 &&
        isdigit((unsigned char)raw[0]) && isdigit((unsigned char)raw[3]) &&
        raw[4] == '-' && raw[7] == '-' && (raw[10] == 'T' || raw[10] == ' ') &&
        raw[13] == ':') {
        snprintf(out, cap, "%.10s %.5s", raw, raw + 11);
        return true;
    }

    snprintf(out, cap, "%s", raw);
    return true;
}

static uint32_t json_get_u32(yyjson_val *obj, const char *key) {
    yyjson_val *v = yyjson_obj_get(obj, key);
    if (!v) return 0;
    if (yyjson_is_uint(v)) return (uint32_t)yyjson_get_uint(v);
    if (yyjson_is_sint(v)) {
        int64_t s = yyjson_get_sint(v);
        return s >= 0 ? (uint32_t)s : 0;
    }
    if (yyjson_is_str(v)) {
        const char *s = yyjson_get_str(v);
        return s ? (uint32_t)strtoul(s, NULL, 10) : 0;
    }
    return 0;
}

static void parse_single_rp(yyjson_val *obj, repair_restore_point_list *out) {
    if (!yyjson_is_obj(obj)) return;
    uint32_t seq = json_get_u32(obj, "SequenceNumber");
    if (seq == 0) return;

    repair_restore_point rp;
    memset(&rp, 0, sizeof rp);
    rp.sequence_number = seq;
    rp.restore_point_type = json_get_u32(obj, "RestorePointType");
    rp.event_type = json_get_u32(obj, "EventType");

    yyjson_val *desc = yyjson_obj_get(obj, "Description");
    if (yyjson_is_str(desc) && yyjson_get_str(desc)) {
        snprintf(rp.description, sizeof rp.description, "%s", yyjson_get_str(desc));
    } else {
        snprintf(rp.description, sizeof rp.description, "Restore Point #%u", seq);
    }

    yyjson_val *ct = yyjson_obj_get(obj, "CreationTime");
    if (yyjson_is_str(ct) && yyjson_get_str(ct)) {
        snprintf(rp.raw_time, sizeof rp.raw_time, "%s", yyjson_get_str(ct));
        repair_format_timestamp(rp.raw_time, rp.created_display, sizeof rp.created_display);
    } else {
        snprintf(rp.created_display, sizeof rp.created_display, "—");
    }

    (void)repair_rp_list_push(out, &rp);
}

static int cmp_rp_desc(const void *pa, const void *pb) {
    const repair_restore_point *a = pa;
    const repair_restore_point *b = pb;
    if (a->sequence_number > b->sequence_number) return -1;
    if (a->sequence_number < b->sequence_number) return 1;
    return 0;
}

bool repair_parse_restore_points_json(const char *json, repair_restore_point_list *out) {
    if (!out) return false;
    out->count = 0;
    if (!json) return false;

    const char *p = json;
    /* Skip UTF-8 BOM and leading whitespace */
    if ((unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBB && (unsigned char)p[2] == 0xBF) {
        p += 3;
    }
    while (*p && isspace((unsigned char)*p)) ++p;
    if (*p == '\0') return true; /* Empty output means 0 restore points */

    /* Locate JSON start in case PowerShell printed preamble lines */
    const char *start = p;
    while (*start && *start != '[' && *start != '{') ++start;
    if (!*start) return false;

    yyjson_doc *doc = yyjson_read(start, strlen(start), YYJSON_READ_ALLOW_BOM);
    if (!doc) return false;

    yyjson_val *root = yyjson_doc_get_root(doc);
    if (yyjson_is_arr(root)) {
        size_t idx = 0, max = 0;
        yyjson_val *item = NULL;
        yyjson_arr_foreach(root, idx, max, item) {
            parse_single_rp(item, out);
        }
    } else if (yyjson_is_obj(root)) {
        parse_single_rp(root, out);
    } else {
        yyjson_doc_free(doc);
        return false;
    }

    yyjson_doc_free(doc);

    if (out->count > 1) {
        qsort(out->items, out->count, sizeof *out->items, cmp_rp_desc);
    }
    return true;
}

/* ---------------- Shadow Storage parser ---------------- */

static void trim_copy(const char *s, size_t len, char *out, size_t cap) {
    if (!out || cap == 0) return;
    while (len > 0 && isspace((unsigned char)*s)) { ++s; --len; }
    while (len > 0 && isspace((unsigned char)s[len - 1])) --len;
    if (len >= cap) len = cap - 1;
    if (len > 0) memcpy(out, s, len);
    out[len] = '\0';
}

bool repair_parse_shadow_storage(const char *vss_output, repair_protection_info *out) {
    if (!out) return false;
    if (!vss_output || !vss_output[0]) return false;

    out->queried = true;
    const char *p = vss_output;
    while (*p) {
        const char *line_start = p;
        while (*p && *p != '\n' && *p != '\r') ++p;
        size_t line_len = (size_t)(p - line_start);
        while (*p == '\r' || *p == '\n') ++p;

        if (line_len == 0) continue;
        char line[256];
        size_t copy_len = line_len < sizeof line - 1 ? line_len : sizeof line - 1;
        memcpy(line, line_start, copy_len);
        line[copy_len] = '\0';

        const char *colon = strchr(line, ':');
        if (!colon) continue;
        const char *val = colon + 1;
        size_t vlen = strlen(val);

        if (winkit_str_contains_ci(line, "Used Shadow Copy Storage")) {
            trim_copy(val, vlen, out->used_text, sizeof out->used_text);
            out->has_shadow_storage = true;
        } else if (winkit_str_contains_ci(line, "Allocated Shadow Copy Storage")) {
            trim_copy(val, vlen, out->allocated_text, sizeof out->allocated_text);
            out->has_shadow_storage = true;
        } else if (winkit_str_contains_ci(line, "Maximum Shadow Copy Storage")) {
            trim_copy(val, vlen, out->max_text, sizeof out->max_text);
            out->has_shadow_storage = true;
        }
    }
    return out->has_shadow_storage;
}

/* ---------------- Process Output UTF-16LE / UTF-8 Decoder ---------------- */

static bool looks_like_utf16le(const uint8_t *raw, size_t len) {
    if (!raw || len < 2) return false;
    if (raw[0] == 0xFF && raw[1] == 0xFE) return true; /* UTF-16LE BOM */
    if ((len & 1) != 0 && len < 4) return false;

    /* Count odd-index NUL bytes paired with printable/whitespace even-index bytes
     * (classic sfc.exe redirected stdout pattern: 'B', 0x00, 'e', 0x00, ...). */
    size_t pairs = len / 2;
    size_t sample = pairs > 64 ? 64 : pairs;
    size_t ascii_wide = 0;
    size_t nul_odd = 0;
    for (size_t i = 0; i < sample; ++i) {
        uint8_t lo = raw[i * 2];
        uint8_t hi = raw[i * 2 + 1];
        if (hi == 0x00) {
            nul_odd++;
            if (lo >= 0x20 && lo <= 0x7E) ascii_wide++;
            else if (lo == '\r' || lo == '\n' || lo == '\t') ascii_wide++;
        }
    }
    return sample >= 2 && nul_odd * 2 >= sample && ascii_wide >= 1;
}

size_t repair_decode_process_output(const uint8_t *raw, size_t raw_len,
                                    char *out, size_t out_cap) {
    if (!out || out_cap == 0) return 0;
    out[0] = '\0';
    if (!raw || raw_len == 0) return 0;

    char temp_stack[4096];
    char *decoded = temp_stack;
    size_t decoded_len = 0;
    bool heap_alloc = false;

    if (looks_like_utf16le(raw, raw_len)) {
        size_t offset = (raw_len >= 2 && raw[0] == 0xFF && raw[1] == 0xFE) ? 2 : 0;
        int wchars = (int)((raw_len - offset) / 2);
        if (wchars > 0) {
            int need = WideCharToMultiByte(CP_UTF8, 0,
                                           (const wchar_t *)(raw + offset), wchars,
                                           NULL, 0, NULL, NULL);
            if (need > 0) {
                if ((size_t)need >= sizeof temp_stack) {
                    decoded = malloc((size_t)need + 1);
                    if (!decoded) return 0;
                    heap_alloc = true;
                }
                int got = WideCharToMultiByte(CP_UTF8, 0,
                                              (const wchar_t *)(raw + offset), wchars,
                                              decoded, need, NULL, NULL);
                if (got > 0) {
                    decoded[got] = '\0';
                    decoded_len = (size_t)got;
                }
            }
        }
    } else {
        if (raw_len >= sizeof temp_stack) {
            decoded = malloc(raw_len + 1);
            if (!decoded) return 0;
            heap_alloc = true;
        }
        /* Strip stray NUL bytes if any */
        for (size_t i = 0; i < raw_len; ++i) {
            if (raw[i] != '\0') decoded[decoded_len++] = (char)raw[i];
        }
        decoded[decoded_len] = '\0';
    }

    /* Normalize bare CR progress updates (DISM/SFC write "\r[=== 20% ===]") into clean lines
     * while preserving CRLF as LF so terminal output stays clean and readable. */
    size_t o = 0;
    for (size_t i = 0; i < decoded_len && o + 1 < out_cap; ++i) {
        char c = decoded[i];
        if (c == '\r') {
            if (i + 1 < decoded_len && decoded[i + 1] == '\n') {
                continue; /* Will emit the following '\n' */
            }
            /* Standalone '\r' -> newline if previous char wasn't already newline */
            if (o > 0 && out[o - 1] != '\n') {
                out[o++] = '\n';
            }
        } else {
            out[o++] = c;
        }
    }
    out[o] = '\0';

    if (heap_alloc) free(decoded);
    return o;
}
