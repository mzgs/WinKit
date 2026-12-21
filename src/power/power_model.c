#include "power_model.h"
#include "winkit_common.h"
#include <yyjson.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- Internal String & Line Helpers ---------------- */

static void trim_inplace(char *s) {
    if (!s) return;
    char *p = s;
    while (*p && isspace((unsigned char)*p)) ++p;
    if (p != s) memmove(s, p, strlen(p) + 1);
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) s[--len] = '\0';
}

static bool next_line(const char **cursor, char *out, size_t cap) {
    if (!cursor || !*cursor || !**cursor) return false;
    const char *p = *cursor;
    const char *eol = p;
    while (*eol && *eol != '\n' && *eol != '\r') ++eol;

    size_t len = (size_t)(eol - p);
    if (out && cap > 0) {
        if (len >= cap) len = cap - 1;
        memcpy(out, p, len);
        out[len] = '\0';
    }

    if (*eol == '\r' && eol[1] == '\n') {
        eol += 2;
    } else if (*eol == '\r' || *eol == '\n') {
        eol += 1;
    }
    *cursor = eol;
    return true;
}

static const char *find_substr_ci(const char *haystack, const char *needle) {
    if (!haystack || !needle || !needle[0]) return NULL;
    size_t nlen = strlen(needle);
    for (const char *p = haystack; *p; ++p) {
        size_t i = 0;
        while (i < nlen && p[i] &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
            ++i;
        }
        if (i == nlen) return p;
    }
    return NULL;
}

static int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

static bool parse_hex_u32(const char *s, size_t digits, uint32_t *out) {
    uint32_t v = 0;
    for (size_t i = 0; i < digits; ++i) {
        int d = hex_nibble(s[i]);
        if (d < 0) return false;
        v = (v << 4) | (uint32_t)d;
    }
    *out = v;
    return true;
}

static void derive_short_caller_name(const char *caller, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!caller || !caller[0]) return;

    /* Handle "\Device\HarddiskVolume3\Windows\System32\svchost.exe (wuauserv)" -> "svchost.exe (wuauserv)"
     * or "\Device\HarddiskVolume3\Program Files\App\app.exe" -> "app.exe".
     * Only strip path prefix when a backslash precedes any space/parenthesis. */
    const char *paren = strchr(caller, '(');
    const char *last_bs = NULL;
    for (const char *p = caller; *p && (!paren || p < paren); ++p) {
        if (*p == '\\' || *p == '/') last_bs = p;
    }
    if (last_bs && last_bs[1]) {
        snprintf(out, cap, "%s", last_bs + 1);
    } else {
        snprintf(out, cap, "%s", caller);
    }
    trim_inplace(out);
}

/* ---------------- GUID Helpers ---------------- */

bool power_format_guid(const power_guid *guid, char *out, size_t cap) {
    if (!guid || !out || cap < 37) {
        if (out && cap > 0) out[0] = '\0';
        return false;
    }
    snprintf(out, cap,
             "%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x",
             (unsigned)guid->data1,
             (unsigned)guid->data2,
             (unsigned)guid->data3,
             (unsigned)guid->data4[0], (unsigned)guid->data4[1],
             (unsigned)guid->data4[2], (unsigned)guid->data4[3],
             (unsigned)guid->data4[4], (unsigned)guid->data4[5],
             (unsigned)guid->data4[6], (unsigned)guid->data4[7]);
    return true;
}

bool power_parse_guid(const char *str, power_guid *out) {
    if (!str || !out) return false;
    while (*str && isspace((unsigned char)*str)) ++str;
    bool braced = false;
    if (*str == '{') {
        braced = true;
        ++str;
    }

    size_t min_len = 36;
    for (size_t i = 0; i < min_len; ++i) {
        if (str[i] == '\0') return false;
    }
    if (str[8] != '-' || str[13] != '-' || str[18] != '-' || str[23] != '-') return false;

    const char *tail = str + 36;
    if (braced) {
        if (*tail != '}') return false;
        ++tail;
    }
    while (*tail && isspace((unsigned char)*tail)) ++tail;
    if (*tail != '\0') return false;

    uint32_t d1 = 0, d2 = 0, d3 = 0;
    if (!parse_hex_u32(str + 0, 8, &d1)) return false;
    if (!parse_hex_u32(str + 9, 4, &d2)) return false;
    if (!parse_hex_u32(str + 14, 4, &d3)) return false;

    power_guid g;
    memset(&g, 0, sizeof g);
    g.data1 = d1;
    g.data2 = (uint16_t)d2;
    g.data3 = (uint16_t)d3;

    static const size_t byte_offsets[8] = { 19, 21, 24, 26, 28, 30, 32, 34 };
    for (size_t i = 0; i < 8; ++i) {
        uint32_t b = 0;
        if (!parse_hex_u32(str + byte_offsets[i], 2, &b)) return false;
        g.data4[i] = (uint8_t)b;
    }

    *out = g;
    return true;
}

bool power_guid_equals(const power_guid *a, const power_guid *b) {
    if (!a || !b) return false;
    return memcmp(a, b, sizeof(power_guid)) == 0;
}

bool power_is_builtin_scheme_guid(const char *guid_str) {
    if (!guid_str || !guid_str[0]) return false;
    return winkit_str_eq_ci(guid_str, "381b4222-f694-41f0-9685-ff5bb260df2e") ||
           winkit_str_eq_ci(guid_str, "8c5e7fda-e8bf-4a96-9a85-a6e23a8c635c") ||
           winkit_str_eq_ci(guid_str, "a1841308-3541-4fab-bc81-f71556f20b4a");
}

bool power_is_ultimate_scheme(const char *guid_str, const char *name) {
    if (guid_str && winkit_str_eq_ci(guid_str, "e9a42b02-d5df-448d-aa00-03f14749eb61")) {
        return true;
    }
    if (name && winkit_str_contains_ci(name, "Ultimate Performance")) {
        return true;
    }
    return false;
}

/* ---------------- Dynamic List Helpers ---------------- */

#define DEFINE_POWER_LIST(prefix, item_type) \
    void prefix##_init(prefix *list) { \
        if (!list) return; \
        list->items = NULL; \
        list->count = 0; \
        list->cap = 0; \
    } \
    void prefix##_free(prefix *list) { \
        if (!list) return; \
        free(list->items); \
        list->items = NULL; \
        list->count = 0; \
        list->cap = 0; \
    } \
    void prefix##_clear(prefix *list) { \
        if (!list) return; \
        list->count = 0; \
    } \
    bool prefix##_push(prefix *list, const item_type *item) { \
        if (!list || !item) return false; \
        if (list->count >= list->cap) { \
            size_t next = list->cap ? list->cap * 2 : 8; \
            item_type *mem = realloc(list->items, next * sizeof(item_type)); \
            if (!mem) return false; \
            list->items = mem; \
            list->cap = next; \
        } \
        list->items[list->count++] = *item; \
        return true; \
    } \
    bool prefix##_copy(const prefix *src, prefix *dst) { \
        if (!dst) return false; \
        prefix##_clear(dst); \
        if (!src || src->count == 0) return true; \
        if (src->count > dst->cap) { \
            item_type *mem = realloc(dst->items, src->count * sizeof(item_type)); \
            if (!mem) return false; \
            dst->items = mem; \
            dst->cap = src->count; \
        } \
        memcpy(dst->items, src->items, src->count * sizeof(item_type)); \
        dst->count = src->count; \
        return true; \
    }

DEFINE_POWER_LIST(power_plan_list, power_plan_item)
DEFINE_POWER_LIST(power_request_list, power_request_item)
DEFINE_POWER_LIST(power_waketimer_list, power_waketimer_item)
DEFINE_POWER_LIST(power_wake_device_list, power_wake_device_item)

/* ---------------- Active Plan Settings Helpers ---------------- */

uint32_t power_seconds_to_minutes(uint32_t seconds) {
    if (seconds == 0) return 0;
    if (seconds < 60) return 1;
    uint64_t rounded = ((uint64_t)seconds + 30ULL) / 60ULL;
    if (rounded > 1440ULL) return 1440u;
    return (uint32_t)rounded;
}

uint32_t power_minutes_to_seconds(uint32_t minutes) {
    if (minutes == 0) return 0;
    if (minutes > 1440u) minutes = 1440u;
    return minutes * 60u;
}

int power_boost_mode_to_ui_index(uint32_t win_val) {
    switch (win_val) {
    case 0: return 0; /* Disabled */
    case 1: return 1; /* Enabled */
    case 2: return 2; /* Aggressive */
    case 3: return 1; /* Efficient Enabled -> Enabled */
    case 4: return 3; /* Efficient Aggressive */
    case 5: return 2; /* Aggressive At Guaranteed -> Aggressive */
    case 6: return 3; /* Efficient Aggressive At Guaranteed -> Efficient Aggressive */
    default: return 2;
    }
}

uint32_t power_boost_mode_from_ui_index(int ui_idx) {
    switch (ui_idx) {
    case 0: return 0; /* Disabled */
    case 1: return 1; /* Enabled */
    case 2: return 2; /* Aggressive */
    case 3: return 4; /* Efficient Aggressive */
    default: return 2;
    }
}

const char *power_boost_mode_label(uint32_t win_val) {
    switch (win_val) {
    case 0: return "Disabled";
    case 1: return "Enabled";
    case 2: return "Aggressive";
    case 3: return "Efficient Enabled";
    case 4: return "Efficient Aggressive";
    case 5: return "Aggressive At Guaranteed";
    case 6: return "Efficient Aggressive At Guaranteed";
    default: return "Unknown";
    }
}

const char *power_lid_action_label(uint32_t win_val) {
    switch (win_val) {
    case 0: return "Do nothing";
    case 1: return "Sleep";
    case 2: return "Hibernate";
    case 3: return "Shut down";
    default: return "Unknown";
    }
}

void power_format_timeout_min(uint32_t minutes, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (minutes == 0) {
        snprintf(out, cap, "Never");
    } else if (minutes < 60) {
        snprintf(out, cap, "%u min", (unsigned)minutes);
    } else if (minutes % 60 == 0) {
        uint32_t hrs = minutes / 60;
        snprintf(out, cap, "%u %s", (unsigned)hrs, hrs == 1 ? "hr" : "hrs");
    } else {
        uint32_t hrs = minutes / 60;
        uint32_t rem = minutes % 60;
        snprintf(out, cap, "%uh %um", (unsigned)hrs, (unsigned)rem);
    }
}

/* ---------------- Battery Math & Chemistry Formatting ---------------- */

void power_format_chemistry(const char *raw4, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (!raw4 || !raw4[0]) {
        snprintf(out, cap, "Unknown");
        return;
    }

    char clean[16] = { 0 };
    size_t n = 0;
    for (size_t i = 0; i < 8 && raw4[i] && n + 1 < sizeof clean; ++i) {
        unsigned char c = (unsigned char)raw4[i];
        if (c >= 0x20 && c < 0x7f) {
            clean[n++] = (char)c;
        }
    }
    clean[n] = '\0';
    trim_inplace(clean);
    if (!clean[0]) {
        snprintf(out, cap, "Unknown");
        return;
    }

    if (winkit_str_eq_ci(clean, "LION") || winkit_str_eq_ci(clean, "LI-I") ||
        winkit_str_eq_ci(clean, "LIION") || winkit_str_eq_ci(clean, "LIIO")) {
        snprintf(out, cap, "Lithium-Ion (Li-Ion)");
    } else if (winkit_str_eq_ci(clean, "LIP") || winkit_str_eq_ci(clean, "LIPO") ||
               winkit_str_eq_ci(clean, "LI-P") || winkit_str_eq_ci(clean, "POLY")) {
        snprintf(out, cap, "Lithium-Polymer (Li-Po)");
    } else if (winkit_str_eq_ci(clean, "LIFE")) {
        snprintf(out, cap, "Lithium Iron Phosphate (LiFePO4)");
    } else if (winkit_str_eq_ci(clean, "NIMH")) {
        snprintf(out, cap, "Nickel-Metal Hydride (NiMH)");
    } else if (winkit_str_eq_ci(clean, "NICD")) {
        snprintf(out, cap, "Nickel-Cadmium (NiCd)");
    } else if (winkit_str_eq_ci(clean, "PBAC")) {
        snprintf(out, cap, "Lead-Acid (PbAc)");
    } else if (winkit_str_eq_ci(clean, "ZNAR")) {
        snprintf(out, cap, "Zinc-Air");
    } else {
        snprintf(out, cap, "%s", clean);
    }
}

void power_compute_battery_metrics(power_battery_info *info) {
    if (!info) return;

    if (info->chemistry_raw[0]) {
        power_format_chemistry(info->chemistry_raw, info->chemistry_label, sizeof info->chemistry_label);
    } else if (!info->chemistry_label[0]) {
        snprintf(info->chemistry_label, sizeof info->chemistry_label, "Unknown");
    }

    if (!info->capacity_relative &&
        info->design_capacity_mwh > 0 &&
        info->full_charged_capacity_mwh > 0) {
        double pct = ((double)info->full_charged_capacity_mwh * 100.0) /
                     (double)info->design_capacity_mwh;
        if (pct < 0.0) pct = 0.0;
        if (pct > 100.0) pct = 100.0;
        info->health_pct = (float)pct;
        info->wear_pct = (float)(100.0 - pct);
        if (info->wear_pct < 0.0f) info->wear_pct = 0.0f;
        if (info->wear_pct > 100.0f) info->wear_pct = 100.0f;
        info->has_health = true;
    } else {
        info->has_health = false;
        info->health_pct = 0.0f;
        info->wear_pct = 0.0f;
    }

    if (!info->has_charge_pct &&
        info->has_current_charge &&
        info->full_charged_capacity_mwh > 0) {
        double cp = ((double)info->current_charge_mwh * 100.0) /
                    (double)info->full_charged_capacity_mwh;
        if (cp < 0.0) cp = 0.0;
        if (cp > 100.0) cp = 100.0;
        info->charge_pct = (float)cp;
        info->has_charge_pct = true;
    }

    if (!info->has_estimated_time &&
        info->is_discharging &&
        info->has_current_charge &&
        info->has_rate &&
        info->rate_mw < 0) {
        double drain_mw = (double)(-(int64_t)info->rate_mw);
        if (drain_mw > 0.0) {
            double secs = ((double)info->current_charge_mwh * 3600.0) / drain_mw;
            if (secs >= 1.0 && secs <= 360000.0) {
                info->estimated_seconds = (uint32_t)(secs + 0.5);
                info->has_estimated_time = true;
            }
        }
    }
}

const char *power_battery_health_grade(float health_pct, bool has_health) {
    if (!has_health) return "Unknown";
    if (health_pct >= 90.0f) return "Excellent";
    if (health_pct >= 80.0f) return "Good";
    if (health_pct >= 60.0f) return "Fair";
    return "Degraded";
}

const char *power_battery_status_label(const power_battery_info *info) {
    if (!info || !info->present) return "AC Power (No Battery)";
    if (info->is_critical) return "Critical";
    if (info->is_charging) return "Charging";
    if (info->is_discharging) return "Discharging";
    if (info->ac_status == POWER_AC_ONLINE) {
        if (info->has_charge_pct && info->charge_pct >= 99.0f) {
            return "Plugged In (Full)";
        }
        return "Plugged In";
    }
    return "On Battery";
}

void power_format_duration(uint32_t seconds, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (seconds == 0) {
        snprintf(out, cap, "—");
        return;
    }
    if (seconds < 60) {
        snprintf(out, cap, "< 1m");
        return;
    }
    uint32_t total_min = (seconds + 30u) / 60u;
    uint32_t hrs = total_min / 60u;
    uint32_t mins = total_min % 60u;
    if (hrs == 0) {
        snprintf(out, cap, "%um", (unsigned)mins);
    } else if (mins == 0) {
        snprintf(out, cap, "%uh", (unsigned)hrs);
    } else {
        snprintf(out, cap, "%uh %um", (unsigned)hrs, (unsigned)mins);
    }
}

/* ---------------- Sleep & Wake Pure Parsers ---------------- */

const char *power_request_category_label(power_request_category cat) {
    switch (cat) {
    case POWER_REQ_DISPLAY:          return "DISPLAY";
    case POWER_REQ_SYSTEM:           return "SYSTEM";
    case POWER_REQ_AWAYMODE:         return "AWAYMODE";
    case POWER_REQ_EXECUTION:        return "EXECUTION";
    case POWER_REQ_PERFBOOST:        return "PERFBOOST";
    case POWER_REQ_ACTIVELOCKSCREEN: return "ACTIVELOCKSCREEN";
    default:                         return "OTHER";
    }
}

static bool parse_request_header(const char *trimmed, power_request_category *cat_out) {
    if (!trimmed || !trimmed[0]) return false;
    size_t len = strlen(trimmed);
    if (trimmed[len - 1] != ':') return false;

    if (winkit_str_eq_ci(trimmed, "DISPLAY:"))          { *cat_out = POWER_REQ_DISPLAY; return true; }
    if (winkit_str_eq_ci(trimmed, "SYSTEM:"))           { *cat_out = POWER_REQ_SYSTEM; return true; }
    if (winkit_str_eq_ci(trimmed, "AWAYMODE:"))         { *cat_out = POWER_REQ_AWAYMODE; return true; }
    if (winkit_str_eq_ci(trimmed, "EXECUTION:"))        { *cat_out = POWER_REQ_EXECUTION; return true; }
    if (winkit_str_eq_ci(trimmed, "PERFBOOST:"))        { *cat_out = POWER_REQ_PERFBOOST; return true; }
    if (winkit_str_eq_ci(trimmed, "ACTIVELOCKSCREEN:")) { *cat_out = POWER_REQ_ACTIVELOCKSCREEN; return true; }
    return false;
}

size_t power_parse_requests(const char *text, power_request_list *out, bool *requires_admin_out) {
    if (out) power_request_list_clear(out);
    if (requires_admin_out) *requires_admin_out = false;
    if (!text || !text[0]) return 0;

    if (winkit_str_contains_ci(text, "requires administrator") ||
        winkit_str_contains_ci(text, "elevated command prompt")) {
        if (requires_admin_out) *requires_admin_out = true;
        return 0;
    }

    const char *cursor = text;
    char line[512];
    power_request_category cur_cat = POWER_REQ_OTHER;
    bool in_section = false;
    bool have_pending = false;
    power_request_item pending;
    memset(&pending, 0, sizeof pending);
    size_t added = 0;

    while (next_line(&cursor, line, sizeof line)) {
        trim_inplace(line);

        if (!line[0]) {
            if (have_pending) {
                if (out) power_request_list_push(out, &pending);
                added++;
                have_pending = false;
                memset(&pending, 0, sizeof pending);
            }
            continue;
        }

        power_request_category hdr_cat = POWER_REQ_OTHER;
        if (parse_request_header(line, &hdr_cat)) {
            if (have_pending) {
                if (out) power_request_list_push(out, &pending);
                added++;
                have_pending = false;
                memset(&pending, 0, sizeof pending);
            }
            cur_cat = hdr_cat;
            in_section = true;
            continue;
        }

        if (!in_section) continue;

        if (winkit_str_eq_ci(line, "None.") || winkit_str_eq_ci(line, "None")) {
            if (have_pending) {
                if (out) power_request_list_push(out, &pending);
                added++;
                have_pending = false;
                memset(&pending, 0, sizeof pending);
            }
            continue;
        }

        if (line[0] == '[') {
            if (have_pending) {
                if (out) power_request_list_push(out, &pending);
                added++;
                have_pending = false;
                memset(&pending, 0, sizeof pending);
            }
            const char *close = strchr(line, ']');
            if (close && close > line + 1) {
                pending.category = cur_cat;
                size_t tlen = (size_t)(close - (line + 1));
                if (tlen >= sizeof pending.caller_type) tlen = sizeof pending.caller_type - 1;
                memcpy(pending.caller_type, line + 1, tlen);
                pending.caller_type[tlen] = '\0';
                trim_inplace(pending.caller_type);

                const char *rest = close + 1;
                while (*rest && isspace((unsigned char)*rest)) ++rest;
                snprintf(pending.caller, sizeof pending.caller, "%s", rest);
                trim_inplace(pending.caller);
                derive_short_caller_name(pending.caller, pending.short_name, sizeof pending.short_name);
                if (!pending.short_name[0]) {
                    snprintf(pending.short_name, sizeof pending.short_name, "%s", pending.caller_type);
                }
                have_pending = true;
            }
        } else if (have_pending) {
            if (!pending.reason[0]) {
                snprintf(pending.reason, sizeof pending.reason, "%s", line);
            } else {
                size_t cur_len = strlen(pending.reason);
                if (cur_len + 2 < sizeof pending.reason) {
                    snprintf(pending.reason + cur_len, sizeof pending.reason - cur_len, " %s", line);
                }
            }
        }
    }

    if (have_pending) {
        if (out) power_request_list_push(out, &pending);
        added++;
    }

    return added;
}

size_t power_parse_waketimers(const char *text, power_waketimer_list *out) {
    if (out) power_waketimer_list_clear(out);
    if (!text || !text[0]) return 0;
    if (winkit_str_contains_ci(text, "no active wake timers")) return 0;

    const char *cursor = text;
    char line[512];
    bool have_pending = false;
    power_waketimer_item pending;
    memset(&pending, 0, sizeof pending);
    size_t added = 0;

    while (next_line(&cursor, line, sizeof line)) {
        trim_inplace(line);
        if (!line[0]) continue;

        if (winkit_str_starts_with_ci(line, "Timer set by ")) {
            if (have_pending) {
                if (out) power_waketimer_list_push(out, &pending);
                added++;
                have_pending = false;
                memset(&pending, 0, sizeof pending);
            }

            const char *p = line + strlen("Timer set by ");
            while (*p && isspace((unsigned char)*p)) ++p;

            if (*p == '[') {
                const char *close = strchr(p, ']');
                if (close && close > p + 1) {
                    size_t tlen = (size_t)(close - (p + 1));
                    if (tlen >= sizeof pending.owner_type) tlen = sizeof pending.owner_type - 1;
                    memcpy(pending.owner_type, p + 1, tlen);
                    pending.owner_type[tlen] = '\0';
                    trim_inplace(pending.owner_type);
                    p = close + 1;
                    while (*p && isspace((unsigned char)*p)) ++p;
                }
            }

            const char *exp = find_substr_ci(p, " expires at ");
            if (exp) {
                size_t olen = (size_t)(exp - p);
                if (olen >= sizeof pending.owner) olen = sizeof pending.owner - 1;
                memcpy(pending.owner, p, olen);
                pending.owner[olen] = '\0';
                trim_inplace(pending.owner);

                const char *ts = exp + strlen(" expires at ");
                snprintf(pending.expires_at, sizeof pending.expires_at, "%s", ts);
                trim_inplace(pending.expires_at);
                size_t elen = strlen(pending.expires_at);
                if (elen > 0 && pending.expires_at[elen - 1] == '.') {
                    pending.expires_at[elen - 1] = '\0';
                }
            } else {
                snprintf(pending.owner, sizeof pending.owner, "%s", p);
                trim_inplace(pending.owner);
            }

            derive_short_caller_name(pending.owner, pending.short_name, sizeof pending.short_name);
            if (!pending.short_name[0]) {
                snprintf(pending.short_name, sizeof pending.short_name, "%s",
                         pending.owner_type[0] ? pending.owner_type : "Wake Timer");
            }
            have_pending = true;
        } else if (have_pending && winkit_str_starts_with_ci(line, "Reason:")) {
            const char *r = line + strlen("Reason:");
            while (*r && isspace((unsigned char)*r)) ++r;
            snprintf(pending.reason, sizeof pending.reason, "%s", r);
            trim_inplace(pending.reason);
        }
    }

    if (have_pending) {
        if (out) power_waketimer_list_push(out, &pending);
        added++;
    }

    return added;
}

bool power_parse_lastwake(const char *text, power_lastwake_info *out) {
    if (!out) return false;
    memset(out, 0, sizeof *out);
    if (!text || !text[0]) {
        snprintf(out->summary, sizeof out->summary, "No wake history available.");
        return false;
    }

    snprintf(out->raw_text, sizeof out->raw_text, "%s", text);
    trim_inplace(out->raw_text);

    const char *cursor = text;
    char line[512];
    bool parsed_any = false;
    bool in_source0 = false;
    bool expect_fixed_detail = false;

    while (next_line(&cursor, line, sizeof line)) {
        trim_inplace(line);
        if (!line[0]) continue;

        if (winkit_str_starts_with_ci(line, "Wake History Count")) {
            const char *dash = strchr(line, '-');
            if (dash) {
                out->history_count = atoi(dash + 1);
                parsed_any = true;
            }
            continue;
        }
        if (winkit_str_starts_with_ci(line, "Wake Source Count")) {
            const char *dash = strchr(line, '-');
            if (dash) {
                out->source_count = atoi(dash + 1);
                parsed_any = true;
            }
            continue;
        }
        if (winkit_str_starts_with_ci(line, "Wake Source [0]")) {
            in_source0 = true;
            parsed_any = true;
            continue;
        }
        if (winkit_str_starts_with_ci(line, "Wake Source [") && !winkit_str_starts_with_ci(line, "Wake Source [0]")) {
            in_source0 = false;
            continue;
        }

        if (in_source0 || out->source_count > 0) {
            if (winkit_str_starts_with_ci(line, "Type:")) {
                const char *v = line + 5;
                while (*v && isspace((unsigned char)*v)) ++v;
                if (!out->source_type[0]) {
                    snprintf(out->source_type, sizeof out->source_type, "%s", v);
                    expect_fixed_detail = winkit_str_contains_ci(out->source_type, "Fixed Feature");
                    parsed_any = true;
                }
            } else if (winkit_str_starts_with_ci(line, "Friendly Name:")) {
                const char *v = line + strlen("Friendly Name:");
                while (*v && isspace((unsigned char)*v)) ++v;
                if (!out->friendly_name[0]) snprintf(out->friendly_name, sizeof out->friendly_name, "%s", v);
                expect_fixed_detail = false;
            } else if (winkit_str_starts_with_ci(line, "Description:")) {
                const char *v = line + strlen("Description:");
                while (*v && isspace((unsigned char)*v)) ++v;
                if (!out->description[0]) snprintf(out->description, sizeof out->description, "%s", v);
                expect_fixed_detail = false;
            } else if (winkit_str_starts_with_ci(line, "Instance Path:")) {
                const char *v = line + strlen("Instance Path:");
                while (*v && isspace((unsigned char)*v)) ++v;
                if (!out->instance_path[0]) snprintf(out->instance_path, sizeof out->instance_path, "%s", v);
                expect_fixed_detail = false;
            } else if (winkit_str_starts_with_ci(line, "Manufacturer:")) {
                const char *v = line + strlen("Manufacturer:");
                while (*v && isspace((unsigned char)*v)) ++v;
                if (!out->manufacturer[0]) snprintf(out->manufacturer, sizeof out->manufacturer, "%s", v);
                expect_fixed_detail = false;
            } else if (winkit_str_starts_with_ci(line, "Owner:")) {
                const char *v = line + strlen("Owner:");
                while (*v && isspace((unsigned char)*v)) ++v;
                if (!out->friendly_name[0]) {
                    char short_owner[128] = { 0 };
                    const char *p = v;
                    if (*p == '[') {
                        const char *cl = strchr(p, ']');
                        if (cl) {
                            p = cl + 1;
                            while (*p && isspace((unsigned char)*p)) ++p;
                        }
                    }
                    derive_short_caller_name(p, short_owner, sizeof short_owner);
                    snprintf(out->friendly_name, sizeof out->friendly_name, "%s",
                             short_owner[0] ? short_owner : v);
                }
                expect_fixed_detail = false;
            } else if (winkit_str_starts_with_ci(line, "Owner Supplied Reason:")) {
                const char *v = line + strlen("Owner Supplied Reason:");
                while (*v && isspace((unsigned char)*v)) ++v;
                if (!out->description[0]) snprintf(out->description, sizeof out->description, "%s", v);
                expect_fixed_detail = false;
            } else if (expect_fixed_detail && strchr(line, ':') == NULL) {
                if (!out->friendly_name[0]) snprintf(out->friendly_name, sizeof out->friendly_name, "%s", line);
                expect_fixed_detail = false;
            }
        }
    }

    if (out->history_count == 0) {
        snprintf(out->summary, sizeof out->summary, "No wake events recorded since last boot.");
    } else if (out->source_count == 0) {
        snprintf(out->summary, sizeof out->summary, "Last wake source was not reported by firmware.");
    } else if (out->friendly_name[0] && out->source_type[0]) {
        snprintf(out->summary, sizeof out->summary, "%s: %s", out->source_type, out->friendly_name);
    } else if (out->description[0] && out->source_type[0]) {
        snprintf(out->summary, sizeof out->summary, "%s: %s", out->source_type, out->description);
    } else if (out->source_type[0]) {
        snprintf(out->summary, sizeof out->summary, "%s", out->source_type);
    } else {
        snprintf(out->summary, sizeof out->summary, "Wake history recorded (%d event%s).",
                 out->history_count, out->history_count == 1 ? "" : "s");
    }

    return parsed_any;
}

size_t power_parse_wake_armed(const char *text, power_wake_device_list *out) {
    if (out) power_wake_device_list_clear(out);
    if (!text || !text[0]) return 0;

    const char *cursor = text;
    char line[512];
    size_t added = 0;

    while (next_line(&cursor, line, sizeof line)) {
        trim_inplace(line);
        if (!line[0]) continue;
        if (winkit_str_eq_ci(line, "NONE") || winkit_str_eq_ci(line, "NONE.")) continue;

        /* Deduplicate */
        bool dup = false;
        if (out) {
            for (size_t i = 0; i < out->count; ++i) {
                if (winkit_str_eq_ci(out->items[i].name, line)) {
                    dup = true;
                    break;
                }
            }
        }
        if (dup) continue;

        power_wake_device_item item;
        memset(&item, 0, sizeof item);
        snprintf(item.name, sizeof item.name, "%s", line);
        if (out) power_wake_device_list_push(out, &item);
        added++;
    }

    return added;
}

bool power_is_safe_device_name(const char *name) {
    if (!name || !name[0]) return false;
    size_t len = strlen(name);
    if (len == 0 || len >= 256) return false;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)name[i];
        if (c < 0x20 || c == '"' || c == '\r' || c == '\n') return false;
    }
    return true;
}

/* ---------------- JSON Snapshot Export ---------------- */

char *power_export_snapshot_json(const power_plan_list *plans,
                                 const power_plan_settings *settings,
                                 bool hibernation_enabled,
                                 const power_battery_info *battery,
                                 const power_lastwake_info *lastwake,
                                 const power_request_list *requests,
                                 const power_waketimer_list *timers,
                                 const power_wake_device_list *wake_devices) {
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    if (!doc) return NULL;

    yyjson_mut_val *root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);

    yyjson_mut_obj_add_int(doc, root, "schema_version", 1);
    yyjson_mut_obj_add_bool(doc, root, "hibernation_enabled", hibernation_enabled);

    /* Power Plans */
    yyjson_mut_val *jplans = yyjson_mut_arr(doc);
    yyjson_mut_obj_add_val(doc, root, "power_plans", jplans);
    if (plans) {
        for (size_t i = 0; i < plans->count; ++i) {
            const power_plan_item *p = &plans->items[i];
            yyjson_mut_val *jp = yyjson_mut_obj(doc);
            yyjson_mut_obj_add_str(doc, jp, "guid", p->guid);
            yyjson_mut_obj_add_str(doc, jp, "name", p->name);
            yyjson_mut_obj_add_str(doc, jp, "description", p->description);
            yyjson_mut_obj_add_bool(doc, jp, "active", p->is_active);
            yyjson_mut_obj_add_bool(doc, jp, "builtin", p->is_builtin);
            yyjson_mut_obj_add_bool(doc, jp, "ultimate", p->is_ultimate);
            yyjson_mut_arr_append(jplans, jp);
        }
    }

    /* Active Plan Settings */
    yyjson_mut_val *jset = yyjson_mut_obj(doc);
    yyjson_mut_obj_add_val(doc, root, "active_plan_settings", jset);
    if (settings && settings->valid) {
        yyjson_mut_obj_add_str(doc, jset, "scheme_guid", settings->scheme_guid);
        yyjson_mut_obj_add_str(doc, jset, "scheme_name", settings->scheme_name);
        yyjson_mut_obj_add_uint(doc, jset, "display_timeout_ac_min", settings->display_timeout_ac_min);
        yyjson_mut_obj_add_uint(doc, jset, "display_timeout_dc_min", settings->display_timeout_dc_min);
        yyjson_mut_obj_add_uint(doc, jset, "sleep_timeout_ac_min", settings->sleep_timeout_ac_min);
        yyjson_mut_obj_add_uint(doc, jset, "sleep_timeout_dc_min", settings->sleep_timeout_dc_min);
        yyjson_mut_obj_add_uint(doc, jset, "cpu_max_ac_pct", settings->cpu_max_ac_pct);
        yyjson_mut_obj_add_uint(doc, jset, "cpu_max_dc_pct", settings->cpu_max_dc_pct);
        yyjson_mut_obj_add_uint(doc, jset, "cpu_min_ac_pct", settings->cpu_min_ac_pct);
        yyjson_mut_obj_add_uint(doc, jset, "cpu_min_dc_pct", settings->cpu_min_dc_pct);
        yyjson_mut_obj_add_str(doc, jset, "boost_mode_ac", power_boost_mode_label(settings->boost_mode_ac));
        yyjson_mut_obj_add_str(doc, jset, "boost_mode_dc", power_boost_mode_label(settings->boost_mode_dc));
        yyjson_mut_obj_add_str(doc, jset, "lid_action_ac", power_lid_action_label(settings->lid_action_ac));
        yyjson_mut_obj_add_str(doc, jset, "lid_action_dc", power_lid_action_label(settings->lid_action_dc));
    }

    /* Battery Health */
    yyjson_mut_val *jbat = yyjson_mut_obj(doc);
    yyjson_mut_obj_add_val(doc, root, "battery", jbat);
    if (battery) {
        yyjson_mut_obj_add_bool(doc, jbat, "present", battery->present);
        yyjson_mut_obj_add_uint(doc, jbat, "battery_count", battery->battery_count);
        yyjson_mut_obj_add_str(doc, jbat, "status", power_battery_status_label(battery));
        yyjson_mut_obj_add_bool(doc, jbat, "ac_online", battery->ac_status == POWER_AC_ONLINE);
        if (battery->present) {
            yyjson_mut_obj_add_str(doc, jbat, "name", battery->name);
            yyjson_mut_obj_add_str(doc, jbat, "manufacturer", battery->manufacturer);
            yyjson_mut_obj_add_str(doc, jbat, "chemistry", battery->chemistry_label);
            yyjson_mut_obj_add_uint(doc, jbat, "design_capacity_mwh", battery->design_capacity_mwh);
            yyjson_mut_obj_add_uint(doc, jbat, "full_charged_capacity_mwh", battery->full_charged_capacity_mwh);
            if (battery->has_health) {
                yyjson_mut_obj_add_real(doc, jbat, "health_pct", (double)battery->health_pct);
                yyjson_mut_obj_add_real(doc, jbat, "wear_pct", (double)battery->wear_pct);
            }
            if (battery->has_cycle_count) {
                yyjson_mut_obj_add_uint(doc, jbat, "cycle_count", battery->cycle_count);
            }
            if (battery->has_current_charge) {
                yyjson_mut_obj_add_uint(doc, jbat, "current_charge_mwh", battery->current_charge_mwh);
            }
            if (battery->has_charge_pct) {
                yyjson_mut_obj_add_real(doc, jbat, "charge_pct", (double)battery->charge_pct);
            }
            if (battery->has_rate) {
                yyjson_mut_obj_add_int(doc, jbat, "rate_mw", battery->rate_mw);
            }
            if (battery->has_voltage) {
                yyjson_mut_obj_add_uint(doc, jbat, "voltage_mv", battery->voltage_mv);
            }
            if (battery->has_estimated_time) {
                yyjson_mut_obj_add_uint(doc, jbat, "estimated_seconds", battery->estimated_seconds);
            }
        }
    }

    /* Sleep & Wake Troubleshooter */
    yyjson_mut_val *jwake = yyjson_mut_obj(doc);
    yyjson_mut_obj_add_val(doc, root, "sleep_and_wake", jwake);

    if (lastwake) {
        yyjson_mut_val *jlw = yyjson_mut_obj(doc);
        yyjson_mut_obj_add_int(doc, jlw, "history_count", lastwake->history_count);
        yyjson_mut_obj_add_int(doc, jlw, "source_count", lastwake->source_count);
        yyjson_mut_obj_add_str(doc, jlw, "source_type", lastwake->source_type);
        yyjson_mut_obj_add_str(doc, jlw, "friendly_name", lastwake->friendly_name);
        yyjson_mut_obj_add_str(doc, jlw, "description", lastwake->description);
        yyjson_mut_obj_add_str(doc, jlw, "summary", lastwake->summary);
        yyjson_mut_obj_add_val(doc, jwake, "last_wake", jlw);
    }

    yyjson_mut_val *jreqs = yyjson_mut_arr(doc);
    yyjson_mut_obj_add_val(doc, jwake, "requests", jreqs);
    if (requests) {
        for (size_t i = 0; i < requests->count; ++i) {
            const power_request_item *r = &requests->items[i];
            yyjson_mut_val *jr = yyjson_mut_obj(doc);
            yyjson_mut_obj_add_str(doc, jr, "category", power_request_category_label(r->category));
            yyjson_mut_obj_add_str(doc, jr, "caller_type", r->caller_type);
            yyjson_mut_obj_add_str(doc, jr, "short_name", r->short_name);
            yyjson_mut_obj_add_str(doc, jr, "caller", r->caller);
            yyjson_mut_obj_add_str(doc, jr, "reason", r->reason);
            yyjson_mut_arr_append(jreqs, jr);
        }
    }

    yyjson_mut_val *jtimers = yyjson_mut_arr(doc);
    yyjson_mut_obj_add_val(doc, jwake, "wake_timers", jtimers);
    if (timers) {
        for (size_t i = 0; i < timers->count; ++i) {
            const power_waketimer_item *t = &timers->items[i];
            yyjson_mut_val *jt = yyjson_mut_obj(doc);
            yyjson_mut_obj_add_str(doc, jt, "owner_type", t->owner_type);
            yyjson_mut_obj_add_str(doc, jt, "short_name", t->short_name);
            yyjson_mut_obj_add_str(doc, jt, "owner", t->owner);
            yyjson_mut_obj_add_str(doc, jt, "expires_at", t->expires_at);
            yyjson_mut_obj_add_str(doc, jt, "reason", t->reason);
            yyjson_mut_arr_append(jtimers, jt);
        }
    }

    yyjson_mut_val *jdevs = yyjson_mut_arr(doc);
    yyjson_mut_obj_add_val(doc, jwake, "wake_armed_devices", jdevs);
    if (wake_devices) {
        for (size_t i = 0; i < wake_devices->count; ++i) {
            yyjson_mut_arr_append(jdevs, yyjson_mut_str(doc, wake_devices->items[i].name));
        }
    }

    char *json = yyjson_mut_write(doc, YYJSON_WRITE_PRETTY, NULL);
    yyjson_mut_doc_free(doc);
    return json;
}
