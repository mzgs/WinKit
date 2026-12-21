#include "sysinfo_model.h"
#include "winkit_common.h"
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <yyjson.h>

/* ---------------- Lifecycle & dynamic array helpers ---------------- */

void sysinfo_snapshot_init(sysinfo_snapshot *snap) {
    if (!snap) return;
    memset(snap, 0, sizeof *snap);
    snap->os.secure_boot_state = -1;
    snap->os.hvci_enabled = -1;
    snap->power.battery_percent = -1;
}

void sysinfo_snapshot_free(sysinfo_snapshot *snap) {
    if (!snap) return;
    free(snap->memory.slots);
    free(snap->gpus);
    free(snap->displays);
    free(snap->disks);
    free(snap->volumes);
    free(snap->adapters);
    sysinfo_snapshot_init(snap);
}

#define SYSINFO_PUSH_IMPL(ptr, count, cap, item, elem_type) do { \
    if ((count) >= (cap)) { \
        size_t next = (cap) ? (cap) * 2 : 8; \
        elem_type *grown = realloc((ptr), next * sizeof(elem_type)); \
        if (!grown) return false; \
        (ptr) = grown; \
        (cap) = next; \
    } \
    (ptr)[(count)++] = *(item); \
    return true; \
} while (0)

bool sysinfo_memory_push_slot(sysinfo_memory *mem, const sysinfo_ram_slot *slot) {
    if (!mem || !slot) return false;
    SYSINFO_PUSH_IMPL(mem->slots, mem->slot_count, mem->slot_cap, slot, sysinfo_ram_slot);
}

bool sysinfo_snapshot_push_gpu(sysinfo_snapshot *snap, const sysinfo_gpu *gpu) {
    if (!snap || !gpu) return false;
    SYSINFO_PUSH_IMPL(snap->gpus, snap->gpu_count, snap->gpu_cap, gpu, sysinfo_gpu);
}

bool sysinfo_snapshot_push_display(sysinfo_snapshot *snap, const sysinfo_display *disp) {
    if (!snap || !disp) return false;
    SYSINFO_PUSH_IMPL(snap->displays, snap->display_count, snap->display_cap, disp, sysinfo_display);
}

bool sysinfo_snapshot_push_disk(sysinfo_snapshot *snap, const sysinfo_disk *disk) {
    if (!snap || !disk) return false;
    SYSINFO_PUSH_IMPL(snap->disks, snap->disk_count, snap->disk_cap, disk, sysinfo_disk);
}

bool sysinfo_snapshot_push_volume(sysinfo_snapshot *snap, const sysinfo_volume *vol) {
    if (!snap || !vol) return false;
    SYSINFO_PUSH_IMPL(snap->volumes, snap->volume_count, snap->volume_cap, vol, sysinfo_volume);
}

bool sysinfo_snapshot_push_adapter(sysinfo_snapshot *snap, const sysinfo_net_adapter *adapter) {
    if (!snap || !adapter) return false;
    SYSINFO_PUSH_IMPL(snap->adapters, snap->adapter_count, snap->adapter_cap, adapter, sysinfo_net_adapter);
}

static bool copy_array_helper(void **dst_ptr, size_t *dst_count, size_t *dst_cap,
                              const void *src_ptr, size_t src_count, size_t elem_size) {
    *dst_ptr = NULL;
    *dst_count = 0;
    *dst_cap = 0;
    if (src_count == 0 || !src_ptr) return true;
    void *buf = malloc(src_count * elem_size);
    if (!buf) return false;
    memcpy(buf, src_ptr, src_count * elem_size);
    *dst_ptr = buf;
    *dst_count = src_count;
    *dst_cap = src_count;
    return true;
}

bool sysinfo_snapshot_copy(sysinfo_snapshot *dst, const sysinfo_snapshot *src) {
    if (!dst || !src) return false;
    sysinfo_snapshot tmp;
    sysinfo_snapshot_init(&tmp);
    tmp.os = src->os;
    tmp.cpu = src->cpu;
    tmp.memory = src->memory;
    tmp.memory.slots = NULL;
    tmp.memory.slot_count = 0;
    tmp.memory.slot_cap = 0;
    tmp.board = src->board;
    tmp.power = src->power;
    snprintf(tmp.collected_at, sizeof tmp.collected_at, "%s", src->collected_at);

    bool ok = copy_array_helper((void **)&tmp.memory.slots, &tmp.memory.slot_count, &tmp.memory.slot_cap,
                                src->memory.slots, src->memory.slot_count, sizeof(sysinfo_ram_slot)) &&
              copy_array_helper((void **)&tmp.gpus, &tmp.gpu_count, &tmp.gpu_cap,
                                src->gpus, src->gpu_count, sizeof(sysinfo_gpu)) &&
              copy_array_helper((void **)&tmp.displays, &tmp.display_count, &tmp.display_cap,
                                src->displays, src->display_count, sizeof(sysinfo_display)) &&
              copy_array_helper((void **)&tmp.disks, &tmp.disk_count, &tmp.disk_cap,
                                src->disks, src->disk_count, sizeof(sysinfo_disk)) &&
              copy_array_helper((void **)&tmp.volumes, &tmp.volume_count, &tmp.volume_cap,
                                src->volumes, src->volume_count, sizeof(sysinfo_volume)) &&
              copy_array_helper((void **)&tmp.adapters, &tmp.adapter_count, &tmp.adapter_cap,
                                src->adapters, src->adapter_count, sizeof(sysinfo_net_adapter));
    if (!ok) {
        sysinfo_snapshot_free(&tmp);
        return false;
    }
    sysinfo_snapshot_free(dst);
    *dst = tmp;
    return true;
}

/* ---------------- String & placeholder helpers ---------------- */

bool sysinfo_str_contains_ci(const char *haystack, const char *needle) {
    return winkit_str_contains_ci(haystack, needle);
}

void sysinfo_trim_spaces(char *s) {
    if (!s || !s[0]) return;
    size_t len = strlen(s);
    size_t start = 0;
    while (start < len && isspace((unsigned char)s[start])) ++start;
    size_t end = len;
    while (end > start && isspace((unsigned char)s[end - 1])) --end;

    /* Collapse interior runs of whitespace into single spaces */
    size_t out = 0;
    bool prev_space = false;
    for (size_t i = start; i < end; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (isspace(c)) {
            if (!prev_space) {
                s[out++] = ' ';
                prev_space = true;
            }
        } else {
            s[out++] = (char)c;
            prev_space = false;
        }
    }
    s[out] = '\0';
}

bool sysinfo_is_placeholder_string(const char *s) {
    if (!s || !s[0]) return true;
    char tmp[128];
    snprintf(tmp, sizeof tmp, "%s", s);
    sysinfo_trim_spaces(tmp);
    if (!tmp[0]) return true;

    static const char *const k_placeholders[] = {
        "to be filled by o.e.m.",
        "default string",
        "system manufacturer",
        "system product name",
        "system version",
        "system serial number",
        "base board serial number",
        "not specified",
        "not available",
        "none",
        "unknown",
        "n/a",
        "00000000",
        "0000000000000000",
        "123456789",
        "o.e.m.",
        "sku",
        "chassis serial number",
    };
    for (size_t i = 0; i < sizeof k_placeholders / sizeof k_placeholders[0]; ++i) {
        if (winkit_str_eq_ci(tmp, k_placeholders[i])) return true;
    }
    return false;
}

void sysinfo_normalize_windows_product_name(char *product_name, size_t cap, uint32_t build_major) {
    if (!product_name || cap == 0 || build_major < 22000) return;
    const char *prefix = "Windows 10";
    size_t plen = strlen(prefix);
    if (strncmp(product_name, prefix, plen) == 0 &&
        (product_name[plen] == '\0' || product_name[plen] == ' ')) {
        char copy[128];
        snprintf(copy, sizeof copy, "Windows 11%s", product_name + plen);
        snprintf(product_name, cap, "%s", copy);
    }
}

/* ---------------- Formatting helpers ---------------- */

void sysinfo_format_bytes(uint64_t bytes, char *out, size_t cap) {
    winkit_format_bytes(bytes, WINKIT_BYTES_EXACT_WHOLE, out, cap);
}

void sysinfo_format_bytes_decimal(uint64_t bytes, char *out, size_t cap) {
    winkit_format_bytes(bytes, WINKIT_BYTES_DECIMAL_DISK, out, cap);
}

void sysinfo_format_freq_mhz(uint32_t mhz, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (mhz == 0) {
        snprintf(out, cap, "—");
    } else if (mhz >= 1000) {
        snprintf(out, cap, "%.2f GHz", (double)mhz / 1000.0);
    } else {
        snprintf(out, cap, "%u MHz", (unsigned)mhz);
    }
}

void sysinfo_format_link_speed(uint64_t bps, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (bps == 0) {
        snprintf(out, cap, "—");
    } else if (bps >= 1000000000ULL) {
        double gbps = (double)bps / 1e9;
        if (bps % 1000000000ULL == 0) {
            snprintf(out, cap, "%llu Gbps", (unsigned long long)(bps / 1000000000ULL));
        } else {
            snprintf(out, cap, "%.1f Gbps", gbps);
        }
    } else if (bps >= 1000000ULL) {
        snprintf(out, cap, "%llu Mbps", (unsigned long long)(bps / 1000000ULL));
    } else if (bps >= 1000ULL) {
        snprintf(out, cap, "%llu Kbps", (unsigned long long)(bps / 1000ULL));
    } else {
        snprintf(out, cap, "%llu bps", (unsigned long long)bps);
    }
}

void sysinfo_format_uptime(uint64_t seconds, char *out, size_t cap) {
    if (!out || cap == 0) return;
    uint64_t days = seconds / 86400ULL;
    uint64_t hours = (seconds % 86400ULL) / 3600ULL;
    uint64_t mins = (seconds % 3600ULL) / 60ULL;
    uint64_t secs = seconds % 60ULL;
    if (days > 0) {
        snprintf(out, cap, "%llud %02lluh %02llum %02llus",
                 (unsigned long long)days, (unsigned long long)hours,
                 (unsigned long long)mins, (unsigned long long)secs);
    } else if (hours > 0) {
        snprintf(out, cap, "%lluh %02llum %02llus",
                 (unsigned long long)hours, (unsigned long long)mins,
                 (unsigned long long)secs);
    } else {
        snprintf(out, cap, "%llum %02llus",
                 (unsigned long long)mins, (unsigned long long)secs);
    }
}

const char *sysinfo_secure_boot_text(int state) {
    if (state == 1) return "Enabled";
    if (state == 0) return "Disabled";
    return "Unavailable";
}

void sysinfo_mask_product_key(const char *key, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!key || !key[0]) return;
    size_t len = strlen(key);
    if (len >= 5) {
        snprintf(out, cap, "XXXXX-XXXXX-XXXXX-XXXXX-%s", key + (len - 5));
    } else {
        snprintf(out, cap, "XXXXX-XXXXX-XXXXX-XXXXX-XXXXX");
    }
}

void sysinfo_format_battery_chemistry(const char *raw_chem, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!raw_chem || !raw_chem[0]) return;

    char clean[24];
    size_t n = 0;
    for (size_t i = 0; raw_chem[i] && n + 1 < sizeof clean; ++i) {
        unsigned char c = (unsigned char)raw_chem[i];
        if (c >= 0x20 && c <= 0x7E) clean[n++] = (char)c;
    }
    clean[n] = '\0';
    sysinfo_trim_spaces(clean);
    if (!clean[0]) return;

    if (winkit_str_eq_ci(clean, "LION") || winkit_str_eq_ci(clean, "LI-I")) {
        snprintf(out, cap, "Li-Ion");
    } else if (winkit_str_eq_ci(clean, "LIPO") || winkit_str_eq_ci(clean, "LIP") ||
               winkit_str_eq_ci(clean, "LI-P")) {
        snprintf(out, cap, "Li-Po");
    } else if (winkit_str_eq_ci(clean, "PBAC")) {
        snprintf(out, cap, "Lead-Acid");
    } else if (winkit_str_eq_ci(clean, "NICD")) {
        snprintf(out, cap, "NiCd");
    } else if (winkit_str_eq_ci(clean, "NIMH")) {
        snprintf(out, cap, "NiMH");
    } else if (winkit_str_eq_ci(clean, "NIZN")) {
        snprintf(out, cap, "NiZn");
    } else if (winkit_str_eq_ci(clean, "RAM")) {
        snprintf(out, cap, "Alkaline");
    } else {
        snprintf(out, cap, "%s", clean);
    }
}

void sysinfo_compute_battery_health(sysinfo_power *pwr) {
    if (!pwr) return;
    if (pwr->design_capacity_mwh == 0 || pwr->full_charge_capacity_mwh == 0) {
        pwr->has_battery_health = false;
        pwr->health_percent = 0.0f;
        pwr->wear_percent = 0.0f;
        return;
    }
    double health = (double)pwr->full_charge_capacity_mwh * 100.0 / (double)pwr->design_capacity_mwh;
    if (health < 0.0) health = 0.0;
    if (health > 100.0) health = 100.0;
    pwr->health_percent = (float)health;
    pwr->wear_percent = (float)(100.0 - health);
    if (pwr->wear_percent < 0.0f) pwr->wear_percent = 0.0f;
    pwr->has_battery_health = true;
}

static void format_u32_grouped(uint32_t v, char *out, size_t cap) {
    char raw[16];
    int n = snprintf(raw, sizeof raw, "%u", (unsigned)v);
    if (n <= 0 || !out || cap == 0) {
        if (out && cap > 0) out[0] = '\0';
        return;
    }
    size_t len = (size_t)n;
    size_t o = 0;
    for (size_t i = 0; i < len && o + 1 < cap; ++i) {
        if (i > 0 && ((len - i) % 3) == 0 && o + 2 < cap) {
            out[o++] = ',';
        }
        out[o++] = raw[i];
    }
    out[o] = '\0';
}

void sysinfo_format_battery_capacity_mwh(uint32_t mwh, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (mwh == 0) {
        snprintf(out, cap, "—");
    } else if (mwh >= 1000u) {
        char grouped[20];
        format_u32_grouped(mwh, grouped, sizeof grouped);
        snprintf(out, cap, "%.1f Wh (%s mWh)", (double)mwh / 1000.0, grouped);
    } else {
        snprintf(out, cap, "%u mWh", (unsigned)mwh);
    }
}

void sysinfo_format_battery_health_text(const sysinfo_power *pwr, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (!pwr || !pwr->has_battery_health) {
        snprintf(out, cap, "—");
        return;
    }
    snprintf(out, cap, "%.1f%% health (%.1f%% wear)",
             (double)pwr->health_percent, (double)pwr->wear_percent);
}

bool sysinfo_is_valid_temp_c(float temp_c) {
    return temp_c >= 5.0f && temp_c <= 130.0f;
}

bool sysinfo_resolve_cpu_temp(const sysinfo_snapshot *snap, const sysinfo_telemetry *tel, float *temp_out) {
    if (tel && tel->has_cpu_temp && sysinfo_is_valid_temp_c(tel->cpu_temp_c)) {
        if (temp_out) *temp_out = tel->cpu_temp_c;
        return true;
    }
    if (snap && snap->cpu.has_temp && sysinfo_is_valid_temp_c(snap->cpu.temp_c)) {
        if (temp_out) *temp_out = snap->cpu.temp_c;
        return true;
    }
    if (temp_out) *temp_out = 0.0f;
    return false;
}

bool sysinfo_resolve_gpu_temp(const sysinfo_snapshot *snap, const sysinfo_telemetry *tel, size_t idx, float *temp_out) {
    if (tel && (int)idx < tel->gpu_temp_count && idx < SYSINFO_MAX_GPU_TEMPS &&
        tel->gpu_has_temp[idx] && sysinfo_is_valid_temp_c(tel->gpu_temp_c[idx])) {
        if (temp_out) *temp_out = tel->gpu_temp_c[idx];
        return true;
    }
    if (snap && idx < snap->gpu_count && snap->gpus[idx].has_temp && sysinfo_is_valid_temp_c(snap->gpus[idx].temp_c)) {
        if (temp_out) *temp_out = snap->gpus[idx].temp_c;
        return true;
    }
    if (temp_out) *temp_out = 0.0f;
    return false;
}

bool sysinfo_resolve_disk_temp(const sysinfo_snapshot *snap, const sysinfo_telemetry *tel, int disk_index, float *temp_out) {
    if (disk_index >= 0) {
        if (tel) {
            for (int i = 0; i < tel->disk_temp_count && i < SYSINFO_MAX_DISK_TEMPS; ++i) {
                if (tel->disk_temp_index[i] == disk_index &&
                    tel->disk_has_temp[i] && sysinfo_is_valid_temp_c(tel->disk_temp_c[i])) {
                    if (temp_out) *temp_out = tel->disk_temp_c[i];
                    return true;
                }
            }
        }
        if (snap) {
            for (size_t i = 0; i < snap->disk_count; ++i) {
                if (snap->disks[i].disk_index == disk_index &&
                    snap->disks[i].has_temp && sysinfo_is_valid_temp_c(snap->disks[i].temp_c)) {
                    if (temp_out) *temp_out = snap->disks[i].temp_c;
                    return true;
                }
            }
        }
    }
    if (temp_out) *temp_out = 0.0f;
    return false;
}

bool sysinfo_decode_smart_temp_c(const uint8_t *vendor_specific, size_t len, float *temp_c_out) {
    if (!vendor_specific || len < 14 || !temp_c_out) return false;
    bool found_190 = false;
    float temp_190 = 0.0f;

    /* Standard 362-byte SMART data: 2-byte version header followed by 12-byte attributes. */
    for (size_t off = 2; off + 12 <= len; off += 12) {
        uint8_t id = vendor_specific[off];
        if (id == 0) continue;
        float c = (float)vendor_specific[off + 5];
        if (c < 5.0f || c > 95.0f) continue;

        if (id == 0xC2u) { /* 194: Temperature_Celsius (preferred) */
            *temp_c_out = c;
            return true;
        }
        if (id == 0xBEu && !found_190) { /* 190: Airflow_Temperature_Cel */
            temp_190 = c;
            found_190 = true;
        }
    }
    if (found_190) {
        *temp_c_out = temp_190;
        return true;
    }
    return false;
}

float sysinfo_kelvin_tenths_to_c(uint32_t tenths_kelvin) {
    return ((float)tenths_kelvin / 10.0f) - 273.15f;
}

float sysinfo_kelvin_to_c(uint32_t kelvin) {
    return (float)kelvin - 273.15f;
}

float sysinfo_deci_c_to_c(uint32_t deci_c) {
    return (float)deci_c / 10.0f;
}

void sysinfo_format_temp_c(float temp_c, bool valid, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (!valid || !sysinfo_is_valid_temp_c(temp_c)) {
        snprintf(out, cap, "— °C");
        return;
    }
    int rounded = (int)(temp_c + 0.5f);
    snprintf(out, cap, "%d °C", rounded);
}

const char *sysinfo_pci_vendor_name(uint32_t vendor_id) {
    switch (vendor_id) {
    case 0x10DE: return "NVIDIA";
    case 0x1002: return "AMD";
    case 0x1022: return "AMD";
    case 0x8086: return "Intel";
    case 0x1414: return "Microsoft";
    case 0x5143: return "Qualcomm";
    case 0x15AD: return "VMware";
    case 0x1234: return "QEMU";
    case 0x1AB8: return "Parallels";
    case 0x80EE: return "VirtualBox";
    default:     return "Unknown";
    }
}

const char *sysinfo_smbios_memory_type_name(uint8_t type_code) {
    switch (type_code) {
    case 0x0F: return "SDRAM";
    case 0x12: return "DDR";
    case 0x13: return "DDR2";
    case 0x14: return "DDR2 FB-DIMM";
    case 0x18: return "DDR3";
    case 0x1A: return "DDR4";
    case 0x1B: return "LPDDR";
    case 0x1C: return "LPDDR2";
    case 0x1D: return "LPDDR3";
    case 0x1E: return "LPDDR4";
    case 0x20: return "HBM";
    case 0x21: return "HBM2";
    case 0x22: return "DDR5";
    case 0x23: return "LPDDR5";
    case 0x24: return "LPDDR5X";
    default:   return "Unknown";
    }
}

const char *sysinfo_smbios_form_factor_name(uint8_t form_code) {
    switch (form_code) {
    case 0x03: return "SIMM";
    case 0x04: return "SIP";
    case 0x05: return "Chip";
    case 0x06: return "DIP";
    case 0x09: return "DIMM";
    case 0x0A: return "TSOP";
    case 0x0B: return "Row of chips";
    case 0x0C: return "RIMM";
    case 0x0D: return "SODIMM";
    case 0x0E: return "SRIMM";
    case 0x0F: return "FB-DIMM";
    case 0x10: return "Die";
    default:   return "Unknown";
    }
}

const char *sysinfo_smbios_chassis_type_name(uint8_t chassis_code) {
    switch (chassis_code & 0x7Fu) {
    case 0x03: return "Desktop";
    case 0x04: return "Low Profile Desktop";
    case 0x05: return "Pizza Box";
    case 0x06: return "Mini Tower";
    case 0x07: return "Tower";
    case 0x08: return "Portable";
    case 0x09: return "Laptop";
    case 0x0A: return "Notebook";
    case 0x0B: return "Hand Held";
    case 0x0D: return "All-in-One";
    case 0x0E: return "Sub Notebook";
    case 0x0F: return "Space-Saving";
    case 0x10: return "Lunch Box";
    case 0x11: return "Server Chassis";
    case 0x17: return "Rack Mount";
    case 0x18: return "Sealed-Case PC";
    case 0x1E: return "Tablet";
    case 0x1F: return "Convertible";
    case 0x20: return "Detachable";
    case 0x22: return "Embedded PC";
    case 0x23: return "Mini PC";
    case 0x24: return "Stick PC";
    default:   return "Unknown";
    }
}

/* ---------------- SMBIOS RawSMBIOSData parser ---------------- */

static uint16_t read_u16_le(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t read_u32_le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void smbios_copy_string(const uint8_t *str_base, size_t str_area_len,
                               uint8_t idx, char *out, size_t out_cap) {
    if (!out || out_cap == 0) return;
    out[0] = '\0';
    if (idx == 0 || !str_base || str_area_len == 0) return;

    size_t pos = 0;
    uint8_t current = 1;
    while (pos < str_area_len) {
        if (str_base[pos] == 0) break;
        size_t start = pos;
        while (pos < str_area_len && str_base[pos] != 0) ++pos;
        size_t slen = pos - start;
        if (current == idx) {
            size_t copy_len = slen < out_cap - 1 ? slen : out_cap - 1;
            memcpy(out, str_base + start, copy_len);
            out[copy_len] = '\0';
            sysinfo_trim_spaces(out);
            return;
        }
        ++current;
        if (pos < str_area_len) ++pos; /* skip NUL */
    }
}

static void smbios_assign_field(const uint8_t *rec, uint8_t rec_len, uint8_t offset,
                                const uint8_t *strs, size_t str_area_len,
                                char *dst, size_t dst_cap) {
    if (rec_len <= offset || !dst || dst_cap == 0) return;
    char buf[128];
    smbios_copy_string(strs, str_area_len, rec[offset], buf, sizeof buf);
    if (!sysinfo_is_placeholder_string(buf)) {
        snprintf(dst, dst_cap, "%s", buf);
    }
}

bool sysinfo_parse_smbios_raw(const uint8_t *raw_data, size_t raw_size,
                              sysinfo_board *board_out, sysinfo_memory *mem_out) {
    if (!raw_data || raw_size < 8) return false;

    uint8_t major = raw_data[1];
    uint8_t minor = raw_data[2];
    uint32_t table_len = read_u32_le(raw_data + 4);
    if (table_len == 0) return false;
    if ((size_t)table_len > raw_size - 8) {
        table_len = (uint32_t)(raw_size - 8);
    }

    if (board_out && (major > 0 || minor > 0)) {
        snprintf(board_out->smbios_version, sizeof board_out->smbios_version,
                 "%u.%u", (unsigned)major, (unsigned)minor);
    }

    const uint8_t *table = raw_data + 8;
    size_t pos = 0;
    bool parsed_any = false;

    while (pos + 4 <= (size_t)table_len) {
        uint8_t type = table[pos];
        uint8_t len = table[pos + 1];
        if (len < 4 || pos + len > (size_t)table_len) break;

        /* Find end of string-set section (double NUL) */
        size_t str_start = pos + len;
        size_t next = str_start;
        bool found_end = false;
        while (next + 1 < (size_t)table_len) {
            if (table[next] == 0 && table[next + 1] == 0) {
                next += 2;
                found_end = true;
                break;
            }
            ++next;
        }
        if (!found_end) {
            next = (size_t)table_len;
        }
        size_t str_area_len = (next > str_start) ? (next - str_start) : 0;
        const uint8_t *rec = table + pos;
        const uint8_t *strs = table + str_start;
        parsed_any = true;

        if (type == 127) {
            break; /* End-of-Table */
        } else if (type == 0 && board_out) {
            smbios_assign_field(rec, len, 0x04, strs, str_area_len, board_out->bios_vendor, sizeof board_out->bios_vendor);
            smbios_assign_field(rec, len, 0x05, strs, str_area_len, board_out->bios_version, sizeof board_out->bios_version);
            smbios_assign_field(rec, len, 0x08, strs, str_area_len, board_out->bios_date, sizeof board_out->bios_date);
        } else if (type == 1 && board_out) {
            smbios_assign_field(rec, len, 0x04, strs, str_area_len, board_out->system_manufacturer, sizeof board_out->system_manufacturer);
            smbios_assign_field(rec, len, 0x05, strs, str_area_len, board_out->system_product, sizeof board_out->system_product);
        } else if (type == 2 && board_out) {
            smbios_assign_field(rec, len, 0x04, strs, str_area_len, board_out->board_manufacturer, sizeof board_out->board_manufacturer);
            smbios_assign_field(rec, len, 0x05, strs, str_area_len, board_out->board_product, sizeof board_out->board_product);
            smbios_assign_field(rec, len, 0x06, strs, str_area_len, board_out->board_version, sizeof board_out->board_version);
        } else if (type == 3 && board_out && len > 0x05) {
            const char *ct = sysinfo_smbios_chassis_type_name(rec[0x05]);
            if (strcmp(ct, "Unknown") != 0 && !board_out->chassis_type[0]) {
                snprintf(board_out->chassis_type, sizeof board_out->chassis_type, "%s", ct);
            }
        } else if (type == 16 && mem_out && len >= 0x0F) {
            if (rec[0x05] == 0x03) { /* System Memory */
                mem_out->total_slots += read_u16_le(rec + 0x0D);
            }
        } else if (type == 17 && mem_out && len >= 0x15) {
            sysinfo_ram_slot slot;
            memset(&slot, 0, sizeof slot);

            uint16_t raw_sz = read_u16_le(rec + 0x0C);
            if (raw_sz == 0x7FFFu && len >= 0x20) {
                uint32_t ext_mb = read_u32_le(rec + 0x1C) & 0x7FFFFFFFu;
                slot.size_bytes = (uint64_t)ext_mb * 1024ULL * 1024ULL;
            } else if (raw_sz != 0 && raw_sz != 0xFFFFu) {
                if (raw_sz & 0x8000u) {
                    slot.size_bytes = (uint64_t)(raw_sz & 0x7FFFu) * 1024ULL;
                } else {
                    slot.size_bytes = (uint64_t)raw_sz * 1024ULL * 1024ULL;
                }
            }
            slot.populated = slot.size_bytes > 0;

            snprintf(slot.form_factor, sizeof slot.form_factor, "%s",
                     sysinfo_smbios_form_factor_name(rec[0x0E]));
            smbios_copy_string(strs, str_area_len, rec[0x10],
                               slot.device_locator, sizeof slot.device_locator);
            snprintf(slot.memory_type, sizeof slot.memory_type, "%s",
                     sysinfo_smbios_memory_type_name(rec[0x12]));

            if (len >= 0x17) {
                uint16_t spd = read_u16_le(rec + 0x15);
                if (spd == 0xFFFFu && len >= 0x58) {
                    slot.speed_mts = read_u32_le(rec + 0x54);
                } else if (spd != 0xFFFFu) {
                    slot.speed_mts = spd;
                }
            }
            smbios_assign_field(rec, len, 0x17, strs, str_area_len, slot.manufacturer, sizeof slot.manufacturer);
            smbios_assign_field(rec, len, 0x1A, strs, str_area_len, slot.part_number, sizeof slot.part_number);
            if (len >= 0x22) {
                uint16_t cspd = read_u16_le(rec + 0x20);
                if (cspd == 0xFFFFu && len >= 0x5C) {
                    slot.configured_speed_mts = read_u32_le(rec + 0x58);
                } else if (cspd != 0xFFFFu) {
                    slot.configured_speed_mts = cspd;
                }
            }

            if (slot.populated) {
                mem_out->used_slots++;
                if (!mem_out->primary_type[0] && strcmp(slot.memory_type, "Unknown") != 0) {
                    snprintf(mem_out->primary_type, sizeof mem_out->primary_type, "%s", slot.memory_type);
                }
                uint32_t eff_speed = slot.configured_speed_mts ? slot.configured_speed_mts : slot.speed_mts;
                if (mem_out->primary_speed_mts == 0 && eff_speed > 0) {
                    mem_out->primary_speed_mts = eff_speed;
                }
            }

            sysinfo_memory_push_slot(mem_out, &slot);
        }

        pos = next;
    }

    if (mem_out && mem_out->total_slots < mem_out->slot_count) {
        mem_out->total_slots = (uint32_t)mem_out->slot_count;
    }

    return parsed_any;
}

/* ---------------- Live history helper ---------------- */

void sysinfo_telemetry_push_sample(sysinfo_telemetry *t, float cpu_pct) {
    if (!t) return;
    if (cpu_pct < 0.0f) cpu_pct = 0.0f;
    if (cpu_pct > 100.0f) cpu_pct = 100.0f;

    if (t->history_count < SYSINFO_HISTORY_CAP) {
        t->cpu_history[t->history_count++] = cpu_pct;
    } else {
        memmove(t->cpu_history, t->cpu_history + 1, (SYSINFO_HISTORY_CAP - 1) * sizeof(float));
        t->cpu_history[SYSINFO_HISTORY_CAP - 1] = cpu_pct;
    }
}

/* ---------------- Dynamic string builder for reports ---------------- */

typedef struct {
    char *data;
    size_t len;
    size_t cap;
    bool oom;
} str_builder;

static void sb_appendf(str_builder *sb, const char *fmt, ...) {
    if (sb->oom) return;
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int needed = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (needed < 0) {
        va_end(ap2);
        return;
    }
    size_t req = sb->len + (size_t)needed + 1;
    if (req > sb->cap) {
        size_t next = sb->cap ? sb->cap * 2 : 2048;
        while (next < req) next *= 2;
        char *grown = realloc(sb->data, next);
        if (!grown) {
            va_end(ap2);
            sb->oom = true;
            return;
        }
        sb->data = grown;
        sb->cap = next;
    }
    vsnprintf(sb->data + sb->len, sb->cap - sb->len, fmt, ap2);
    va_end(ap2);
    sb->len += (size_t)needed;
}

static const char *or_dash(const char *s) {
    return (s && s[0]) ? s : "—";
}

static void sb_append_raw(str_builder *sb, const char *s, size_t len) {
    if (sb->oom || !s || len == 0) return;
    size_t req = sb->len + len + 1;
    if (req > sb->cap) {
        size_t next = sb->cap ? sb->cap * 2 : 2048;
        while (next < req) next *= 2;
        char *grown = realloc(sb->data, next);
        if (!grown) {
            sb->oom = true;
            return;
        }
        sb->data = grown;
        sb->cap = next;
    }
    memcpy(sb->data + sb->len, s, len);
    sb->len += len;
    sb->data[sb->len] = '\0';
}

static void sb_append_md_cell(str_builder *sb, const char *s) {
    if (!s || !s[0]) {
        sb_append_raw(sb, "—", strlen("—"));
        return;
    }
    for (const char *p = s; *p; ++p) {
        if (*p == '|') {
            sb_append_raw(sb, "\\|", 2);
        } else if (*p == '\r' || *p == '\n') {
            sb_append_raw(sb, " ", 1);
        } else {
            sb_append_raw(sb, p, 1);
        }
    }
}

static void sb_append_html(str_builder *sb, const char *s) {
    if (!s || !s[0]) return;
    for (const char *p = s; *p; ++p) {
        switch (*p) {
        case '&':  sb_append_raw(sb, "&amp;", 5);  break;
        case '<':  sb_append_raw(sb, "&lt;", 4);   break;
        case '>':  sb_append_raw(sb, "&gt;", 4);   break;
        case '"':  sb_append_raw(sb, "&quot;", 6); break;
        case '\'': sb_append_raw(sb, "&#39;", 5);  break;
        default:   sb_append_raw(sb, p, 1);        break;
        }
    }
}

static void sb_append_html_or_dash(str_builder *sb, const char *s) {
    sb_append_html(sb, or_dash(s));
}

char *sysinfo_format_summary_text(const sysinfo_snapshot *snap, const sysinfo_telemetry *tel) {
    if (!snap) return NULL;
    str_builder sb = { 0 };

    char ram_str[48], clock_str[32], uptime_str[48];
    uint64_t ram_total = snap->memory.installed_bytes ? snap->memory.installed_bytes : snap->memory.total_usable_bytes;
    sysinfo_format_bytes(ram_total, ram_str, sizeof ram_str);
    sysinfo_format_freq_mhz(snap->cpu.max_mhz ? snap->cpu.max_mhz : snap->cpu.base_mhz,
                            clock_str, sizeof clock_str);
    uint64_t up = (tel && tel->valid) ? tel->uptime_seconds : snap->os.uptime_seconds;
    sysinfo_format_uptime(up, uptime_str, sizeof uptime_str);

    sb_appendf(&sb, "OS: %s", or_dash(snap->os.product_name));
    if (snap->os.display_version[0]) sb_appendf(&sb, " %s", snap->os.display_version);
    if (snap->os.build_number[0]) sb_appendf(&sb, " (Build %s)", snap->os.build_number);
    if (snap->os.arch[0]) sb_appendf(&sb, " [%s]", snap->os.arch);
    sb_appendf(&sb, "\n");

    sb_appendf(&sb, "CPU: %s (%u cores / %u threads @ %s)",
               or_dash(snap->cpu.name),
               (unsigned)snap->cpu.physical_cores,
               (unsigned)snap->cpu.logical_processors,
               clock_str);
    {
        float ct = 0.0f;
        if (sysinfo_resolve_cpu_temp(snap, tel, &ct)) {
            char tbuf[24];
            sysinfo_format_temp_c(ct, true, tbuf, sizeof tbuf);
            sb_appendf(&sb, " [%s]", tbuf);
        }
    }
    sb_appendf(&sb, "\n");

    sb_appendf(&sb, "Memory: %s", ram_str);
    if (snap->memory.primary_type[0]) sb_appendf(&sb, " %s", snap->memory.primary_type);
    if (snap->memory.primary_speed_mts > 0) sb_appendf(&sb, " @ %u MT/s", (unsigned)snap->memory.primary_speed_mts);
    sb_appendf(&sb, "\n");

    for (size_t i = 0; i < snap->gpu_count; ++i) {
        const sysinfo_gpu *g = &snap->gpus[i];
        if (g->is_software && snap->gpu_count > 1) continue;
        char vram[32];
        sysinfo_format_bytes(g->dedicated_vram_bytes, vram, sizeof vram);
        sb_appendf(&sb, "GPU: %s", or_dash(g->name));
        if (g->dedicated_vram_bytes > 0) sb_appendf(&sb, " (%s VRAM)", vram);
        float gt = 0.0f;
        if (sysinfo_resolve_gpu_temp(snap, tel, i, &gt)) {
            char tbuf[24];
            sysinfo_format_temp_c(gt, true, tbuf, sizeof tbuf);
            sb_appendf(&sb, " [%s]", tbuf);
        }
        if (g->driver_version[0]) sb_appendf(&sb, " [Driver %s]", g->driver_version);
        sb_appendf(&sb, "\n");
    }

    if (snap->board.board_manufacturer[0] || snap->board.board_product[0]) {
        sb_appendf(&sb, "Motherboard: %s %s",
                   snap->board.board_manufacturer, snap->board.board_product);
        if (snap->board.bios_version[0]) sb_appendf(&sb, " (BIOS %s)", snap->board.bios_version);
        sb_appendf(&sb, "\n");
    } else if (snap->board.system_manufacturer[0] || snap->board.system_product[0]) {
        sb_appendf(&sb, "System: %s %s\n", snap->board.system_manufacturer, snap->board.system_product);
    }

    if (snap->volume_count > 0) {
        sb_appendf(&sb, "Storage: ");
        for (size_t i = 0; i < snap->volume_count; ++i) {
            const sysinfo_volume *v = &snap->volumes[i];
            char tot[32], avail[32];
            sysinfo_format_bytes(v->total_bytes, tot, sizeof tot);
            sysinfo_format_bytes(v->free_bytes, avail, sizeof avail);
            if (i > 0) sb_appendf(&sb, " | ");
            sb_appendf(&sb, "%s %s (%s free)", v->root_path, tot, avail);
        }
        sb_appendf(&sb, "\n");
    }

    sb_appendf(&sb, "Boot: %s · Secure Boot: %s · TPM: %s · Uptime: %s\n",
               or_dash(snap->os.firmware_type),
               sysinfo_secure_boot_text(snap->os.secure_boot_state),
               or_dash(snap->os.tpm_version),
               uptime_str);

    if (sb.oom) {
        free(sb.data);
        return NULL;
    }
    return sb.data;
}

char *sysinfo_format_full_report_text(const sysinfo_snapshot *snap, const sysinfo_telemetry *tel) {
    if (!snap) return NULL;
    str_builder sb = { 0 };
    char buf1[64], buf2[64];

    sb_appendf(&sb, "=== WinKit System Information Report ===\n");
    if (snap->collected_at[0]) sb_appendf(&sb, "Collected: %s\n", snap->collected_at);
    sb_appendf(&sb, "\n[Operating System]\n");
    sb_appendf(&sb, "  Product:        %s %s\n", or_dash(snap->os.product_name), snap->os.display_version);
    sb_appendf(&sb, "  Build:          %s\n", or_dash(snap->os.build_number));
    sb_appendf(&sb, "  Architecture:   %s\n", or_dash(snap->os.arch));
    sb_appendf(&sb, "  Computer Name:  %s\n", or_dash(snap->os.computer_name));
    sb_appendf(&sb, "  User:           %s (%s)\n", or_dash(snap->os.user_name),
               snap->os.is_admin ? "Administrator" : "Standard User");
    if (snap->os.domain_or_workgroup[0]) {
        sb_appendf(&sb, "  %s:       %s\n",
                   snap->os.is_domain_joined ? "Domain" : "Workgroup",
                   snap->os.domain_or_workgroup);
    }
    sb_appendf(&sb, "  Install Date:   %s\n", or_dash(snap->os.install_date));
    sb_appendf(&sb, "  Locale:         %s\n", or_dash(snap->os.locale));
    sb_appendf(&sb, "  Timezone:       %s\n", or_dash(snap->os.timezone));
    sb_appendf(&sb, "  Firmware:       %s\n", or_dash(snap->os.firmware_type));
    sb_appendf(&sb, "  Secure Boot:    %s\n", sysinfo_secure_boot_text(snap->os.secure_boot_state));
    sb_appendf(&sb, "  TPM:            %s\n", or_dash(snap->os.tpm_version));
    if (snap->os.has_oem_key && snap->os.oem_product_key[0]) {
        char masked_key[36];
        sysinfo_mask_product_key(snap->os.oem_product_key, masked_key, sizeof masked_key);
        sb_appendf(&sb, "  OEM Key (ACPI): %s\n", masked_key);
    }
    uint64_t up = (tel && tel->valid) ? tel->uptime_seconds : snap->os.uptime_seconds;
    sysinfo_format_uptime(up, buf1, sizeof buf1);
    sb_appendf(&sb, "  Uptime:         %s\n", buf1);

    sb_appendf(&sb, "\n[Processor]\n");
    sb_appendf(&sb, "  Name:           %s\n", or_dash(snap->cpu.name));
    sb_appendf(&sb, "  Vendor:         %s\n", or_dash(snap->cpu.vendor_friendly[0] ? snap->cpu.vendor_friendly : snap->cpu.vendor));
    sb_appendf(&sb, "  Cores/Threads:  %u physical / %u logical",
               (unsigned)snap->cpu.physical_cores, (unsigned)snap->cpu.logical_processors);
    if (snap->cpu.p_cores > 0 && snap->cpu.e_cores > 0) {
        sb_appendf(&sb, " (%uP + %uE)", (unsigned)snap->cpu.p_cores, (unsigned)snap->cpu.e_cores);
    }
    sb_appendf(&sb, "\n");
    sysinfo_format_freq_mhz(snap->cpu.max_mhz ? snap->cpu.max_mhz : snap->cpu.base_mhz, buf1, sizeof buf1);
    sb_appendf(&sb, "  Base/Max Clock: %s\n", buf1);
    if (snap->cpu.l1_data_bytes + snap->cpu.l1_inst_bytes > 0) {
        sysinfo_format_bytes(snap->cpu.l1_data_bytes + snap->cpu.l1_inst_bytes, buf1, sizeof buf1);
        sb_appendf(&sb, "  L1 Cache:       %s\n", buf1);
    }
    if (snap->cpu.l2_bytes > 0) {
        sysinfo_format_bytes(snap->cpu.l2_bytes, buf1, sizeof buf1);
        sb_appendf(&sb, "  L2 Cache:       %s\n", buf1);
    }
    if (snap->cpu.l3_bytes > 0) {
        sysinfo_format_bytes(snap->cpu.l3_bytes, buf1, sizeof buf1);
        sb_appendf(&sb, "  L3 Cache:       %s\n", buf1);
    }
    if (snap->cpu.features[0]) {
        sb_appendf(&sb, "  Features:       %s\n", snap->cpu.features);
    }
    {
        float ct = 0.0f;
        if (sysinfo_resolve_cpu_temp(snap, tel, &ct)) {
            char tbuf[24];
            sysinfo_format_temp_c(ct, true, tbuf, sizeof tbuf);
            sb_appendf(&sb, "  Temperature:    %s\n", tbuf);
        }
    }

    sb_appendf(&sb, "\n[Memory]\n");
    sysinfo_format_bytes(snap->memory.installed_bytes ? snap->memory.installed_bytes : snap->memory.total_usable_bytes,
                         buf1, sizeof buf1);
    sysinfo_format_bytes(snap->memory.total_usable_bytes, buf2, sizeof buf2);
    sb_appendf(&sb, "  Installed:      %s (%s usable)\n", buf1, buf2);
    if (snap->memory.total_slots > 0) {
        sb_appendf(&sb, "  Slots Used:     %u / %u\n",
                   (unsigned)snap->memory.used_slots, (unsigned)snap->memory.total_slots);
    }
    for (size_t i = 0; i < snap->memory.slot_count; ++i) {
        const sysinfo_ram_slot *s = &snap->memory.slots[i];
        if (!s->populated) continue;
        sysinfo_format_bytes(s->size_bytes, buf1, sizeof buf1);
        uint32_t spd = s->configured_speed_mts ? s->configured_speed_mts : s->speed_mts;
        sb_appendf(&sb, "  Slot %-10s %s %s %u MT/s (%s %s)\n",
                   or_dash(s->device_locator), buf1, s->memory_type, (unsigned)spd,
                   or_dash(s->manufacturer), s->part_number);
    }

    sb_appendf(&sb, "\n[Motherboard & BIOS]\n");
    sb_appendf(&sb, "  System:         %s %s\n",
               or_dash(snap->board.system_manufacturer), snap->board.system_product);
    sb_appendf(&sb, "  Motherboard:    %s %s\n",
               or_dash(snap->board.board_manufacturer), snap->board.board_product);
    sb_appendf(&sb, "  Chassis:        %s\n", or_dash(snap->board.chassis_type));
    sb_appendf(&sb, "  BIOS:           %s %s (%s)\n",
               or_dash(snap->board.bios_vendor), snap->board.bios_version, or_dash(snap->board.bios_date));

    sb_appendf(&sb, "\n[Graphics & Displays]\n");
    for (size_t i = 0; i < snap->gpu_count; ++i) {
        const sysinfo_gpu *g = &snap->gpus[i];
        sysinfo_format_bytes(g->dedicated_vram_bytes, buf1, sizeof buf1);
        float gt = 0.0f;
        if (sysinfo_resolve_gpu_temp(snap, tel, i, &gt)) {
            sysinfo_format_temp_c(gt, true, buf2, sizeof buf2);
            sb_appendf(&sb, "  GPU %zu:          %s (VRAM: %s, Temp: %s, Driver: %s)\n",
                       i + 1, or_dash(g->name), buf1, buf2, or_dash(g->driver_version));
        } else {
            sb_appendf(&sb, "  GPU %zu:          %s (VRAM: %s, Driver: %s)\n",
                       i + 1, or_dash(g->name), buf1, or_dash(g->driver_version));
        }
    }
    for (size_t i = 0; i < snap->display_count; ++i) {
        const sysinfo_display *d = &snap->displays[i];
        sb_appendf(&sb, "  Display %zu:      %s — %ux%u @ %u Hz (%u%% scale)%s\n",
                   i + 1, or_dash(d->name), (unsigned)d->width, (unsigned)d->height,
                   (unsigned)d->refresh_hz, (unsigned)d->scale_percent,
                   d->is_primary ? " [Primary]" : "");
    }

    sb_appendf(&sb, "\n[Storage]\n");
    for (size_t i = 0; i < snap->disk_count; ++i) {
        const sysinfo_disk *d = &snap->disks[i];
        sysinfo_format_bytes_decimal(d->size_bytes, buf1, sizeof buf1);
        float dt = 0.0f;
        if (sysinfo_resolve_disk_temp(snap, tel, d->disk_index, &dt)) {
            char tbuf[24];
            sysinfo_format_temp_c(dt, true, tbuf, sizeof tbuf);
            sb_appendf(&sb, "  Disk %d:         %s [%s, %s] (%s, %s)\n",
                       d->disk_index, or_dash(d->model), or_dash(d->media_type),
                       or_dash(d->bus_type), buf1, tbuf);
        } else {
            sb_appendf(&sb, "  Disk %d:         %s [%s, %s] (%s)\n",
                       d->disk_index, or_dash(d->model), or_dash(d->media_type),
                       or_dash(d->bus_type), buf1);
        }
    }
    for (size_t i = 0; i < snap->volume_count; ++i) {
        const sysinfo_volume *v = &snap->volumes[i];
        sysinfo_format_bytes(v->used_bytes, buf1, sizeof buf1);
        sysinfo_format_bytes(v->total_bytes, buf2, sizeof buf2);
        sb_appendf(&sb, "  Volume %-4s     %s [%s] %s / %s (%.0f%% used)\n",
                   v->root_path, v->label[0] ? v->label : "Local Disk",
                   or_dash(v->filesystem), buf1, buf2, (double)v->used_percent);
    }

    sb_appendf(&sb, "\n[Network Adapters]\n");
    for (size_t i = 0; i < snap->adapter_count; ++i) {
        const sysinfo_net_adapter *a = &snap->adapters[i];
        if (a->is_virtual && !a->is_up) continue;
        sysinfo_format_link_speed(a->link_speed_bps, buf1, sizeof buf1);
        sb_appendf(&sb, "  %s (%s) — %s, %s\n",
                   or_dash(a->friendly_name), or_dash(a->adapter_type),
                   or_dash(a->status), buf1);
        if (a->description[0]) sb_appendf(&sb, "    Device:  %s\n", a->description);
        if (a->ipv4[0])        sb_appendf(&sb, "    IPv4:    %s\n", a->ipv4);
        if (a->ipv6[0])        sb_appendf(&sb, "    IPv6:    %s\n", a->ipv6);
        if (a->gateway[0])     sb_appendf(&sb, "    Gateway: %s\n", a->gateway);
        if (a->dns_servers[0]) sb_appendf(&sb, "    DNS:     %s\n", a->dns_servers);
        if (a->mac_address[0]) sb_appendf(&sb, "    MAC:     %s\n", a->mac_address);
    }

    sb_appendf(&sb, "\n[Power]\n");
    sb_appendf(&sb, "  Power Plan:     %s\n", or_dash(snap->power.power_plan));
    sb_appendf(&sb, "  Power Source:   %s\n", snap->power.on_ac_power ? "AC Power" : "Battery");
    if (snap->power.has_battery && snap->power.battery_percent >= 0) {
        int bp = (tel && tel->valid && tel->battery_percent >= 0) ? tel->battery_percent : snap->power.battery_percent;
        sb_appendf(&sb, "  Battery:        %d%% (%s)\n", bp, or_dash(snap->power.status_text));
    }
    if (snap->power.has_battery_health) {
        if (snap->power.battery_name[0]) {
            sb_appendf(&sb, "  Battery Name:   %s\n", snap->power.battery_name);
        }
        if (snap->power.battery_chemistry[0]) {
            sb_appendf(&sb, "  Chemistry:      %s\n", snap->power.battery_chemistry);
        }
        sysinfo_format_battery_capacity_mwh(snap->power.design_capacity_mwh, buf1, sizeof buf1);
        sysinfo_format_battery_capacity_mwh(snap->power.full_charge_capacity_mwh, buf2, sizeof buf2);
        sb_appendf(&sb, "  Design Cap:     %s\n", buf1);
        sb_appendf(&sb, "  Full Charge:    %s\n", buf2);
        sb_appendf(&sb, "  Battery Health: %.1f%% (%.1f%% wear)\n",
                   (double)snap->power.health_percent, (double)snap->power.wear_percent);
        if (snap->power.cycle_count > 0) {
            sb_appendf(&sb, "  Cycle Count:    %u\n", (unsigned)snap->power.cycle_count);
        }
    }

    if (sb.oom) {
        free(sb.data);
        return NULL;
    }
    return sb.data;
}

char *sysinfo_format_full_report_markdown(const sysinfo_snapshot *snap, const sysinfo_telemetry *tel) {
    if (!snap) return NULL;
    str_builder sb = { 0 };
    char buf1[64], buf2[64];

    sb_appendf(&sb, "# System Information Report\n\n");
    if (snap->collected_at[0]) sb_appendf(&sb, "_Generated by WinKit on %s_\n\n", snap->collected_at);

    sb_appendf(&sb, "## Operating System\n\n| Property | Value |\n|---|---|\n");
    sb_appendf(&sb, "| Edition | %s %s |\n", or_dash(snap->os.product_name), snap->os.display_version);
    sb_appendf(&sb, "| Build | `%s` |\n", or_dash(snap->os.build_number));
    sb_appendf(&sb, "| Architecture | %s |\n", or_dash(snap->os.arch));
    sb_appendf(&sb, "| Computer / User | `%s` / `%s` |\n", or_dash(snap->os.computer_name), or_dash(snap->os.user_name));
    sb_appendf(&sb, "| Boot & Security | %s · Secure Boot: %s · TPM: %s |\n",
               or_dash(snap->os.firmware_type), sysinfo_secure_boot_text(snap->os.secure_boot_state),
               or_dash(snap->os.tpm_version));
    if (snap->os.has_oem_key && snap->os.oem_product_key[0]) {
        char masked_key[36];
        sysinfo_mask_product_key(snap->os.oem_product_key, masked_key, sizeof masked_key);
        sb_appendf(&sb, "| OEM Key (ACPI) | `%s` |\n", masked_key);
    }
    uint64_t up = (tel && tel->valid) ? tel->uptime_seconds : snap->os.uptime_seconds;
    sysinfo_format_uptime(up, buf1, sizeof buf1);
    sb_appendf(&sb, "| Uptime | %s |\n\n", buf1);

    sb_appendf(&sb, "## Processor & Memory\n\n| Property | Value |\n|---|---|\n");
    sb_appendf(&sb, "| CPU | %s |\n", or_dash(snap->cpu.name));
    sb_appendf(&sb, "| Topology | %u Cores / %u Threads |\n",
               (unsigned)snap->cpu.physical_cores, (unsigned)snap->cpu.logical_processors);
    sysinfo_format_freq_mhz(snap->cpu.max_mhz ? snap->cpu.max_mhz : snap->cpu.base_mhz, buf1, sizeof buf1);
    sb_appendf(&sb, "| Clock | %s |\n", buf1);
    sysinfo_format_bytes(snap->memory.installed_bytes ? snap->memory.installed_bytes : snap->memory.total_usable_bytes,
                         buf1, sizeof buf1);
    sb_appendf(&sb, "| Memory | %s %s", buf1, snap->memory.primary_type);
    if (snap->memory.primary_speed_mts > 0) sb_appendf(&sb, " @ %u MT/s", (unsigned)snap->memory.primary_speed_mts);
    sb_appendf(&sb, " |\n");
    sb_appendf(&sb, "| Motherboard | %s %s (BIOS %s) |\n\n",
               or_dash(snap->board.board_manufacturer), snap->board.board_product,
               or_dash(snap->board.bios_version));

    if (snap->gpu_count > 0) {
        sb_appendf(&sb, "## Graphics\n\n| Adapter | VRAM | Driver |\n|---|---|---|\n");
        for (size_t i = 0; i < snap->gpu_count; ++i) {
            const sysinfo_gpu *g = &snap->gpus[i];
            sysinfo_format_bytes(g->dedicated_vram_bytes, buf1, sizeof buf1);
            sb_appendf(&sb, "| %s | %s | %s |\n", or_dash(g->name), buf1, or_dash(g->driver_version));
        }
        sb_appendf(&sb, "\n");
    }

    if (snap->volume_count > 0) {
        sb_appendf(&sb, "## Storage Volumes\n\n| Drive | Label | FS | Used | Total |\n|---|---|---|---|---|\n");
        for (size_t i = 0; i < snap->volume_count; ++i) {
            const sysinfo_volume *v = &snap->volumes[i];
            sysinfo_format_bytes(v->used_bytes, buf1, sizeof buf1);
            sysinfo_format_bytes(v->total_bytes, buf2, sizeof buf2);
            sb_appendf(&sb, "| `%s` | %s | %s | %s (%.0f%%) | %s |\n",
                       v->root_path, v->label[0] ? v->label : "Local Disk",
                       or_dash(v->filesystem), buf1, (double)v->used_percent, buf2);
        }
        sb_appendf(&sb, "\n");
    }

    if (snap->adapter_count > 0) {
        sb_appendf(&sb, "## Network\n\n| Adapter | Type | Status | IPv4 | MAC |\n|---|---|---|---|---|\n");
        for (size_t i = 0; i < snap->adapter_count; ++i) {
            const sysinfo_net_adapter *a = &snap->adapters[i];
            if (a->is_virtual && !a->is_up) continue;
            sb_appendf(&sb, "| %s | %s | %s | `%s` | `%s` |\n",
                       or_dash(a->friendly_name), or_dash(a->adapter_type), or_dash(a->status),
                       or_dash(a->ipv4), or_dash(a->mac_address));
        }
        sb_appendf(&sb, "\n");
    }

    sb_appendf(&sb, "## Power & Battery\n\n| Property | Value |\n|---|---|\n");
    sb_appendf(&sb, "| Power Plan | %s |\n", or_dash(snap->power.power_plan));
    sb_appendf(&sb, "| Power Source | %s |\n", snap->power.on_ac_power ? "AC Power" : "Battery");
    if (snap->power.has_battery && snap->power.battery_percent >= 0) {
        int bp = (tel && tel->valid && tel->battery_percent >= 0) ? tel->battery_percent : snap->power.battery_percent;
        sb_appendf(&sb, "| Battery | %d%% (%s) |\n", bp, or_dash(snap->power.status_text));
    }
    if (snap->power.has_battery_health) {
        if (snap->power.battery_name[0]) {
            sb_appendf(&sb, "| Battery Name | %s |\n", snap->power.battery_name);
        }
        if (snap->power.battery_chemistry[0]) {
            sb_appendf(&sb, "| Chemistry | %s |\n", snap->power.battery_chemistry);
        }
        sysinfo_format_battery_capacity_mwh(snap->power.design_capacity_mwh, buf1, sizeof buf1);
        sysinfo_format_battery_capacity_mwh(snap->power.full_charge_capacity_mwh, buf2, sizeof buf2);
        sb_appendf(&sb, "| Design Capacity | %s |\n", buf1);
        sb_appendf(&sb, "| Full Charge Capacity | %s |\n", buf2);
        sb_appendf(&sb, "| Battery Health | %.1f%% (%.1f%% wear) |\n",
                   (double)snap->power.health_percent, (double)snap->power.wear_percent);
        if (snap->power.cycle_count > 0) {
            sb_appendf(&sb, "| Cycle Count | %u |\n", (unsigned)snap->power.cycle_count);
        }
    }
    sb_appendf(&sb, "\n");

    if (sb.oom) {
        free(sb.data);
        return NULL;
    }
    return sb.data;
}

char *sysinfo_format_specs_markdown(const sysinfo_snapshot *snap, const sysinfo_telemetry *tel) {
    if (!snap) return NULL;
    str_builder sb = { 0 };
    char buf1[96], buf2[96], line[320];

    sb_appendf(&sb, "| Component | Specification |\n|---|---|\n");

    /* OS */
    snprintf(line, sizeof line, "%s%s%s%s%s%s%s%s",
             or_dash(snap->os.product_name),
             snap->os.display_version[0] ? " " : "",
             snap->os.display_version,
             snap->os.build_number[0] ? " (Build " : "",
             snap->os.build_number,
             snap->os.build_number[0] ? ")" : "",
             snap->os.arch[0] ? " · " : "",
             snap->os.arch);
    sb_appendf(&sb, "| **OS** | ");
    sb_append_md_cell(&sb, line);
    sb_appendf(&sb, " |\n");

    /* CPU */
    sysinfo_format_freq_mhz(snap->cpu.max_mhz ? snap->cpu.max_mhz : snap->cpu.base_mhz, buf1, sizeof buf1);
    {
        float ct = 0.0f;
        if (sysinfo_resolve_cpu_temp(snap, tel, &ct)) {
            sysinfo_format_temp_c(ct, true, buf2, sizeof buf2);
            snprintf(line, sizeof line, "%s (%uC / %uT @ %s, %s)",
                     or_dash(snap->cpu.name),
                     (unsigned)snap->cpu.physical_cores,
                     (unsigned)snap->cpu.logical_processors,
                     buf1, buf2);
        } else {
            snprintf(line, sizeof line, "%s (%uC / %uT @ %s)",
                     or_dash(snap->cpu.name),
                     (unsigned)snap->cpu.physical_cores,
                     (unsigned)snap->cpu.logical_processors,
                     buf1);
        }
    }
    sb_appendf(&sb, "| **CPU** | ");
    sb_append_md_cell(&sb, line);
    sb_appendf(&sb, " |\n");

    /* RAM */
    uint64_t ram_total = snap->memory.installed_bytes ? snap->memory.installed_bytes : snap->memory.total_usable_bytes;
    sysinfo_format_bytes(ram_total, buf1, sizeof buf1);
    if (snap->memory.primary_type[0] && snap->memory.primary_speed_mts > 0) {
        snprintf(line, sizeof line, "%s %s @ %u MT/s",
                 buf1, snap->memory.primary_type, (unsigned)snap->memory.primary_speed_mts);
    } else if (snap->memory.primary_type[0]) {
        snprintf(line, sizeof line, "%s %s", buf1, snap->memory.primary_type);
    } else {
        snprintf(line, sizeof line, "%s", buf1);
    }
    if (snap->memory.total_slots > 0) {
        size_t cur = strlen(line);
        snprintf(line + cur, sizeof line - cur, " (%u/%u slots)",
                 (unsigned)snap->memory.used_slots, (unsigned)snap->memory.total_slots);
    }
    sb_appendf(&sb, "| **RAM** | ");
    sb_append_md_cell(&sb, line);
    sb_appendf(&sb, " |\n");

    /* Motherboard */
    if (snap->board.board_manufacturer[0] && snap->board.board_product[0]) {
        snprintf(line, sizeof line, "%s %s", snap->board.board_manufacturer, snap->board.board_product);
    } else if (snap->board.board_product[0]) {
        snprintf(line, sizeof line, "%s", snap->board.board_product);
    } else if (snap->board.system_manufacturer[0] && snap->board.system_product[0]) {
        snprintf(line, sizeof line, "%s %s", snap->board.system_manufacturer, snap->board.system_product);
    } else if (snap->board.system_product[0]) {
        snprintf(line, sizeof line, "%s", snap->board.system_product);
    } else {
        snprintf(line, sizeof line, "—");
    }
    if (snap->board.bios_version[0]) {
        size_t cur = strlen(line);
        snprintf(line + cur, sizeof line - cur, " (BIOS %s)", snap->board.bios_version);
    }
    sb_appendf(&sb, "| **Motherboard** | ");
    sb_append_md_cell(&sb, line);
    sb_appendf(&sb, " |\n");

    /* GPU(s) */
    if (snap->gpu_count > 0) {
        sb_appendf(&sb, "| **GPU** | ");
        bool first_gpu = true;
        for (size_t i = 0; i < snap->gpu_count; ++i) {
            const sysinfo_gpu *g = &snap->gpus[i];
            if (g->is_software && snap->gpu_count > 1) continue;
            if (!first_gpu) sb_appendf(&sb, "; ");
            first_gpu = false;
            sysinfo_format_bytes(g->dedicated_vram_bytes, buf1, sizeof buf1);
            if (g->dedicated_vram_bytes > 0) {
                snprintf(line, sizeof line, "%s (%s VRAM)", or_dash(g->name), buf1);
            } else {
                snprintf(line, sizeof line, "%s", or_dash(g->name));
            }
            sb_append_md_cell(&sb, line);
        }
        sb_appendf(&sb, " |\n");
    }

    /* Displays */
    if (snap->display_count > 0) {
        sb_appendf(&sb, "| **Displays** | ");
        for (size_t i = 0; i < snap->display_count; ++i) {
            const sysinfo_display *d = &snap->displays[i];
            if (i > 0) sb_appendf(&sb, "; ");
            snprintf(line, sizeof line, "%s (%ux%u @ %u Hz)",
                     or_dash(d->name), (unsigned)d->width, (unsigned)d->height, (unsigned)d->refresh_hz);
            sb_append_md_cell(&sb, line);
        }
        sb_appendf(&sb, " |\n");
    }

    /* Storage */
    if (snap->disk_count > 0) {
        sb_appendf(&sb, "| **Storage** | ");
        for (size_t i = 0; i < snap->disk_count; ++i) {
            const sysinfo_disk *d = &snap->disks[i];
            if (i > 0) sb_appendf(&sb, "; ");
            sysinfo_format_bytes_decimal(d->size_bytes, buf1, sizeof buf1);
            snprintf(line, sizeof line, "%s (%s, %s)",
                     or_dash(d->model), buf1, or_dash(d->media_type));
            sb_append_md_cell(&sb, line);
        }
        sb_appendf(&sb, " |\n");
    } else if (snap->volume_count > 0) {
        sb_appendf(&sb, "| **Storage** | ");
        for (size_t i = 0; i < snap->volume_count; ++i) {
            const sysinfo_volume *v = &snap->volumes[i];
            if (i > 0) sb_appendf(&sb, "; ");
            sysinfo_format_bytes(v->total_bytes, buf1, sizeof buf1);
            sysinfo_format_bytes(v->free_bytes, buf2, sizeof buf2);
            snprintf(line, sizeof line, "%s %s (%s free)", v->root_path, buf1, buf2);
            sb_append_md_cell(&sb, line);
        }
        sb_appendf(&sb, " |\n");
    }

    /* Battery / Power */
    if (snap->power.has_battery || snap->power.has_battery_health) {
        int bp = (tel && tel->valid && tel->battery_percent >= 0) ? tel->battery_percent : snap->power.battery_percent;
        line[0] = '\0';
        if (bp >= 0) {
            snprintf(line, sizeof line, "%d%% (%s)", bp, or_dash(snap->power.status_text));
        } else {
            snprintf(line, sizeof line, "%s", or_dash(snap->power.status_text));
        }
        if (snap->power.has_battery_health) {
            size_t cur = strlen(line);
            snprintf(line + cur, sizeof line - cur, " · %.1f%% Health (%.1f / %.1f Wh)",
                     (double)snap->power.health_percent,
                     (double)snap->power.full_charge_capacity_mwh / 1000.0,
                     (double)snap->power.design_capacity_mwh / 1000.0);
            if (snap->power.cycle_count > 0) {
                cur = strlen(line);
                snprintf(line + cur, sizeof line - cur, ", %u cycles", (unsigned)snap->power.cycle_count);
            }
        }
        sb_appendf(&sb, "| **Battery** | ");
        sb_append_md_cell(&sb, line);
        sb_appendf(&sb, " |\n");
    } else if (snap->power.power_plan[0]) {
        snprintf(line, sizeof line, "%s (AC Power)", snap->power.power_plan);
        sb_appendf(&sb, "| **Power** | ");
        sb_append_md_cell(&sb, line);
        sb_appendf(&sb, " |\n");
    }

    if (sb.oom) {
        free(sb.data);
        return NULL;
    }
    return sb.data;
}

char *sysinfo_format_full_report_json(const sysinfo_snapshot *snap, const sysinfo_telemetry *tel) {
    if (!snap) return NULL;
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    if (!doc) return NULL;
    yyjson_mut_val *root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);

    yyjson_mut_obj_add_str(doc, root, "collected_at", snap->collected_at);

    /* OS */
    yyjson_mut_val *os = yyjson_mut_obj_add_obj(doc, root, "os");
    yyjson_mut_obj_add_str(doc, os, "product_name", snap->os.product_name);
    yyjson_mut_obj_add_str(doc, os, "display_version", snap->os.display_version);
    yyjson_mut_obj_add_str(doc, os, "build_number", snap->os.build_number);
    yyjson_mut_obj_add_str(doc, os, "architecture", snap->os.arch);
    yyjson_mut_obj_add_str(doc, os, "computer_name", snap->os.computer_name);
    yyjson_mut_obj_add_str(doc, os, "user_name", snap->os.user_name);
    yyjson_mut_obj_add_str(doc, os, "domain_or_workgroup", snap->os.domain_or_workgroup);
    yyjson_mut_obj_add_bool(doc, os, "is_admin", snap->os.is_admin);
    yyjson_mut_obj_add_str(doc, os, "firmware_type", snap->os.firmware_type);
    yyjson_mut_obj_add_str(doc, os, "secure_boot", sysinfo_secure_boot_text(snap->os.secure_boot_state));
    yyjson_mut_obj_add_str(doc, os, "tpm_version", snap->os.tpm_version);
    yyjson_mut_obj_add_str(doc, os, "locale", snap->os.locale);
    yyjson_mut_obj_add_str(doc, os, "timezone", snap->os.timezone);
    if (snap->os.has_oem_key && snap->os.oem_product_key[0]) {
        char masked_key[36];
        sysinfo_mask_product_key(snap->os.oem_product_key, masked_key, sizeof masked_key);
        yyjson_mut_obj_add_strcpy(doc, os, "oem_product_key_masked", masked_key);
    }
    yyjson_mut_obj_add_uint(doc, os, "uptime_seconds",
                            (tel && tel->valid) ? tel->uptime_seconds : snap->os.uptime_seconds);

    /* CPU */
    yyjson_mut_val *cpu = yyjson_mut_obj_add_obj(doc, root, "cpu");
    yyjson_mut_obj_add_str(doc, cpu, "name", snap->cpu.name);
    yyjson_mut_obj_add_str(doc, cpu, "vendor", snap->cpu.vendor_friendly[0] ? snap->cpu.vendor_friendly : snap->cpu.vendor);
    yyjson_mut_obj_add_str(doc, cpu, "architecture", snap->cpu.architecture);
    yyjson_mut_obj_add_uint(doc, cpu, "physical_cores", snap->cpu.physical_cores);
    yyjson_mut_obj_add_uint(doc, cpu, "logical_processors", snap->cpu.logical_processors);
    yyjson_mut_obj_add_uint(doc, cpu, "base_mhz", snap->cpu.base_mhz);
    yyjson_mut_obj_add_uint(doc, cpu, "max_mhz", snap->cpu.max_mhz);
    yyjson_mut_obj_add_uint(doc, cpu, "l1_bytes", snap->cpu.l1_data_bytes + snap->cpu.l1_inst_bytes);
    yyjson_mut_obj_add_uint(doc, cpu, "l2_bytes", snap->cpu.l2_bytes);
    yyjson_mut_obj_add_uint(doc, cpu, "l3_bytes", snap->cpu.l3_bytes);
    yyjson_mut_obj_add_str(doc, cpu, "features", snap->cpu.features);
    float ct = 0.0f;
    if (sysinfo_resolve_cpu_temp(snap, tel, &ct)) {
        yyjson_mut_obj_add_real(doc, cpu, "temperature_c", (double)ct);
    }

    /* Memory */
    yyjson_mut_val *mem = yyjson_mut_obj_add_obj(doc, root, "memory");
    yyjson_mut_obj_add_uint(doc, mem, "installed_bytes", snap->memory.installed_bytes);
    yyjson_mut_obj_add_uint(doc, mem, "total_usable_bytes", snap->memory.total_usable_bytes);
    yyjson_mut_obj_add_uint(doc, mem, "used_bytes",
                            (tel && tel->valid) ? tel->mem_used_bytes : snap->memory.used_bytes);
    yyjson_mut_obj_add_uint(doc, mem, "used_slots", snap->memory.used_slots);
    yyjson_mut_obj_add_uint(doc, mem, "total_slots", snap->memory.total_slots);
    yyjson_mut_obj_add_str(doc, mem, "type", snap->memory.primary_type);
    yyjson_mut_obj_add_uint(doc, mem, "speed_mts", snap->memory.primary_speed_mts);
    yyjson_mut_val *slots = yyjson_mut_obj_add_arr(doc, mem, "slots");
    for (size_t i = 0; i < snap->memory.slot_count; ++i) {
        const sysinfo_ram_slot *s = &snap->memory.slots[i];
        yyjson_mut_val *so = yyjson_mut_arr_add_obj(doc, slots);
        yyjson_mut_obj_add_str(doc, so, "locator", s->device_locator);
        yyjson_mut_obj_add_bool(doc, so, "populated", s->populated);
        yyjson_mut_obj_add_uint(doc, so, "size_bytes", s->size_bytes);
        yyjson_mut_obj_add_str(doc, so, "type", s->memory_type);
        yyjson_mut_obj_add_str(doc, so, "form_factor", s->form_factor);
        yyjson_mut_obj_add_uint(doc, so, "speed_mts", s->configured_speed_mts ? s->configured_speed_mts : s->speed_mts);
        yyjson_mut_obj_add_str(doc, so, "manufacturer", s->manufacturer);
        yyjson_mut_obj_add_str(doc, so, "part_number", s->part_number);
    }

    /* Board & BIOS */
    yyjson_mut_val *board = yyjson_mut_obj_add_obj(doc, root, "board");
    yyjson_mut_obj_add_str(doc, board, "system_manufacturer", snap->board.system_manufacturer);
    yyjson_mut_obj_add_str(doc, board, "system_product", snap->board.system_product);
    yyjson_mut_obj_add_str(doc, board, "chassis_type", snap->board.chassis_type);
    yyjson_mut_obj_add_str(doc, board, "board_manufacturer", snap->board.board_manufacturer);
    yyjson_mut_obj_add_str(doc, board, "board_product", snap->board.board_product);
    yyjson_mut_obj_add_str(doc, board, "bios_vendor", snap->board.bios_vendor);
    yyjson_mut_obj_add_str(doc, board, "bios_version", snap->board.bios_version);
    yyjson_mut_obj_add_str(doc, board, "bios_date", snap->board.bios_date);

    /* GPUs */
    yyjson_mut_val *gpus = yyjson_mut_obj_add_arr(doc, root, "gpus");
    for (size_t i = 0; i < snap->gpu_count; ++i) {
        const sysinfo_gpu *g = &snap->gpus[i];
        yyjson_mut_val *go = yyjson_mut_arr_add_obj(doc, gpus);
        yyjson_mut_obj_add_str(doc, go, "name", g->name);
        yyjson_mut_obj_add_str(doc, go, "vendor", g->vendor);
        yyjson_mut_obj_add_uint(doc, go, "dedicated_vram_bytes", g->dedicated_vram_bytes);
        yyjson_mut_obj_add_str(doc, go, "driver_version", g->driver_version);
        yyjson_mut_obj_add_str(doc, go, "driver_date", g->driver_date);
        float gt = 0.0f;
        if (sysinfo_resolve_gpu_temp(snap, tel, i, &gt)) {
            yyjson_mut_obj_add_real(doc, go, "temperature_c", (double)gt);
        }
    }

    /* Displays */
    yyjson_mut_val *displays = yyjson_mut_obj_add_arr(doc, root, "displays");
    for (size_t i = 0; i < snap->display_count; ++i) {
        const sysinfo_display *d = &snap->displays[i];
        yyjson_mut_val *do_ = yyjson_mut_arr_add_obj(doc, displays);
        yyjson_mut_obj_add_str(doc, do_, "name", d->name);
        yyjson_mut_obj_add_uint(doc, do_, "width", d->width);
        yyjson_mut_obj_add_uint(doc, do_, "height", d->height);
        yyjson_mut_obj_add_uint(doc, do_, "refresh_hz", d->refresh_hz);
        yyjson_mut_obj_add_uint(doc, do_, "scale_percent", d->scale_percent);
        yyjson_mut_obj_add_bool(doc, do_, "is_primary", d->is_primary);
    }

    /* Disks & Volumes */
    yyjson_mut_val *disks = yyjson_mut_obj_add_arr(doc, root, "disks");
    for (size_t i = 0; i < snap->disk_count; ++i) {
        const sysinfo_disk *d = &snap->disks[i];
        yyjson_mut_val *dk = yyjson_mut_arr_add_obj(doc, disks);
        yyjson_mut_obj_add_int(doc, dk, "disk_index", d->disk_index);
        yyjson_mut_obj_add_str(doc, dk, "model", d->model);
        yyjson_mut_obj_add_str(doc, dk, "media_type", d->media_type);
        yyjson_mut_obj_add_str(doc, dk, "bus_type", d->bus_type);
        yyjson_mut_obj_add_uint(doc, dk, "size_bytes", d->size_bytes);
        yyjson_mut_obj_add_str(doc, dk, "firmware", d->firmware);
        float dt = 0.0f;
        if (sysinfo_resolve_disk_temp(snap, tel, d->disk_index, &dt)) {
            yyjson_mut_obj_add_real(doc, dk, "temperature_c", (double)((int)(dt * 10.0f + 0.5f)) / 10.0);
        } else {
            yyjson_mut_obj_add_null(doc, dk, "temperature_c");
        }
    }

    yyjson_mut_val *vols = yyjson_mut_obj_add_arr(doc, root, "volumes");
    for (size_t i = 0; i < snap->volume_count; ++i) {
        const sysinfo_volume *v = &snap->volumes[i];
        yyjson_mut_val *vo = yyjson_mut_arr_add_obj(doc, vols);
        yyjson_mut_obj_add_str(doc, vo, "root_path", v->root_path);
        yyjson_mut_obj_add_str(doc, vo, "label", v->label);
        yyjson_mut_obj_add_str(doc, vo, "filesystem", v->filesystem);
        yyjson_mut_obj_add_uint(doc, vo, "total_bytes", v->total_bytes);
        yyjson_mut_obj_add_uint(doc, vo, "free_bytes", v->free_bytes);
        yyjson_mut_obj_add_uint(doc, vo, "used_bytes", v->used_bytes);
    }

    /* Network */
    yyjson_mut_val *nets = yyjson_mut_obj_add_arr(doc, root, "network_adapters");
    for (size_t i = 0; i < snap->adapter_count; ++i) {
        const sysinfo_net_adapter *a = &snap->adapters[i];
        yyjson_mut_val *no = yyjson_mut_arr_add_obj(doc, nets);
        yyjson_mut_obj_add_str(doc, no, "friendly_name", a->friendly_name);
        yyjson_mut_obj_add_str(doc, no, "description", a->description);
        yyjson_mut_obj_add_str(doc, no, "adapter_type", a->adapter_type);
        yyjson_mut_obj_add_str(doc, no, "status", a->status);
        yyjson_mut_obj_add_bool(doc, no, "is_up", a->is_up);
        yyjson_mut_obj_add_uint(doc, no, "link_speed_bps", a->link_speed_bps);
        yyjson_mut_obj_add_str(doc, no, "ipv4", a->ipv4);
        yyjson_mut_obj_add_str(doc, no, "ipv6", a->ipv6);
        yyjson_mut_obj_add_str(doc, no, "gateway", a->gateway);
        yyjson_mut_obj_add_str(doc, no, "dns_servers", a->dns_servers);
        yyjson_mut_obj_add_str(doc, no, "mac_address", a->mac_address);
    }

    /* Power & Battery */
    yyjson_mut_val *pwr = yyjson_mut_obj_add_obj(doc, root, "power");
    yyjson_mut_obj_add_str(doc, pwr, "power_plan", snap->power.power_plan);
    yyjson_mut_obj_add_bool(doc, pwr, "has_battery", snap->power.has_battery);
    yyjson_mut_obj_add_bool(doc, pwr, "on_ac_power", snap->power.on_ac_power);
    yyjson_mut_obj_add_bool(doc, pwr, "is_charging", snap->power.is_charging);
    int bp = (tel && tel->valid && tel->battery_percent >= 0) ? tel->battery_percent : snap->power.battery_percent;
    if (bp >= 0) {
        yyjson_mut_obj_add_int(doc, pwr, "battery_percent", bp);
    }
    yyjson_mut_obj_add_str(doc, pwr, "status_text", snap->power.status_text);
    yyjson_mut_obj_add_bool(doc, pwr, "has_battery_health", snap->power.has_battery_health);
    if (snap->power.has_battery_health) {
        yyjson_mut_obj_add_str(doc, pwr, "battery_name", snap->power.battery_name);
        yyjson_mut_obj_add_str(doc, pwr, "battery_chemistry", snap->power.battery_chemistry);
        yyjson_mut_obj_add_uint(doc, pwr, "design_capacity_mwh", snap->power.design_capacity_mwh);
        yyjson_mut_obj_add_uint(doc, pwr, "full_charge_capacity_mwh", snap->power.full_charge_capacity_mwh);
        yyjson_mut_obj_add_real(doc, pwr, "health_percent", (double)((int)(snap->power.health_percent * 10.0f + 0.5f)) / 10.0);
        yyjson_mut_obj_add_real(doc, pwr, "wear_percent", (double)((int)(snap->power.wear_percent * 10.0f + 0.5f)) / 10.0);
        yyjson_mut_obj_add_uint(doc, pwr, "cycle_count", snap->power.cycle_count);
    }

    char *json = yyjson_mut_write(doc, YYJSON_WRITE_PRETTY, NULL);
    yyjson_mut_doc_free(doc);
    return json;
}

static void html_kv_row(str_builder *sb, const char *label, const char *value, bool mono) {
    sb_appendf(sb, "<tr><th>");
    sb_append_html(sb, label);
    sb_appendf(sb, "</th><td%s>", mono ? " class=\"mono\"" : "");
    sb_append_html_or_dash(sb, value);
    sb_appendf(sb, "</td></tr>\n");
}

char *sysinfo_format_full_report_html(const sysinfo_snapshot *snap, const sysinfo_telemetry *tel) {
    if (!snap) return NULL;
    str_builder sb = { 0 };
    char buf1[128], buf2[128];

    sb_appendf(&sb,
        "<!DOCTYPE html>\n"
        "<html lang=\"en\">\n"
        "<head>\n"
        "<meta charset=\"utf-8\">\n"
        "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">\n"
        "<title>WinKit System Report");
    if (snap->os.computer_name[0]) {
        sb_appendf(&sb, " — ");
        sb_append_html(&sb, snap->os.computer_name);
    }
    sb_appendf(&sb,
        "</title>\n"
        "<style>\n"
        ":root{--bg:#f8fafc;--card:#ffffff;--muted:#64748b;--fg:#0f172a;--border:#e2e8f0;--accent:#2563eb;--ok:#16a34a;--warn:#d97706;--bad:#dc2626;--bar-bg:#e2e8f0;}\n"
        "@media (prefers-color-scheme:dark){:root{--bg:#0b1120;--card:#111827;--muted:#94a3b8;--fg:#f1f5f9;--border:#1f2937;--accent:#60a5fa;--ok:#4ade80;--warn:#fbbf24;--bad:#f87171;--bar-bg:#1e293b;}}\n"
        "*{box-sizing:border-box;}\n"
        "body{margin:0;padding:24px;background:var(--bg);color:var(--fg);font:14px/1.55 -apple-system,BlinkMacSystemFont,'Segoe UI',Roboto,sans-serif;}\n"
        ".wrap{max-width:1040px;margin:0 auto;}\n"
        "header{display:flex;flex-wrap:wrap;justify-content:space-between;align-items:baseline;gap:8px;margin-bottom:20px;padding-bottom:12px;border-bottom:1px solid var(--border);}\n"
        "h1{margin:0;font-size:22px;font-weight:650;}\n"
        ".meta{color:var(--muted);font-size:12.5px;}\n"
        ".grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(320px,1fr));gap:16px;margin-bottom:16px;}\n"
        ".card{background:var(--card);border:1px solid var(--border);border-radius:10px;padding:16px;margin-bottom:16px;}\n"
        ".grid .card{margin-bottom:0;}\n"
        "h2{margin:0 0 10px 0;font-size:14px;font-weight:650;text-transform:uppercase;letter-spacing:.04em;color:var(--accent);}\n"
        "table{width:100%%;border-collapse:collapse;}\n"
        "th,td{padding:6px 8px;border-bottom:1px solid var(--border);text-align:left;vertical-align:top;}\n"
        "tr:last-child th,tr:last-child td{border-bottom:0;}\n"
        "th{color:var(--muted);font-weight:500;width:36%%;white-space:nowrap;}\n"
        ".tbl th{width:auto;font-size:12px;text-transform:uppercase;letter-spacing:.03em;}\n"
        ".mono{font-family:ui-monospace,SFMono-Regular,Consolas,monospace;font-size:12.5px;}\n"
        ".bar{height:7px;background:var(--bar-bg);border-radius:999px;overflow:hidden;margin-top:4px;}\n"
        ".bar>span{display:block;height:100%%;background:var(--accent);border-radius:999px;}\n"
        ".bar.ok>span{background:var(--ok);}.bar.warn>span{background:var(--warn);}.bar.bad>span{background:var(--bad);}\n"
        "@media print{body{padding:0;background:#fff;color:#000;}.card{break-inside:avoid;border-color:#ccc;}}\n"
        "</style>\n"
        "</head>\n"
        "<body>\n<div class=\"wrap\">\n"
        "<header><h1>WinKit System Information Report</h1><div class=\"meta\">");
    if (snap->os.computer_name[0]) {
        sb_append_html(&sb, snap->os.computer_name);
        if (snap->collected_at[0]) sb_appendf(&sb, " &middot; ");
    }
    if (snap->collected_at[0]) {
        sb_appendf(&sb, "Collected ");
        sb_append_html(&sb, snap->collected_at);
    }
    sb_appendf(&sb, "</div></header>\n<div class=\"grid\">\n");

    /* Operating System */
    sb_appendf(&sb, "<section class=\"card\"><h2>Operating System</h2><table>\n");
    snprintf(buf1, sizeof buf1, "%s%s%s",
             or_dash(snap->os.product_name),
             snap->os.display_version[0] ? " " : "",
             snap->os.display_version);
    html_kv_row(&sb, "Edition", buf1, false);
    html_kv_row(&sb, "Build", snap->os.build_number, true);
    html_kv_row(&sb, "Architecture", snap->os.arch, false);
    html_kv_row(&sb, "Computer Name", snap->os.computer_name, true);
    snprintf(buf1, sizeof buf1, "%s (%s)", or_dash(snap->os.user_name),
             snap->os.is_admin ? "Administrator" : "Standard User");
    html_kv_row(&sb, "User", buf1, false);
    if (snap->os.domain_or_workgroup[0]) {
        html_kv_row(&sb, snap->os.is_domain_joined ? "Domain" : "Workgroup",
                    snap->os.domain_or_workgroup, false);
    }
    html_kv_row(&sb, "Install Date", snap->os.install_date, true);
    html_kv_row(&sb, "Firmware", snap->os.firmware_type, false);
    html_kv_row(&sb, "Secure Boot", sysinfo_secure_boot_text(snap->os.secure_boot_state), false);
    html_kv_row(&sb, "TPM", snap->os.tpm_version, false);
    if (snap->os.has_oem_key && snap->os.oem_product_key[0]) {
        char masked_key[36];
        sysinfo_mask_product_key(snap->os.oem_product_key, masked_key, sizeof masked_key);
        html_kv_row(&sb, "OEM Key (ACPI)", masked_key, true);
    }
    uint64_t up = (tel && tel->valid) ? tel->uptime_seconds : snap->os.uptime_seconds;
    sysinfo_format_uptime(up, buf1, sizeof buf1);
    html_kv_row(&sb, "Uptime", buf1, true);
    sb_appendf(&sb, "</table></section>\n");

    /* Processor */
    sb_appendf(&sb, "<section class=\"card\"><h2>Processor</h2><table>\n");
    html_kv_row(&sb, "Model", snap->cpu.name, false);
    html_kv_row(&sb, "Vendor", snap->cpu.vendor_friendly[0] ? snap->cpu.vendor_friendly : snap->cpu.vendor, false);
    if (snap->cpu.p_cores > 0 && snap->cpu.e_cores > 0) {
        snprintf(buf1, sizeof buf1, "%u physical (%uP + %uE) / %u logical",
                 (unsigned)snap->cpu.physical_cores, (unsigned)snap->cpu.p_cores,
                 (unsigned)snap->cpu.e_cores, (unsigned)snap->cpu.logical_processors);
    } else {
        snprintf(buf1, sizeof buf1, "%u physical / %u logical",
                 (unsigned)snap->cpu.physical_cores, (unsigned)snap->cpu.logical_processors);
    }
    html_kv_row(&sb, "Cores / Threads", buf1, false);
    sysinfo_format_freq_mhz(snap->cpu.max_mhz ? snap->cpu.max_mhz : snap->cpu.base_mhz, buf1, sizeof buf1);
    html_kv_row(&sb, "Base / Max Clock", buf1, true);
    if (snap->cpu.l2_bytes > 0) {
        sysinfo_format_bytes(snap->cpu.l2_bytes, buf1, sizeof buf1);
        html_kv_row(&sb, "L2 Cache", buf1, true);
    }
    if (snap->cpu.l3_bytes > 0) {
        sysinfo_format_bytes(snap->cpu.l3_bytes, buf1, sizeof buf1);
        html_kv_row(&sb, "L3 Cache", buf1, true);
    }
    {
        float ct = 0.0f;
        if (sysinfo_resolve_cpu_temp(snap, tel, &ct)) {
            sysinfo_format_temp_c(ct, true, buf1, sizeof buf1);
            html_kv_row(&sb, "Temperature", buf1, true);
        }
    }
    if (snap->cpu.features[0]) {
        html_kv_row(&sb, "Features", snap->cpu.features, true);
    }
    sb_appendf(&sb, "</table></section>\n");

    /* Motherboard & BIOS */
    sb_appendf(&sb, "<section class=\"card\"><h2>Motherboard &amp; BIOS</h2><table>\n");
    snprintf(buf1, sizeof buf1, "%s%s%s",
             snap->board.system_manufacturer,
             (snap->board.system_manufacturer[0] && snap->board.system_product[0]) ? " " : "",
             snap->board.system_product);
    html_kv_row(&sb, "System", buf1, false);
    snprintf(buf1, sizeof buf1, "%s%s%s",
             snap->board.board_manufacturer,
             (snap->board.board_manufacturer[0] && snap->board.board_product[0]) ? " " : "",
             snap->board.board_product);
    html_kv_row(&sb, "Motherboard", buf1, false);
    html_kv_row(&sb, "Chassis", snap->board.chassis_type, false);
    snprintf(buf1, sizeof buf1, "%s%s%s%s%s%s",
             or_dash(snap->board.bios_vendor),
             snap->board.bios_version[0] ? " " : "",
             snap->board.bios_version,
             snap->board.bios_date[0] ? " (" : "",
             snap->board.bios_date,
             snap->board.bios_date[0] ? ")" : "");
    html_kv_row(&sb, "BIOS", buf1, true);
    if (snap->board.smbios_version[0]) {
        html_kv_row(&sb, "SMBIOS", snap->board.smbios_version, true);
    }
    sb_appendf(&sb, "</table></section>\n");

    /* Power & Battery */
    sb_appendf(&sb, "<section class=\"card\"><h2>Power &amp; Battery</h2><table>\n");
    html_kv_row(&sb, "Power Plan", snap->power.power_plan, false);
    html_kv_row(&sb, "Power Source", snap->power.on_ac_power ? "AC Power" : "Battery", false);
    {
        int bp = (tel && tel->valid && tel->battery_percent >= 0)
            ? tel->battery_percent : snap->power.battery_percent;
        if (snap->power.has_battery && bp >= 0) {
            snprintf(buf1, sizeof buf1, "%d%% (%s)", bp, or_dash(snap->power.status_text));
            html_kv_row(&sb, "Charge", buf1, false);
        }
    }
    if (snap->power.has_battery_health) {
        if (snap->power.battery_name[0]) {
            html_kv_row(&sb, "Battery", snap->power.battery_name, false);
        }
        if (snap->power.battery_chemistry[0]) {
            html_kv_row(&sb, "Chemistry", snap->power.battery_chemistry, false);
        }
        sysinfo_format_battery_capacity_mwh(snap->power.design_capacity_mwh, buf1, sizeof buf1);
        html_kv_row(&sb, "Design Capacity", buf1, true);
        sysinfo_format_battery_capacity_mwh(snap->power.full_charge_capacity_mwh, buf1, sizeof buf1);
        html_kv_row(&sb, "Full Charge Capacity", buf1, true);
        {
            const char *bcls = snap->power.health_percent >= 80.0f ? "ok"
                             : (snap->power.health_percent >= 60.0f ? "warn" : "bad");
            sb_appendf(&sb, "<tr><th>Battery Health</th><td>%.1f%% (%.1f%% wear)"
                       "<div class=\"bar %s\"><span style=\"width:%.1f%%\"></span></div></td></tr>\n",
                       (double)snap->power.health_percent, (double)snap->power.wear_percent,
                       bcls, (double)snap->power.health_percent);
        }
        if (snap->power.cycle_count > 0) {
            snprintf(buf1, sizeof buf1, "%u", (unsigned)snap->power.cycle_count);
            html_kv_row(&sb, "Cycle Count", buf1, true);
        }
    }
    sb_appendf(&sb, "</table></section>\n");
    sb_appendf(&sb, "</div>\n");

    /* Memory */
    sb_appendf(&sb, "<section class=\"card\"><h2>Memory</h2><table>\n");
    sysinfo_format_bytes(snap->memory.installed_bytes ? snap->memory.installed_bytes : snap->memory.total_usable_bytes,
                         buf1, sizeof buf1);
    sysinfo_format_bytes(snap->memory.total_usable_bytes, buf2, sizeof buf2);
    {
        char mline[160];
        snprintf(mline, sizeof mline, "%s installed (%s usable)", buf1, buf2);
        html_kv_row(&sb, "Capacity", mline, false);
    }
    if (snap->memory.primary_type[0] || snap->memory.primary_speed_mts > 0) {
        snprintf(buf1, sizeof buf1, "%s%s%u MT/s",
                 snap->memory.primary_type,
                 snap->memory.primary_type[0] ? " @ " : "",
                 (unsigned)snap->memory.primary_speed_mts);
        html_kv_row(&sb, "Type & Speed", buf1, false);
    }
    if (snap->memory.total_slots > 0) {
        snprintf(buf1, sizeof buf1, "%u / %u",
                 (unsigned)snap->memory.used_slots, (unsigned)snap->memory.total_slots);
        html_kv_row(&sb, "Slots Used", buf1, true);
    }
    sb_appendf(&sb, "</table>\n");
    if (snap->memory.slot_count > 0) {
        sb_appendf(&sb, "<table class=\"tbl\" style=\"margin-top:10px\"><tr><th>Slot</th><th>Size</th><th>Type</th><th>Speed</th><th>Manufacturer</th><th>Part Number</th></tr>\n");
        for (size_t i = 0; i < snap->memory.slot_count; ++i) {
            const sysinfo_ram_slot *sl = &snap->memory.slots[i];
            if (!sl->populated) continue;
            sysinfo_format_bytes(sl->size_bytes, buf1, sizeof buf1);
            uint32_t spd = sl->configured_speed_mts ? sl->configured_speed_mts : sl->speed_mts;
            snprintf(buf2, sizeof buf2, "%u MT/s", (unsigned)spd);
            sb_appendf(&sb, "<tr><td class=\"mono\">");
            sb_append_html_or_dash(&sb, sl->device_locator);
            sb_appendf(&sb, "</td><td class=\"mono\">");
            sb_append_html(&sb, buf1);
            sb_appendf(&sb, "</td><td>");
            sb_append_html_or_dash(&sb, sl->memory_type);
            sb_appendf(&sb, "</td><td class=\"mono\">");
            sb_append_html(&sb, spd ? buf2 : "—");
            sb_appendf(&sb, "</td><td>");
            sb_append_html_or_dash(&sb, sl->manufacturer);
            sb_appendf(&sb, "</td><td class=\"mono\">");
            sb_append_html_or_dash(&sb, sl->part_number);
            sb_appendf(&sb, "</td></tr>\n");
        }
        sb_appendf(&sb, "</table>\n");
    }
    sb_appendf(&sb, "</section>\n");

    /* Graphics & Displays */
    if (snap->gpu_count > 0 || snap->display_count > 0) {
        sb_appendf(&sb, "<section class=\"card\"><h2>Graphics &amp; Displays</h2>\n");
        if (snap->gpu_count > 0) {
            sb_appendf(&sb, "<table class=\"tbl\"><tr><th>Adapter</th><th>Vendor</th><th>VRAM</th><th>Driver</th><th>Temp</th></tr>\n");
            for (size_t i = 0; i < snap->gpu_count; ++i) {
                const sysinfo_gpu *g = &snap->gpus[i];
                sysinfo_format_bytes(g->dedicated_vram_bytes, buf1, sizeof buf1);
                float gt = 0.0f;
                bool has_gt = sysinfo_resolve_gpu_temp(snap, tel, i, &gt);
                sysinfo_format_temp_c(gt, has_gt, buf2, sizeof buf2);
                sb_appendf(&sb, "<tr><td>");
                sb_append_html_or_dash(&sb, g->name);
                sb_appendf(&sb, "</td><td>");
                sb_append_html_or_dash(&sb, g->vendor);
                sb_appendf(&sb, "</td><td class=\"mono\">");
                sb_append_html(&sb, g->dedicated_vram_bytes ? buf1 : "—");
                sb_appendf(&sb, "</td><td class=\"mono\">");
                sb_append_html_or_dash(&sb, g->driver_version);
                sb_appendf(&sb, "</td><td class=\"mono\">");
                sb_append_html(&sb, buf2);
                sb_appendf(&sb, "</td></tr>\n");
            }
            sb_appendf(&sb, "</table>\n");
        }
        if (snap->display_count > 0) {
            sb_appendf(&sb, "<table class=\"tbl\" style=\"margin-top:10px\"><tr><th>Display</th><th>Resolution</th><th>Refresh</th><th>Scale</th></tr>\n");
            for (size_t i = 0; i < snap->display_count; ++i) {
                const sysinfo_display *d = &snap->displays[i];
                sb_appendf(&sb, "<tr><td>");
                sb_append_html_or_dash(&sb, d->name);
                if (d->is_primary) sb_appendf(&sb, " (Primary)");
                sb_appendf(&sb, "</td><td class=\"mono\">%ux%u</td><td class=\"mono\">%u Hz</td><td class=\"mono\">%u%%</td></tr>\n",
                           (unsigned)d->width, (unsigned)d->height,
                           (unsigned)d->refresh_hz, (unsigned)d->scale_percent);
            }
            sb_appendf(&sb, "</table>\n");
        }
        sb_appendf(&sb, "</section>\n");
    }

    /* Storage */
    if (snap->disk_count > 0 || snap->volume_count > 0) {
        sb_appendf(&sb, "<section class=\"card\"><h2>Storage</h2>\n");
        if (snap->disk_count > 0) {
            sb_appendf(&sb, "<table class=\"tbl\"><tr><th>Disk</th><th>Model</th><th>Type</th><th>Bus</th><th>Capacity</th><th>Temp</th></tr>\n");
            for (size_t i = 0; i < snap->disk_count; ++i) {
                const sysinfo_disk *d = &snap->disks[i];
                sysinfo_format_bytes_decimal(d->size_bytes, buf1, sizeof buf1);
                float dt = 0.0f;
                bool has_dt = sysinfo_resolve_disk_temp(snap, tel, d->disk_index, &dt);
                sysinfo_format_temp_c(dt, has_dt, buf2, sizeof buf2);
                sb_appendf(&sb, "<tr><td class=\"mono\">#%d</td><td>", d->disk_index);
                sb_append_html_or_dash(&sb, d->model);
                sb_appendf(&sb, "</td><td>");
                sb_append_html_or_dash(&sb, d->media_type);
                sb_appendf(&sb, "</td><td>");
                sb_append_html_or_dash(&sb, d->bus_type);
                sb_appendf(&sb, "</td><td class=\"mono\">");
                sb_append_html(&sb, buf1);
                sb_appendf(&sb, "</td><td class=\"mono\">");
                sb_append_html(&sb, buf2);
                sb_appendf(&sb, "</td></tr>\n");
            }
            sb_appendf(&sb, "</table>\n");
        }
        if (snap->volume_count > 0) {
            sb_appendf(&sb, "<table class=\"tbl\" style=\"margin-top:10px\"><tr><th>Volume</th><th>Label</th><th>FS</th><th>Usage</th></tr>\n");
            for (size_t i = 0; i < snap->volume_count; ++i) {
                const sysinfo_volume *v = &snap->volumes[i];
                sysinfo_format_bytes(v->used_bytes, buf1, sizeof buf1);
                sysinfo_format_bytes(v->total_bytes, buf2, sizeof buf2);
                const char *vcls = v->used_percent >= 90.0f ? "bad"
                                 : (v->used_percent >= 75.0f ? "warn" : "");
                sb_appendf(&sb, "<tr><td class=\"mono\">");
                sb_append_html(&sb, v->root_path);
                sb_appendf(&sb, "</td><td>");
                sb_append_html(&sb, v->label[0] ? v->label : "Local Disk");
                sb_appendf(&sb, "</td><td class=\"mono\">");
                sb_append_html_or_dash(&sb, v->filesystem);
                sb_appendf(&sb, "</td><td>");
                sb_append_html(&sb, buf1);
                sb_appendf(&sb, " / ");
                sb_append_html(&sb, buf2);
                sb_appendf(&sb, " (%.0f%%)<div class=\"bar %s\"><span style=\"width:%.1f%%\"></span></div></td></tr>\n",
                           (double)v->used_percent, vcls,
                           (double)(v->used_percent > 100.0f ? 100.0f : (v->used_percent < 0.0f ? 0.0f : v->used_percent)));
            }
            sb_appendf(&sb, "</table>\n");
        }
        sb_appendf(&sb, "</section>\n");
    }

    /* Network Adapters */
    if (snap->adapter_count > 0) {
        sb_appendf(&sb, "<section class=\"card\"><h2>Network Adapters</h2>\n");
        sb_appendf(&sb, "<table class=\"tbl\"><tr><th>Adapter</th><th>Type</th><th>Status</th><th>Speed</th><th>IPv4</th><th>MAC</th></tr>\n");
        for (size_t i = 0; i < snap->adapter_count; ++i) {
            const sysinfo_net_adapter *a = &snap->adapters[i];
            if (a->is_virtual && !a->is_up) continue;
            sysinfo_format_link_speed(a->link_speed_bps, buf1, sizeof buf1);
            sb_appendf(&sb, "<tr><td>");
            sb_append_html_or_dash(&sb, a->friendly_name);
            sb_appendf(&sb, "</td><td>");
            sb_append_html_or_dash(&sb, a->adapter_type);
            sb_appendf(&sb, "</td><td>");
            sb_append_html_or_dash(&sb, a->status);
            sb_appendf(&sb, "</td><td class=\"mono\">");
            sb_append_html(&sb, buf1);
            sb_appendf(&sb, "</td><td class=\"mono\">");
            sb_append_html_or_dash(&sb, a->ipv4);
            sb_appendf(&sb, "</td><td class=\"mono\">");
            sb_append_html_or_dash(&sb, a->mac_address);
            sb_appendf(&sb, "</td></tr>\n");
        }
        sb_appendf(&sb, "</table></section>\n");
    }

    sb_appendf(&sb, "</div>\n</body>\n</html>\n");

    if (sb.oom) {
        free(sb.data);
        return NULL;
    }
    return sb.data;
}
