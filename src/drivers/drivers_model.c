#include "drivers_model.h"
#include <cui/cui_icons.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- String helpers ---------------- */

bool drivers_str_eq_ci(const char *a, const char *b) {
    if (!a) a = "";
    if (!b) b = "";
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

bool drivers_str_contains_ci(const char *haystack, const char *needle) {
    if (!needle || !needle[0]) return true;
    if (!haystack || !haystack[0]) return false;
    for (; *haystack; ++haystack) {
        const char *a = haystack;
        const char *b = needle;
        while (*a && *b && tolower((unsigned char)*a) == tolower((unsigned char)*b)) {
            ++a;
            ++b;
        }
        if (!*b) return true;
    }
    return false;
}

int drivers_str_cmp_ci(const char *a, const char *b) {
    if (!a) a = "";
    if (!b) b = "";
    while (*a && *b) {
        int ca = tolower((unsigned char)*a);
        int cb = tolower((unsigned char)*b);
        if (ca != cb) return ca - cb;
        ++a;
        ++b;
    }
    return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}

static bool str_starts_with_ci(const char *s, const char *prefix) {
    if (!s || !prefix) return false;
    while (*prefix) {
        if (!*s || tolower((unsigned char)*s) != tolower((unsigned char)*prefix)) return false;
        ++s;
        ++prefix;
    }
    return true;
}

static bool str_ends_with_ci(const char *s, const char *suffix) {
    if (!s || !suffix) return false;
    size_t sl = strlen(s);
    size_t pl = strlen(suffix);
    if (pl > sl) return false;
    return drivers_str_eq_ci(s + (sl - pl), suffix);
}

static void trim_inplace(char *s) {
    if (!s) return;
    char *start = s;
    while (*start && isspace((unsigned char)*start)) ++start;
    if (start != s) memmove(s, start, strlen(start) + 1);
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) {
        s[--len] = '\0';
    }
}

bool drivers_is_oem_inf(const char *inf_name) {
    if (!inf_name || !inf_name[0]) return false;
    if (!str_starts_with_ci(inf_name, "oem")) return false;
    const char *p = inf_name + 3;
    if (!isdigit((unsigned char)*p)) return false;
    while (isdigit((unsigned char)*p)) ++p;
    return drivers_str_eq_ci(p, ".inf");
}

/* ---------------- Dynamic lists ---------------- */

void driver_device_list_init(driver_device_list *list) {
    if (!list) return;
    memset(list, 0, sizeof *list);
}

void driver_device_list_free(driver_device_list *list) {
    if (!list) return;
    free(list->items);
    memset(list, 0, sizeof *list);
}

bool driver_device_list_push(driver_device_list *list, const driver_device *item) {
    if (!list || !item) return false;
    if (list->count >= list->cap) {
        size_t next = list->cap ? list->cap * 2 : 64;
        driver_device *grown = realloc(list->items, next * sizeof *grown);
        if (!grown) return false;
        list->items = grown;
        list->cap = next;
    }
    list->items[list->count++] = *item;
    return true;
}

bool driver_device_list_copy(driver_device_list *dst, const driver_device_list *src) {
    if (!dst || !src) return false;
    driver_device_list_free(dst);
    if (src->count == 0) return true;
    dst->items = malloc(src->count * sizeof *dst->items);
    if (!dst->items) return false;
    memcpy(dst->items, src->items, src->count * sizeof *dst->items);
    dst->count = src->count;
    dst->cap = src->count;
    return true;
}

void driver_update_list_init(driver_update_list *list) {
    if (!list) return;
    memset(list, 0, sizeof *list);
}

void driver_update_list_free(driver_update_list *list) {
    if (!list) return;
    free(list->items);
    memset(list, 0, sizeof *list);
}

bool driver_update_list_push(driver_update_list *list, const driver_update *item) {
    if (!list || !item) return false;
    if (list->count >= list->cap) {
        size_t next = list->cap ? list->cap * 2 : 16;
        driver_update *grown = realloc(list->items, next * sizeof *grown);
        if (!grown) return false;
        list->items = grown;
        list->cap = next;
    }
    list->items[list->count++] = *item;
    return true;
}

bool driver_update_list_copy(driver_update_list *dst, const driver_update_list *src) {
    if (!dst || !src) return false;
    driver_update_list_free(dst);
    if (src->count == 0) return true;
    dst->items = malloc(src->count * sizeof *dst->items);
    if (!dst->items) return false;
    memcpy(dst->items, src->items, src->count * sizeof *dst->items);
    dst->count = src->count;
    dst->cap = src->count;
    return true;
}

void driver_store_list_init(driver_store_list *list) {
    if (!list) return;
    memset(list, 0, sizeof *list);
}

void driver_store_list_free(driver_store_list *list) {
    if (!list) return;
    free(list->items);
    memset(list, 0, sizeof *list);
}

bool driver_store_list_push(driver_store_list *list, const driver_store_entry *item) {
    if (!list || !item) return false;
    if (list->count >= list->cap) {
        size_t next = list->cap ? list->cap * 2 : 64;
        driver_store_entry *grown = realloc(list->items, next * sizeof *grown);
        if (!grown) return false;
        list->items = grown;
        list->cap = next;
    }
    list->items[list->count++] = *item;
    return true;
}

bool driver_store_list_copy(driver_store_list *dst, const driver_store_list *src) {
    if (!dst || !src) return false;
    driver_store_list_free(dst);
    if (src->count == 0) return true;
    dst->items = malloc(src->count * sizeof *dst->items);
    if (!dst->items) return false;
    memcpy(dst->items, src->items, src->count * sizeof *dst->items);
    dst->count = src->count;
    dst->cap = src->count;
    return true;
}

/* ---------------- Classification & labels ---------------- */

driver_category drivers_classify_device(const char *class_name, const char *hardware_id, const char *name) {
    const char *cls = class_name ? class_name : "";
    const char *hwid = hardware_id ? hardware_id : "";
    const char *nm = name ? name : "";

    if (drivers_str_eq_ci(cls, "Display") || drivers_str_eq_ci(cls, "Monitor") ||
        drivers_str_contains_ci(cls, "Display")) {
        return DRIVER_CAT_DISPLAY;
    }
    if (drivers_str_eq_ci(cls, "Net") || drivers_str_eq_ci(cls, "NetTrans") ||
        drivers_str_eq_ci(cls, "NetClient") || drivers_str_eq_ci(cls, "NetService") ||
        drivers_str_contains_ci(cls, "Network")) {
        return DRIVER_CAT_NETWORK;
    }
    if (drivers_str_eq_ci(cls, "Bluetooth") || drivers_str_contains_ci(cls, "Bluetooth") ||
        str_starts_with_ci(hwid, "BTH\\") || str_starts_with_ci(hwid, "BTHENUM\\")) {
        return DRIVER_CAT_BLUETOOTH;
    }
    if (drivers_str_eq_ci(cls, "MEDIA") || drivers_str_eq_ci(cls, "AudioEndpoint") ||
        drivers_str_eq_ci(cls, "AudioProcessingObject") || drivers_str_contains_ci(cls, "Audio") ||
        drivers_str_contains_ci(cls, "Sound") || str_starts_with_ci(hwid, "HDAUDIO\\") ||
        str_starts_with_ci(hwid, "INTELAUDIO\\")) {
        return DRIVER_CAT_AUDIO;
    }
    if (drivers_str_eq_ci(cls, "DiskDrive") || drivers_str_eq_ci(cls, "SCSIAdapter") ||
        drivers_str_eq_ci(cls, "HDC") || drivers_str_eq_ci(cls, "CDROM") ||
        drivers_str_eq_ci(cls, "Volume") || drivers_str_eq_ci(cls, "Storage") ||
        drivers_str_contains_ci(cls, "Storage") || drivers_str_contains_ci(cls, "Disk") ||
        str_starts_with_ci(hwid, "SCSI\\") || str_starts_with_ci(hwid, "NVME\\")) {
        return DRIVER_CAT_STORAGE;
    }
    if (drivers_str_eq_ci(cls, "USB") || drivers_str_eq_ci(cls, "USBDevice") ||
        drivers_str_eq_ci(cls, "HIDClass") || drivers_str_eq_ci(cls, "Mouse") ||
        drivers_str_eq_ci(cls, "Keyboard") || drivers_str_eq_ci(cls, "Ports") ||
        drivers_str_eq_ci(cls, "Biometric") || drivers_str_eq_ci(cls, "SmartCardReader") ||
        drivers_str_contains_ci(cls, "Human Interface")) {
        return DRIVER_CAT_USB;
    }
    if (drivers_str_eq_ci(cls, "Printer") || drivers_str_eq_ci(cls, "PrintQueue") ||
        drivers_str_eq_ci(cls, "Image") || drivers_str_eq_ci(cls, "Camera") ||
        drivers_str_eq_ci(cls, "WPD") || drivers_str_contains_ci(cls, "Printer") ||
        drivers_str_contains_ci(cls, "Camera") || drivers_str_contains_ci(cls, "Imaging")) {
        return DRIVER_CAT_PRINTER;
    }
    if (drivers_str_eq_ci(cls, "System") || drivers_str_eq_ci(cls, "Processor") ||
        drivers_str_eq_ci(cls, "Computer") || drivers_str_eq_ci(cls, "Firmware") ||
        drivers_str_eq_ci(cls, "Battery") || drivers_str_eq_ci(cls, "SecurityDevices") ||
        drivers_str_eq_ci(cls, "SoftwareComponent") || drivers_str_eq_ci(cls, "Extension") ||
        drivers_str_eq_ci(cls, "Extensions") || drivers_str_contains_ci(cls, "System")) {
        return DRIVER_CAT_SYSTEM;
    }

    /* Name-based fallback for unknown/uninstalled devices */
    if (drivers_str_contains_ci(nm, "Graphics") || drivers_str_contains_ci(nm, "Video") ||
        drivers_str_contains_ci(nm, "Radeon") || drivers_str_contains_ci(nm, "GeForce")) {
        return DRIVER_CAT_DISPLAY;
    }
    if (drivers_str_contains_ci(nm, "Wi-Fi") || drivers_str_contains_ci(nm, "Ethernet") ||
        drivers_str_contains_ci(nm, "Wireless") || drivers_str_contains_ci(nm, "LAN")) {
        return DRIVER_CAT_NETWORK;
    }
    if (drivers_str_contains_ci(nm, "Audio") || drivers_str_contains_ci(nm, "Sound")) {
        return DRIVER_CAT_AUDIO;
    }
    if (drivers_str_contains_ci(nm, "Bluetooth")) {
        return DRIVER_CAT_BLUETOOTH;
    }

    return DRIVER_CAT_OTHER;
}

const char *drivers_category_label(driver_category cat) {
    switch (cat) {
    case DRIVER_CAT_DISPLAY:   return "Display";
    case DRIVER_CAT_NETWORK:   return "Network";
    case DRIVER_CAT_AUDIO:     return "Audio";
    case DRIVER_CAT_BLUETOOTH: return "Bluetooth";
    case DRIVER_CAT_STORAGE:   return "Storage";
    case DRIVER_CAT_SYSTEM:    return "System & Chipset";
    case DRIVER_CAT_USB:       return "USB & Input";
    case DRIVER_CAT_PRINTER:   return "Printers & Cameras";
    default:                   return "Other";
    }
}

const char *drivers_category_icon(driver_category cat) {
    switch (cat) {
    case DRIVER_CAT_DISPLAY:   return CUI_ICON_MONITOR;
    case DRIVER_CAT_NETWORK:   return CUI_ICON_WIFI;
    case DRIVER_CAT_AUDIO:     return CUI_ICON_VOLUME_2;
    case DRIVER_CAT_BLUETOOTH: return CUI_ICON_GLOBE;
    case DRIVER_CAT_STORAGE:   return CUI_ICON_DATABASE;
    case DRIVER_CAT_SYSTEM:    return CUI_ICON_CPU;
    case DRIVER_CAT_USB:       return CUI_ICON_KEYBOARD;
    case DRIVER_CAT_PRINTER:   return CUI_ICON_PRINTER;
    default:                   return CUI_ICON_LAYERS;
    }
}

const char *drivers_problem_description(uint32_t problem_code) {
    switch (problem_code) {
    case 0:  return "Working properly";
    case 1:  return "Device is not configured correctly (Code 1)";
    case 10: return "Device cannot start (Code 10)";
    case 12: return "Not enough free resources (Code 12)";
    case 14: return "Restart required to finish setup (Code 14)";
    case 18: return "Reinstall the drivers for this device (Code 18)";
    case 19: return "Registry configuration is damaged (Code 19)";
    case 22: return "Device is disabled (Code 22)";
    case 24: return "Device is not present or not working (Code 24)";
    case 28: return "Driver is not installed (Code 28)";
    case 29: return "Device is disabled in firmware (Code 29)";
    case 31: return "Windows cannot load required drivers (Code 31)";
    case 32: return "Driver service has been disabled (Code 32)";
    case 37: return "Driver failed to initialize (Code 37)";
    case 39: return "Driver may be corrupted or missing (Code 39)";
    case 43: return "Device reported problems and was stopped (Code 43)";
    case 45: return "Device is currently not connected (Code 45)";
    case 47: return "Device prepared for safe removal (Code 47)";
    case 48: return "Driver software has been blocked (Code 48)";
    case 52: return "Driver signature could not be verified (Code 52)";
    default: return "Device reported a driver error";
    }
}

bool drivers_compute_is_key_hardware(const driver_device *dev) {
    if (!dev) return false;

    /* Never hide broken, missing, disabled, or update-available devices. */
    if (dev->status != DRIVER_STATUS_OK || dev->problem_code != 0) return true;

    /* Always show third-party installed drivers (oem*.inf). */
    if (dev->is_third_party) return true;

    /* Skip pure software/virtual root devices in the clean hardware view. */
    if (str_starts_with_ci(dev->instance_id, "SWD\\") ||
        str_starts_with_ci(dev->instance_id, "ROOT\\") ||
        str_starts_with_ci(dev->instance_id, "HTREE\\") ||
        str_starts_with_ci(dev->instance_id, "STORAGE\\")) {
        return false;
    }

    /* Skip noisy repetitive system classes unless they have a third-party driver or issue. */
    if (drivers_str_eq_ci(dev->device_class, "Processor") ||
        drivers_str_eq_ci(dev->device_class, "Volume") ||
        drivers_str_eq_ci(dev->device_class, "AudioEndpoint") ||
        drivers_str_eq_ci(dev->device_class, "PrintQueue") ||
        drivers_str_eq_ci(dev->device_class, "SoftwareDevice") ||
        drivers_str_eq_ci(dev->device_class, "SoftwareComponent") ||
        drivers_str_eq_ci(dev->device_class, "System")) {
        return false;
    }

    switch (dev->category) {
    case DRIVER_CAT_DISPLAY:
    case DRIVER_CAT_NETWORK:
    case DRIVER_CAT_AUDIO:
    case DRIVER_CAT_BLUETOOTH:
    case DRIVER_CAT_STORAGE:
    case DRIVER_CAT_PRINTER:
        return true;
    case DRIVER_CAT_USB:
        /* Show USB host controllers, hubs, biometric, and camera/comms devices */
        return drivers_str_eq_ci(dev->device_class, "USB") ||
               drivers_str_eq_ci(dev->device_class, "USBDevice") ||
               drivers_str_eq_ci(dev->device_class, "Biometric") ||
               drivers_str_eq_ci(dev->device_class, "Ports");
    default:
        return false;
    }
}

/* ---------------- Hardware ID matching ---------------- */

static bool device_has_hwid_exact(const driver_device *dev, const char *hwid) {
    if (!dev || !hwid || !hwid[0]) return false;
    if (drivers_str_eq_ci(dev->hardware_id, hwid)) return true;

    const char *p = dev->hardware_ids_all;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        if (len > 0 && strlen(hwid) == len) {
            bool match = true;
            for (size_t i = 0; i < len; ++i) {
                if (tolower((unsigned char)p[i]) != tolower((unsigned char)hwid[i])) {
                    match = false;
                    break;
                }
            }
            if (match) return true;
        }
        if (!nl) break;
        p = nl + 1;
    }
    return false;
}

static bool hwid_matches_prefix(const char *a, const char *b) {
    if (!a || !b || !a[0] || !b[0]) return false;
    /* Only consider prefix matching on structured bus IDs (contain '\' and '&'). */
    if (!strchr(a, '\\') || !strchr(b, '\\')) return false;
    size_t la = strlen(a);
    size_t lb = strlen(b);
    size_t min_len = la < lb ? la : lb;
    if (min_len < 16) return false;
    if (la < lb) {
        return str_starts_with_ci(b, a) && (b[la] == '&' || b[la] == '\0');
    }
    return str_starts_with_ci(a, b) && (a[lb] == '&' || a[lb] == '\0');
}

static bool device_has_hwid_prefix(const driver_device *dev, const char *hwid) {
    if (!dev || !hwid || !hwid[0]) return false;
    if (hwid_matches_prefix(dev->hardware_id, hwid)) return true;
    const char *p = dev->hardware_ids_all;
    char line[DRIVER_ID_MAX];
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        if (len > 0 && len < sizeof line) {
            memcpy(line, p, len);
            line[len] = '\0';
            if (hwid_matches_prefix(line, hwid)) return true;
        }
        if (!nl) break;
        p = nl + 1;
    }
    return false;
}

void drivers_match_updates(driver_device_list *devices, driver_update_list *updates) {
    if (!devices || !updates) return;

    /* Reset previous matches */
    for (size_t d = 0; d < devices->count; ++d) {
        devices->items[d].matched_update_idx = -1;
        if (devices->items[d].status == DRIVER_STATUS_UPDATE_AVAILABLE) {
            devices->items[d].status = DRIVER_STATUS_OK;
        }
        devices->items[d].is_key_hardware = drivers_compute_is_key_hardware(&devices->items[d]);
    }

    for (size_t u = 0; u < updates->count; ++u) {
        driver_update *upd = &updates->items[u];
        upd->matched_device_idx = -1;
        upd->matched_device_name[0] = '\0';
        upd->installed_version[0] = '\0';
        upd->installed_date[0] = '\0';

        int best_dev = -1;

        /* Pass 1: exact Hardware ID match */
        if (upd->hardware_id[0]) {
            for (size_t d = 0; d < devices->count; ++d) {
                if (device_has_hwid_exact(&devices->items[d], upd->hardware_id)) {
                    best_dev = (int)d;
                    if (devices->items[d].is_present) break;
                }
            }
        }

        /* Pass 2: prefix Hardware ID match (e.g. VEN&DEV matches VEN&DEV&SUBSYS) */
        if (best_dev < 0 && upd->hardware_id[0]) {
            for (size_t d = 0; d < devices->count; ++d) {
                if (device_has_hwid_prefix(&devices->items[d], upd->hardware_id)) {
                    best_dev = (int)d;
                    if (devices->items[d].is_present) break;
                }
            }
        }

        /* Pass 3: exact device model name match */
        if (best_dev < 0 && upd->driver_model[0]) {
            for (size_t d = 0; d < devices->count; ++d) {
                if (drivers_str_eq_ci(devices->items[d].name, upd->driver_model)) {
                    best_dev = (int)d;
                    break;
                }
            }
        }

        if (best_dev >= 0) {
            driver_device *dev = &devices->items[best_dev];
            upd->matched_device_idx = best_dev;
            snprintf(upd->matched_device_name, sizeof upd->matched_device_name, "%s", dev->name);
            snprintf(upd->installed_version, sizeof upd->installed_version, "%s", dev->version);
            snprintf(upd->installed_date, sizeof upd->installed_date, "%s", dev->date);
            upd->category = dev->category;

            if (dev->matched_update_idx < 0) {
                dev->matched_update_idx = (int)u;
            }
            if (dev->status == DRIVER_STATUS_OK) {
                dev->status = DRIVER_STATUS_UPDATE_AVAILABLE;
            }
            dev->is_key_hardware = true;
        } else {
            upd->category = drivers_classify_device(upd->driver_class, upd->hardware_id,
                                                    upd->driver_model[0] ? upd->driver_model : upd->title);
        }
    }
}

void drivers_crossref_store_in_use(const driver_device_list *devices, driver_store_list *store) {
    if (!store) return;
    for (size_t i = 0; i < store->count; ++i) {
        store->items[i].in_use = false;
        if (!devices || !store->items[i].published_name[0]) continue;
        for (size_t d = 0; d < devices->count; ++d) {
            if (drivers_str_eq_ci(devices->items[d].inf_name, store->items[i].published_name)) {
                store->items[i].in_use = true;
                break;
            }
        }
    }
}

/* ---------------- Version extraction & pnputil parsing ---------------- */

bool drivers_extract_version_from_title(const char *title, char *out, size_t cap) {
    if (!title || !out || cap == 0) return false;
    out[0] = '\0';

    /* Look for dotted numeric tokens with at least 2 dots (e.g. 32.0.15.6636 or 23.80.0.7). */
    const char *best_start = NULL;
    size_t best_len = 0;
    int best_dots = 0;

    const char *p = title;
    while (*p) {
        if (isdigit((unsigned char)*p)) {
            const char *start = p;
            int dots = 0;
            bool valid = true;
            while (*p && (isdigit((unsigned char)*p) || *p == '.')) {
                if (*p == '.') {
                    if (p == start || *(p - 1) == '.' || !isdigit((unsigned char)*(p + 1))) {
                        valid = false;
                        break;
                    }
                    dots++;
                }
                ++p;
            }
            size_t len = (size_t)(p - start);
            /* Must end at word boundary and have 2..4 dots */
            if (valid && dots >= 2 && dots <= 4 && len < cap &&
                (*p == '\0' || isspace((unsigned char)*p) || *p == ')' || *p == ',' || *p == '-')) {
                if (dots > best_dots || (dots == best_dots && len >= best_len)) {
                    best_start = start;
                    best_len = len;
                    best_dots = dots;
                }
            }
        } else {
            ++p;
        }
    }

    if (!best_start || best_len == 0) return false;
    memcpy(out, best_start, best_len);
    out[best_len] = '\0';
    return true;
}

static bool parse_pnputil_date_version(const char *val, char *date_out, size_t date_cap,
                                       uint32_t *ymd_out, char *ver_out, size_t ver_cap) {
    /* Expected format: "MM/DD/YYYY 6.1.7100.0" or "YYYY-MM-DD 1.2.3.4" */
    if (!val || !val[0]) return false;
    unsigned a = 0, b = 0, c = 0;
    int consumed = 0;
    if (sscanf(val, "%u/%u/%u%n", &a, &b, &c, &consumed) == 3 &&
        a >= 1 && a <= 12 && b >= 1 && b <= 31 && c >= 1980 && c <= 2100) {
        snprintf(date_out, date_cap, "%04u-%02u-%02u", c, a, b);
        if (ymd_out) *ymd_out = c * 10000u + a * 100u + b;
    } else if (sscanf(val, "%u-%u-%u%n", &c, &a, &b, &consumed) == 3 &&
               a >= 1 && a <= 12 && b >= 1 && b <= 31 && c >= 1980 && c <= 2100) {
        snprintf(date_out, date_cap, "%04u-%02u-%02u", c, a, b);
        if (ymd_out) *ymd_out = c * 10000u + a * 100u + b;
    } else {
        return false;
    }

    const char *rest = val + consumed;
    while (*rest && isspace((unsigned char)*rest)) ++rest;
    if (*rest) {
        snprintf(ver_out, ver_cap, "%s", rest);
        trim_inplace(ver_out);
    }
    return true;
}

static bool is_guid_value(const char *val) {
    if (!val) return false;
    size_t len = strlen(val);
    return len >= 36 && val[0] == '{' && val[len - 1] == '}';
}

bool drivers_parse_pnputil_enum(const char *text, driver_store_list *out) {
    if (!text || !out) return false;
    driver_store_list_free(out);

    driver_store_entry cur;
    memset(&cur, 0, sizeof cur);
    bool have_cur = false;
    int positional_misc = 0;

    const char *p = text;
    while (*p) {
        const char *eol = p;
        while (*eol && *eol != '\n' && *eol != '\r') ++eol;
        size_t len = (size_t)(eol - p);
        char line[512];
        if (len >= sizeof line) len = sizeof line - 1;
        memcpy(line, p, len);
        line[len] = '\0';

        /* Advance past CRLF / LF */
        p = eol;
        if (*p == '\r') ++p;
        if (*p == '\n') ++p;

        trim_inplace(line);
        if (line[0] == '\0') {
            if (have_cur && cur.published_name[0]) {
                driver_store_list_push(out, &cur);
            }
            memset(&cur, 0, sizeof cur);
            have_cur = false;
            positional_misc = 0;
            continue;
        }

        char *colon = strchr(line, ':');
        if (!colon) continue;
        *colon = '\0';
        char *key = line;
        char *val = colon + 1;
        trim_inplace(key);
        trim_inplace(val);
        if (!val[0]) continue;

        /* Primary English keys */
        if (drivers_str_eq_ci(key, "Published Name")) {
            if (have_cur && cur.published_name[0]) {
                driver_store_list_push(out, &cur);
                memset(&cur, 0, sizeof cur);
                positional_misc = 0;
            }
            snprintf(cur.published_name, sizeof cur.published_name, "%s", val);
            have_cur = true;
        } else if (drivers_str_eq_ci(key, "Original Name")) {
            snprintf(cur.original_name, sizeof cur.original_name, "%s", val);
            have_cur = true;
        } else if (drivers_str_eq_ci(key, "Provider Name")) {
            snprintf(cur.provider, sizeof cur.provider, "%s", val);
            have_cur = true;
        } else if (drivers_str_eq_ci(key, "Class Name")) {
            snprintf(cur.class_name, sizeof cur.class_name, "%s", val);
            have_cur = true;
        } else if (drivers_str_eq_ci(key, "Driver Version")) {
            if (!parse_pnputil_date_version(val, cur.date, sizeof cur.date,
                                            &cur.date_ymd, cur.version, sizeof cur.version)) {
                snprintf(cur.version, sizeof cur.version, "%s", val);
            }
            have_cur = true;
        } else if (drivers_str_eq_ci(key, "Signer Name")) {
            snprintf(cur.signer, sizeof cur.signer, "%s", val);
            have_cur = true;
        } else if (drivers_str_eq_ci(key, "Class GUID") || drivers_str_eq_ci(key, "Extension ID")) {
            /* Intentionally skipped */
        } else {
            /* Localized fallback: recognize by value shape */
            if (drivers_is_oem_inf(val) && !cur.published_name[0]) {
                snprintf(cur.published_name, sizeof cur.published_name, "%s", val);
                have_cur = true;
            } else if (str_ends_with_ci(val, ".inf") && !cur.original_name[0]) {
                snprintf(cur.original_name, sizeof cur.original_name, "%s", val);
                have_cur = true;
            } else if (is_guid_value(val)) {
                /* Skip Class GUID / Extension ID */
            } else if (!cur.date[0] &&
                       parse_pnputil_date_version(val, cur.date, sizeof cur.date,
                                                  &cur.date_ymd, cur.version, sizeof cur.version)) {
                have_cur = true;
            } else if (have_cur) {
                if (positional_misc == 0 && !cur.provider[0]) {
                    snprintf(cur.provider, sizeof cur.provider, "%s", val);
                } else if (positional_misc == 1 && !cur.class_name[0]) {
                    snprintf(cur.class_name, sizeof cur.class_name, "%s", val);
                } else if (!cur.signer[0]) {
                    snprintf(cur.signer, sizeof cur.signer, "%s", val);
                }
                positional_misc++;
            }
        }
    }

    if (have_cur && cur.published_name[0]) {
        driver_store_list_push(out, &cur);
    }
    return true;
}

/* ---------------- URLs & formatting ---------------- */

bool drivers_catalog_search_url(const char *hardware_id, char *out, size_t cap) {
    if (!hardware_id || !hardware_id[0] || !out || cap < 64) return false;
    static const char prefix[] = "https://www.catalog.update.microsoft.com/Search.aspx?q=";
    size_t pos = strlen(prefix);
    if (pos >= cap) return false;
    memcpy(out, prefix, pos);

    for (const unsigned char *p = (const unsigned char *)hardware_id; *p; ++p) {
        unsigned char c = *p;
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            if (pos + 1 >= cap) return false;
            out[pos++] = (char)c;
        } else {
            if (pos + 3 >= cap) return false;
            static const char hex[] = "0123456789ABCDEF";
            out[pos++] = '%';
            out[pos++] = hex[(c >> 4) & 0xF];
            out[pos++] = hex[c & 0xF];
        }
    }
    out[pos] = '\0';
    return true;
}

typedef struct {
    const char *needle;
    const char *vendor;
    const char *url;
} vendor_url_rule;

bool drivers_vendor_support_url(const char *hardware_id, const char *manufacturer,
                                const char *provider, char *vendor_out, size_t vendor_cap,
                                char *url_out, size_t url_cap) {
    if (vendor_out && vendor_cap > 0) vendor_out[0] = '\0';
    if (url_out && url_cap > 0) url_out[0] = '\0';

    static const vendor_url_rule pci_rules[] = {
        { "VEN_10DE", "NVIDIA",   "https://www.nvidia.com/Download/index.aspx" },
        { "VEN_1002", "AMD",      "https://www.amd.com/en/support/download/drivers.html" },
        { "VEN_1022", "AMD",      "https://www.amd.com/en/support/download/drivers.html" },
        { "VEN_8086", "Intel",    "https://www.intel.com/content/www/us/en/download-center/home.html" },
        { "VEN_10EC", "Realtek",  "https://www.realtek.com/Download/Index?cate_id=193" },
        { "VEN_17CB", "Qualcomm", "https://www.qualcomm.com/support" },
        { "VEN_168C", "Qualcomm", "https://www.qualcomm.com/support" },
        { "VEN_14C3", "MediaTek", "https://www.mediatek.com/products/connectivity-and-networking/broadband-wifi" },
        { "VID_046D", "Logitech", "https://support.logi.com/hc/en-us/categories/360001764453" },
        { "VID_1532", "Razer",    "https://mysupport.razer.com/" },
        { "VID_1B1C", "Corsair",  "https://www.corsair.com/us/en/s/downloads" },
    };

    if (hardware_id && hardware_id[0]) {
        for (size_t i = 0; i < sizeof pci_rules / sizeof pci_rules[0]; ++i) {
            if (drivers_str_contains_ci(hardware_id, pci_rules[i].needle)) {
                if (vendor_out && vendor_cap > 0) snprintf(vendor_out, vendor_cap, "%s", pci_rules[i].vendor);
                if (url_out && url_cap > 0) snprintf(url_out, url_cap, "%s", pci_rules[i].url);
                return true;
            }
        }
    }

    static const vendor_url_rule name_rules[] = {
        { "NVIDIA",          "NVIDIA",    "https://www.nvidia.com/Download/index.aspx" },
        { "Advanced Micro",  "AMD",       "https://www.amd.com/en/support/download/drivers.html" },
        { "AMD",             "AMD",       "https://www.amd.com/en/support/download/drivers.html" },
        { "Intel",           "Intel",     "https://www.intel.com/content/www/us/en/download-center/home.html" },
        { "Realtek",         "Realtek",   "https://www.realtek.com/Download/Index?cate_id=193" },
        { "ASUS",            "ASUS",      "https://www.asus.com/support/download-center/" },
        { "ASUSTeK",         "ASUS",      "https://www.asus.com/support/download-center/" },
        { "Lenovo",          "Lenovo",    "https://pcsupport.lenovo.com/" },
        { "Dell",            "Dell",      "https://www.dell.com/support/home/en-us?app=drivers" },
        { "Hewlett-Packard", "HP",        "https://support.hp.com/us-en/drivers" },
        { "HP Inc",          "HP",        "https://support.hp.com/us-en/drivers" },
        { "HP",              "HP",        "https://support.hp.com/us-en/drivers" },
        { "Micro-Star",      "MSI",       "https://www.msi.com/support/download" },
        { "MSI",             "MSI",       "https://www.msi.com/support/download" },
        { "Gigabyte",        "Gigabyte",  "https://www.gigabyte.com/Support" },
        { "Acer",            "Acer",      "https://www.acer.com/us-en/support/drivers-and-manuals" },
        { "ASRock",          "ASRock",    "https://www.asrock.com/support/index.asp" },
        { "Razer",           "Razer",     "https://mysupport.razer.com/" },
        { "Logitech",        "Logitech",  "https://support.logi.com/hc/en-us/categories/360001764453" },
        { "Corsair",         "Corsair",   "https://www.corsair.com/us/en/s/downloads" },
        { "Samsung",         "Samsung",   "https://www.samsung.com/us/support/downloads/" },
        { "Surface",         "Microsoft", "https://support.microsoft.com/en-us/surface/download-drivers-and-firmware-for-surface-09bb2e09-2a4b-cb69-0951-078a7739e120" },
        { "Brother",         "Brother",   "https://support.brother.com/" },
        { "Canon",           "Canon",     "https://www.usa.canon.com/support" },
        { "Epson",           "Epson",     "https://epson.com/Support/sl/s" },
    };

    const char *sources[2] = { manufacturer, provider };
    for (int s = 0; s < 2; ++s) {
        if (!sources[s] || !sources[s][0]) continue;
        for (size_t i = 0; i < sizeof name_rules / sizeof name_rules[0]; ++i) {
            /* Avoid matching "HP" inside unrelated words like "Graphic" */
            if (strcmp(name_rules[i].needle, "HP") == 0) {
                if (!drivers_str_eq_ci(sources[s], "HP")) continue;
            }
            if (drivers_str_contains_ci(sources[s], name_rules[i].needle)) {
                if (vendor_out && vendor_cap > 0) snprintf(vendor_out, vendor_cap, "%s", name_rules[i].vendor);
                if (url_out && url_cap > 0) snprintf(url_out, url_cap, "%s", name_rules[i].url);
                return true;
            }
        }
    }
    return false;
}

void drivers_format_bytes(uint64_t bytes, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (bytes == 0) {
        snprintf(out, cap, "—");
    } else if (bytes < 1024ULL) {
        snprintf(out, cap, "%llu B", (unsigned long long)bytes);
    } else if (bytes < 1024ULL * 1024ULL) {
        snprintf(out, cap, "%.1f KB", (double)bytes / 1024.0);
    } else if (bytes < 1024ULL * 1024ULL * 1024ULL) {
        snprintf(out, cap, "%.1f MB", (double)bytes / (1024.0 * 1024.0));
    } else {
        snprintf(out, cap, "%.2f GB", (double)bytes / (1024.0 * 1024.0 * 1024.0));
    }
}

void drivers_populate_system_urls(driver_system_info *info, const driver_device_list *devices) {
    if (!info) return;
    info->gpu_vendor[0] = '\0';
    info->gpu_name[0] = '\0';
    info->gpu_support_url[0] = '\0';
    info->oem_support_url[0] = '\0';

    if (devices) {
        /* Prefer discrete NVIDIA/AMD GPU over integrated/virtual adapters if multiple exist. */
        int best_gpu = -1;
        int best_score = -1;
        for (size_t i = 0; i < devices->count; ++i) {
            const driver_device *d = &devices->items[i];
            if (!drivers_str_eq_ci(d->device_class, "Display")) continue;
            int score = 1;
            if (drivers_str_contains_ci(d->hardware_id, "VEN_10DE") ||
                drivers_str_contains_ci(d->hardware_id, "VEN_1002")) {
                score = 3;
            } else if (drivers_str_contains_ci(d->hardware_id, "VEN_8086")) {
                score = 2;
            } else if (drivers_str_contains_ci(d->name, "Basic Display") ||
                       drivers_str_contains_ci(d->name, "Virtual")) {
                score = 0;
            }
            if (score > best_score) {
                best_score = score;
                best_gpu = (int)i;
            }
        }
        if (best_gpu >= 0) {
            const driver_device *gpu = &devices->items[best_gpu];
            snprintf(info->gpu_name, sizeof info->gpu_name, "%s", gpu->name);
            drivers_vendor_support_url(gpu->hardware_id, gpu->manufacturer, gpu->provider,
                                       info->gpu_vendor, sizeof info->gpu_vendor,
                                       info->gpu_support_url, sizeof info->gpu_support_url);
        }
    }

    char oem_vendor[64] = { 0 };
    if (!drivers_vendor_support_url(NULL, info->manufacturer, info->product_name,
                                    oem_vendor, sizeof oem_vendor,
                                    info->oem_support_url, sizeof info->oem_support_url)) {
        drivers_vendor_support_url(NULL, info->baseboard_manufacturer, info->baseboard_product,
                                   oem_vendor, sizeof oem_vendor,
                                   info->oem_support_url, sizeof info->oem_support_url);
    }
}
