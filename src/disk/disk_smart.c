#define WIN32_LEAN_AND_MEAN
#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0A00
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif

#include <windows.h>
#include <winioctl.h>

#include "disk_smart.h"
#include "winkit_common.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    DISK_NVME_LOG_HEALTH_INFO = 0x02,
    DISK_NVME_LOG_SIZE = 512,
    DISK_ATA_SMART_SIZE = 512,
    DISK_TEMP_CAUTION_C = 65,
    DISK_TEMP_CRITICAL_C = 75,
    DISK_WEAR_CAUTION_PCT = 80,
    DISK_WEAR_CRITICAL_PCT = 95,
};

/* ---------------- Pure Byte & Math Helpers ---------------- */

static uint16_t read_le16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint64_t read_le48(const uint8_t *p) {
    return ((uint64_t)p[0]) |
           ((uint64_t)p[1] << 8) |
           ((uint64_t)p[2] << 16) |
           ((uint64_t)p[3] << 24) |
           ((uint64_t)p[4] << 32) |
           ((uint64_t)p[5] << 40);
}

static uint64_t read_le64(const uint8_t *p) {
    return ((uint64_t)p[0]) |
           ((uint64_t)p[1] << 8) |
           ((uint64_t)p[2] << 16) |
           ((uint64_t)p[3] << 24) |
           ((uint64_t)p[4] << 32) |
           ((uint64_t)p[5] << 40) |
           ((uint64_t)p[6] << 48) |
           ((uint64_t)p[7] << 56);
}

static uint64_t read_le128_clamped(const uint8_t *p) {
    uint64_t lo = read_le64(p);
    uint64_t hi = read_le64(p + 8);
    if (hi != 0) return UINT64_MAX;
    return lo;
}

static uint64_t mul_u64_clamped(uint64_t a, uint64_t b) {
    if (a == 0 || b == 0) return 0;
    if (a > UINT64_MAX / b) return UINT64_MAX;
    return a * b;
}

static void append_note(char *buf, size_t cap, size_t *pos, const char *note) {
    if (!buf || cap == 0 || !pos || !note || !note[0] || *pos + 1 >= cap) return;
    int n = snprintf(buf + *pos, cap - *pos, "%s%s", *pos > 0 ? " · " : "", note);
    if (n > 0) {
        size_t added = (size_t)n;
        *pos = (*pos + added < cap) ? (*pos + added) : (cap - 1);
    }
}

/* ---------------- Display Helpers ---------------- */

const char *disk_smart_status_label(disk_smart_status status) {
    switch (status) {
    case DISK_SMART_HEALTHY:     return "Healthy";
    case DISK_SMART_CAUTION:     return "Caution";
    case DISK_SMART_CRITICAL:    return "Critical";
    case DISK_SMART_UNAVAILABLE:
    default:                     return "Unavailable";
    }
}

const char *disk_smart_protocol_label(disk_smart_protocol proto) {
    switch (proto) {
    case DISK_SMART_PROTO_NVME: return "NVMe Health Log";
    case DISK_SMART_PROTO_ATA:  return "ATA / SATA S.M.A.R.T.";
    case DISK_SMART_PROTO_NONE:
    default:                    return "Unsupported";
    }
}

const char *disk_smart_ata_attr_name(uint8_t attr_id) {
    switch (attr_id) {
    case 0x01: return "Read Error Rate";
    case 0x02: return "Throughput Performance";
    case 0x03: return "Spin-Up Time";
    case 0x04: return "Start/Stop Count";
    case 0x05: return "Reallocated Sectors Count";
    case 0x07: return "Seek Error Rate";
    case 0x08: return "Seek Time Performance";
    case 0x09: return "Power-On Hours";
    case 0x0A: return "Spin Retry Count";
    case 0x0B: return "Recalibration Retries";
    case 0x0C: return "Power Cycle Count";
    case 0xAA: return "Available Reserved Space";
    case 0xAB: return "SSD Program Fail Count";
    case 0xAC: return "SSD Erase Fail Count";
    case 0xAD: return "SSD Wear Leveling Count";
    case 0xAE: return "Unexpected Power Loss";
    case 0xA9: return "Remaining Lifetime %";
    case 0xB1: return "Wear Range Delta";
    case 0xB5: return "Program Fail Count Total";
    case 0xB6: return "Erase Fail Count Total";
    case 0xB7: return "Runtime Bad Block";
    case 0xB8: return "End-to-End Error";
    case 0xBB: return "Reported Uncorrectable Errors";
    case 0xBC: return "Command Timeout";
    case 0xBD: return "High Fly Writes";
    case 0xBE: return "Airflow Temperature";
    case 0xBF: return "G-Sense Error Rate";
    case 0xC0: return "Power-Off Retract Count";
    case 0xC1: return "Load/Unload Cycle Count";
    case 0xC2: return "Temperature";
    case 0xC3: return "Hardware ECC Recovered";
    case 0xC4: return "Reallocation Event Count";
    case 0xC5: return "Current Pending Sector Count";
    case 0xC6: return "Offline Uncorrectable Sectors";
    case 0xC7: return "UltraDMA CRC Error Count";
    case 0xC8: return "Multi-Zone Error Rate";
    case 0xCA: return "Percent Lifetime Used";
    case 0xE6: return "Drive Life Protection";
    case 0xE7: return "SSD Life Left";
    case 0xE8: return "Endurance Remaining";
    case 0xE9: return "Media Wearout Indicator";
    case 0xEA: return "Average Erase Count";
    case 0xF1: return "Total Host Writes (LBAs)";
    case 0xF2: return "Total Host Reads (LBAs)";
    case 0xF9: return "NAND Writes (1 GiB)";
    default:   return "Vendor Specific";
    }
}

void disk_smart_format_nvme_warnings(uint8_t cw, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (cw == 0) {
        snprintf(out, cap, "None (0x00)");
        return;
    }
    size_t pos = 0;
    if (cw & 0x01u) append_note(out, cap, &pos, "Spare below threshold");
    if (cw & 0x02u) append_note(out, cap, &pos, "Temperature out of range");
    if (cw & 0x04u) append_note(out, cap, &pos, "Reliability degraded");
    if (cw & 0x08u) append_note(out, cap, &pos, "Media in read-only mode");
    if (cw & 0x10u) append_note(out, cap, &pos, "Volatile backup failed");
    if (cw & 0x20u) append_note(out, cap, &pos, "PMR unreliable");
    if (pos == 0) {
        snprintf(out, cap, "Flags 0x%02X", (unsigned)cw);
    }
}

/* ---------------- Health Classification ---------------- */

disk_smart_status disk_smart_classify_health(disk_smart_info *info) {
    if (!info) return DISK_SMART_UNAVAILABLE;
    if (!info->supported) {
        info->status = DISK_SMART_UNAVAILABLE;
        if (!info->summary[0]) {
            snprintf(info->summary, sizeof info->summary, "%s",
                     info->unavailable_reason[0]
                         ? info->unavailable_reason
                         : "S.M.A.R.T. health data is unavailable for this drive.");
        }
        return info->status;
    }

    bool is_critical = false;
    bool is_caution = false;
    char notes[192] = { 0 };
    size_t pos = 0;

    if (info->predict_failure) {
        is_critical = true;
        append_note(notes, sizeof notes, &pos, "Imminent failure predicted by drive firmware");
    }
    if (info->critical_warning != 0) {
        is_critical = true;
        char wbuf[128];
        disk_smart_format_nvme_warnings(info->critical_warning, wbuf, sizeof wbuf);
        append_note(notes, sizeof notes, &pos, wbuf);
    }
    if (info->has_spare && info->has_spare_threshold &&
        info->spare_threshold > 0 && info->available_spare < info->spare_threshold) {
        is_critical = true;
        char sbuf[64];
        snprintf(sbuf, sizeof sbuf, "Spare %u%% below threshold (%u%%)",
                 (unsigned)info->available_spare, (unsigned)info->spare_threshold);
        append_note(notes, sizeof notes, &pos, sbuf);
    }
    if (info->has_wear) {
        if (info->wear_percent >= DISK_WEAR_CRITICAL_PCT) {
            is_critical = true;
            char wbuf[48];
            snprintf(wbuf, sizeof wbuf, "SSD wear critical (%u%% used)", (unsigned)info->wear_percent);
            append_note(notes, sizeof notes, &pos, wbuf);
        } else if (info->wear_percent >= DISK_WEAR_CAUTION_PCT) {
            is_caution = true;
            char wbuf[48];
            snprintf(wbuf, sizeof wbuf, "High SSD wear (%u%% used)", (unsigned)info->wear_percent);
            append_note(notes, sizeof notes, &pos, wbuf);
        }
    }
    if (info->has_temp) {
        if (info->temp_c >= DISK_TEMP_CRITICAL_C) {
            is_critical = true;
            char tbuf[48];
            snprintf(tbuf, sizeof tbuf, "Critical temperature (%d°C)", info->temp_c);
            append_note(notes, sizeof notes, &pos, tbuf);
        } else if (info->temp_c >= DISK_TEMP_CAUTION_C) {
            is_caution = true;
            char tbuf[48];
            snprintf(tbuf, sizeof tbuf, "High temperature (%d°C)", info->temp_c);
            append_note(notes, sizeof notes, &pos, tbuf);
        }
    }
    if (info->has_reallocated && info->reallocated_sectors > 0) {
        is_caution = true;
        char rbuf[64];
        snprintf(rbuf, sizeof rbuf, "%llu reallocated sector%s",
                 (unsigned long long)info->reallocated_sectors,
                 info->reallocated_sectors == 1 ? "" : "s");
        append_note(notes, sizeof notes, &pos, rbuf);
    }
    if (info->has_pending && info->pending_sectors > 0) {
        is_caution = true;
        char pbuf[64];
        snprintf(pbuf, sizeof pbuf, "%llu pending sector%s",
                 (unsigned long long)info->pending_sectors,
                 info->pending_sectors == 1 ? "" : "s");
        append_note(notes, sizeof notes, &pos, pbuf);
    }
    if (info->has_uncorrectable && info->uncorrectable_sectors > 0) {
        is_caution = true;
        char ubuf[64];
        snprintf(ubuf, sizeof ubuf, "%llu uncorrectable sector%s",
                 (unsigned long long)info->uncorrectable_sectors,
                 info->uncorrectable_sectors == 1 ? "" : "s");
        append_note(notes, sizeof notes, &pos, ubuf);
    }
    if (info->has_media_errors && info->media_errors > 0) {
        is_caution = true;
        char mbuf[64];
        snprintf(mbuf, sizeof mbuf, "%llu media integrity error%s",
                 (unsigned long long)info->media_errors,
                 info->media_errors == 1 ? "" : "s");
        append_note(notes, sizeof notes, &pos, mbuf);
    }

    /* Check ATA pre-fail threshold breaches */
    for (size_t i = 0; i < info->attr_count; ++i) {
        const disk_smart_attr *a = &info->attrs[i];
        bool is_prefail = (a->flags & 0x0001u) != 0;
        if (is_prefail && a->has_threshold && a->threshold > 0 &&
            a->current > 0 && a->current <= a->threshold) {
            is_critical = true;
            char abuf[80];
            snprintf(abuf, sizeof abuf, "%s below threshold (%u <= %u)",
                     a->name, (unsigned)a->current, (unsigned)a->threshold);
            append_note(notes, sizeof notes, &pos, abuf);
            break;
        }
    }

    if (is_critical) {
        info->status = DISK_SMART_CRITICAL;
        snprintf(info->summary, sizeof info->summary,
                 "Critical — Back up data immediately: %s",
                 notes[0] ? notes : "Drive health threshold exceeded.");
    } else if (is_caution) {
        info->status = DISK_SMART_CAUTION;
        snprintf(info->summary, sizeof info->summary,
                 "Caution — %s",
                 notes[0] ? notes : "Degraded health indicators detected.");
    } else {
        info->status = DISK_SMART_HEALTHY;
        if (info->has_wear && info->has_temp) {
            snprintf(info->summary, sizeof info->summary,
                     "Healthy — %u%% life remaining · %d°C · No critical errors.",
                     (unsigned)info->health_remaining, info->temp_c);
        } else if (info->has_temp) {
            snprintf(info->summary, sizeof info->summary,
                     "Healthy — %d°C · All S.M.A.R.T. health indicators normal.",
                     info->temp_c);
        } else {
            snprintf(info->summary, sizeof info->summary,
                     "Healthy — All S.M.A.R.T. health indicators normal.");
        }
    }
    return info->status;
}

/* ---------------- Pure NVMe Log Page 0x02 Parser ---------------- */

bool disk_smart_parse_nvme_log(const uint8_t *log_512, size_t len, disk_smart_info *out) {
    if (!log_512 || len < DISK_NVME_LOG_SIZE || !out) return false;

    /* Reject an completely zeroed buffer (some broken bridges return 512 zero bytes) */
    bool any_nonzero = false;
    for (size_t i = 0; i < 192; ++i) {
        if (log_512[i] != 0) {
            any_nonzero = true;
            break;
        }
    }
    if (!any_nonzero) return false;

    int saved_idx = out->disk_index;
    bool saved_pred = out->predict_failure;
    memset(out, 0, sizeof *out);
    out->disk_index = saved_idx;
    out->predict_failure = saved_pred;
    out->supported = true;
    out->protocol = DISK_SMART_PROTO_NVME;

    out->critical_warning = log_512[0];

    uint16_t temp_k = read_le16(log_512 + 1);
    if (temp_k >= 200u && temp_k <= 450u) {
        out->has_temp = true;
        out->temp_c = (int)temp_k - 273;
    }

    if (log_512[3] <= 100u) {
        out->has_spare = true;
        out->available_spare = log_512[3];
    }
    if (log_512[4] <= 100u) {
        out->has_spare_threshold = true;
        out->spare_threshold = log_512[4];
    }

    out->has_wear = true;
    out->wear_percent = log_512[5];
    out->health_remaining = (out->wear_percent >= 100u) ? 0u : (uint8_t)(100u - out->wear_percent);

    /* Data Units Read / Written: reported in units of 1000 * 512 = 512,000 bytes */
    uint64_t units_read = read_le128_clamped(log_512 + 32);
    uint64_t units_written = read_le128_clamped(log_512 + 48);
    out->has_bytes_read = true;
    out->bytes_read = mul_u64_clamped(units_read, 512000ULL);
    out->has_bytes_written = true;
    out->bytes_written = mul_u64_clamped(units_written, 512000ULL);

    out->has_power_cycles = true;
    out->power_cycles = read_le128_clamped(log_512 + 112);

    out->has_power_on_hours = true;
    out->power_on_hours = read_le128_clamped(log_512 + 128);

    out->has_unsafe_shutdowns = true;
    out->unsafe_shutdowns = read_le128_clamped(log_512 + 144);

    out->has_media_errors = true;
    out->media_errors = read_le128_clamped(log_512 + 160);

    out->error_log_entries = read_le128_clamped(log_512 + 176);

    disk_smart_classify_health(out);
    return true;
}

/* ---------------- Pure ATA S.M.A.R.T. Attribute Parser ---------------- */

static bool lookup_ata_threshold(const uint8_t *thresh_512, size_t thresh_len,
                                 uint8_t id, uint8_t *out_thresh) {
    if (!thresh_512 || thresh_len < 362 || id == 0) return false;
    for (size_t i = 0; i < DISK_SMART_MAX_ATTRS; ++i) {
        const uint8_t *te = thresh_512 + 2 + i * 12;
        if (te[0] == id) {
            *out_thresh = te[1];
            return true;
        }
    }
    return false;
}

bool disk_smart_parse_ata_attributes(const uint8_t *attr_512, size_t attr_len,
                                     const uint8_t *thresh_512, size_t thresh_len,
                                     bool predict_failure,
                                     disk_smart_info *out) {
    if (!attr_512 || attr_len < 362 || !out) return false;

    int saved_idx = out->disk_index;
    memset(out, 0, sizeof *out);
    out->disk_index = saved_idx;
    out->predict_failure = predict_failure;

    bool has_c2_temp = false;
    int wear_priority = 0; /* 0 = none, 1 = E9, 2 = CA/A9, 3 = E7 */

    for (size_t i = 0; i < DISK_SMART_MAX_ATTRS; ++i) {
        const uint8_t *e = attr_512 + 2 + i * 12;
        uint8_t id = e[0];
        if (id == 0) continue;

        /* Skip duplicate attribute IDs if a quirky controller repeats them */
        bool dup = false;
        for (size_t j = 0; j < out->attr_count; ++j) {
            if (out->attrs[j].id == id) {
                dup = true;
                break;
            }
        }
        if (dup) continue;

        uint16_t flags = read_le16(e + 1);
        uint8_t current = e[3];
        uint8_t worst = e[4];
        uint64_t raw = read_le48(e + 5);

        if (out->attr_count < DISK_SMART_MAX_ATTRS) {
            disk_smart_attr *a = &out->attrs[out->attr_count++];
            a->id = id;
            a->flags = flags;
            a->current = current;
            a->worst = worst;
            a->raw_value = raw;
            uint8_t th = 0;
            if (lookup_ata_threshold(thresh_512, thresh_len, id, &th)) {
                a->has_threshold = true;
                a->threshold = th;
            }
            snprintf(a->name, sizeof a->name, "%s", disk_smart_ata_attr_name(id));
        }

        switch (id) {
        case 0x05: /* Reallocated Sectors Count */
            out->has_reallocated = true;
            out->reallocated_sectors = raw & 0xFFFFFFFFULL;
            break;
        case 0x09: /* Power-On Hours */
            out->has_power_on_hours = true;
            out->power_on_hours = raw & 0xFFFFFFFFULL;
            break;
        case 0x0C: /* Power Cycle Count */
            out->has_power_cycles = true;
            out->power_cycles = raw & 0xFFFFFFFFULL;
            break;
        case 0xC2: /* Temperature (Celsius in low byte) */
            if (e[5] >= 1u && e[5] <= 115u) {
                out->has_temp = true;
                out->temp_c = (int)e[5];
                has_c2_temp = true;
            }
            break;
        case 0xBE: /* Airflow Temperature */
            if (!has_c2_temp) {
                if (e[5] >= 1u && e[5] <= 115u) {
                    out->has_temp = true;
                    out->temp_c = (int)e[5];
                } else if (current > 0u && current < 100u) {
                    int c = 100 - (int)current;
                    if (c >= 1 && c <= 115) {
                        out->has_temp = true;
                        out->temp_c = c;
                    }
                }
            }
            break;
        case 0xC5: /* Current Pending Sector Count */
            out->has_pending = true;
            out->pending_sectors = raw & 0xFFFFFFFFULL;
            break;
        case 0xC6: /* Offline Uncorrectable Sector Count */
            out->has_uncorrectable = true;
            out->uncorrectable_sectors = raw & 0xFFFFFFFFULL;
            break;
        case 0xE7: /* SSD Life Left (current = remaining %, 0..100) */
            if (wear_priority < 3 && current <= 100u) {
                wear_priority = 3;
                out->has_wear = true;
                out->health_remaining = current;
                out->wear_percent = (uint8_t)(100u - current);
            }
            break;
        case 0xA9: /* Remaining Lifetime % (current = remaining %, 0..100) */
            if (wear_priority < 2 && current <= 100u) {
                wear_priority = 2;
                out->has_wear = true;
                out->health_remaining = current;
                out->wear_percent = (uint8_t)(100u - current);
            }
            break;
        case 0xCA: /* Percent Lifetime Used (Crucial/Micron: raw = used % or 100 - current) */
            if (wear_priority < 2) {
                if (raw <= 100ULL) {
                    wear_priority = 2;
                    out->has_wear = true;
                    out->wear_percent = (uint8_t)raw;
                    out->health_remaining = (uint8_t)(100u - out->wear_percent);
                } else if (current <= 100u) {
                    wear_priority = 2;
                    out->has_wear = true;
                    out->health_remaining = current;
                    out->wear_percent = (uint8_t)(100u - current);
                }
            }
            break;
        case 0xE8: /* Endurance Remaining / Available Reserved Space */
            if (wear_priority < 1) {
                if (current > 0u && current <= 100u) {
                    wear_priority = 1;
                    out->has_wear = true;
                    out->health_remaining = current;
                    out->wear_percent = (uint8_t)(100u - current);
                } else if (current == 0u && raw > 0ULL && raw <= 100ULL) {
                    wear_priority = 1;
                    out->has_wear = true;
                    out->health_remaining = (uint8_t)raw;
                    out->wear_percent = (uint8_t)(100u - out->health_remaining);
                }
            }
            break;
        case 0xE9: /* Media Wearout Indicator (Intel: current = remaining %) */
            if (wear_priority < 1 && current <= 100u) {
                wear_priority = 1;
                out->has_wear = true;
                out->health_remaining = current;
                out->wear_percent = (uint8_t)(100u - current);
            }
            break;
        case 0xF1: /* Total LBAs Written (512-byte sectors) */
            if (raw > 0) {
                out->has_bytes_written = true;
                out->bytes_written = mul_u64_clamped(raw, 512ULL);
            }
            break;
        case 0xF2: /* Total LBAs Read (512-byte sectors) */
            if (raw > 0) {
                out->has_bytes_read = true;
                out->bytes_read = mul_u64_clamped(raw, 512ULL);
            }
            break;
        default:
            break;
        }
    }

    if (out->attr_count == 0 && !predict_failure) {
        return false;
    }

    out->supported = true;
    out->protocol = DISK_SMART_PROTO_ATA;
    disk_smart_classify_health(out);
    return true;
}

/* ---------------- Native Windows IOCTL Query Helpers ---------------- */

static bool query_nvme_health_ioctl(HANDLE h, STORAGE_PROPERTY_ID prop_id, disk_smart_info *out) {
    const DWORD hdr_off = (DWORD)FIELD_OFFSET(STORAGE_PROPERTY_QUERY, AdditionalParameters);
    const DWORD buf_size = hdr_off + (DWORD)sizeof(STORAGE_PROTOCOL_SPECIFIC_DATA) + DISK_NVME_LOG_SIZE;
    BYTE *buf = calloc(1, buf_size);
    if (!buf) return false;

    STORAGE_PROPERTY_QUERY *query = (STORAGE_PROPERTY_QUERY *)buf;
    query->PropertyId = prop_id;
    query->QueryType = PropertyStandardQuery;

    STORAGE_PROTOCOL_SPECIFIC_DATA *psd = (STORAGE_PROTOCOL_SPECIFIC_DATA *)query->AdditionalParameters;
    psd->ProtocolType = ProtocolTypeNvme;
    psd->DataType = NVMeDataTypeLogPage;
    psd->ProtocolDataRequestValue = DISK_NVME_LOG_HEALTH_INFO;
    psd->ProtocolDataRequestSubValue = 0;
    psd->ProtocolDataOffset = (DWORD)sizeof(STORAGE_PROTOCOL_SPECIFIC_DATA);
    psd->ProtocolDataLength = DISK_NVME_LOG_SIZE;

    DWORD bytes_ret = 0;
    BOOL ok = DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY,
                              buf, buf_size, buf, buf_size, &bytes_ret, NULL);
    bool parsed = false;
    if (ok && bytes_ret >= (DWORD)sizeof(STORAGE_PROTOCOL_DATA_DESCRIPTOR)) {
        const STORAGE_PROTOCOL_DATA_DESCRIPTOR *desc = (const STORAGE_PROTOCOL_DATA_DESCRIPTOR *)buf;
        const DWORD data_off = desc->ProtocolSpecificData.ProtocolDataOffset;
        const DWORD data_len = desc->ProtocolSpecificData.ProtocolDataLength;
        const size_t base_off = (size_t)((const BYTE *)&desc->ProtocolSpecificData - buf);
        if (data_off >= (DWORD)sizeof(STORAGE_PROTOCOL_SPECIFIC_DATA) &&
            data_len >= DISK_NVME_LOG_SIZE &&
            base_off + (size_t)data_off + DISK_NVME_LOG_SIZE <= (size_t)buf_size &&
            base_off + (size_t)data_off + DISK_NVME_LOG_SIZE <= (size_t)bytes_ret) {
            const uint8_t *log_bytes = (const uint8_t *)((const BYTE *)&desc->ProtocolSpecificData + data_off);
            parsed = disk_smart_parse_nvme_log(log_bytes, DISK_NVME_LOG_SIZE, out);
        }
    }

    free(buf);
    return parsed;
}

static bool query_ata_smart_cmd(HANDLE h, int disk_index, BYTE feature, uint8_t out_512[DISK_ATA_SMART_SIZE]) {
    SENDCMDINPARAMS in_params;
    memset(&in_params, 0, sizeof in_params);
    in_params.cBufferSize = READ_ATTRIBUTE_BUFFER_SIZE;
    in_params.irDriveRegs.bFeaturesReg = feature;
    in_params.irDriveRegs.bSectorCountReg = 1;
    in_params.irDriveRegs.bSectorNumberReg = 1;
    in_params.irDriveRegs.bCylLowReg = SMART_CYL_LOW;
    in_params.irDriveRegs.bCylHighReg = SMART_CYL_HI;
    in_params.irDriveRegs.bDriveHeadReg = (BYTE)(0xA0u | (((unsigned)disk_index & 1u) << 4));
    in_params.irDriveRegs.bCommandReg = SMART_CMD;
    in_params.bDriveNumber = (BYTE)disk_index;

    const DWORD out_size = (DWORD)(sizeof(SENDCMDOUTPARAMS) - 1 + READ_ATTRIBUTE_BUFFER_SIZE);
    BYTE *out_buf = calloc(1, out_size);
    if (!out_buf) return false;

    DWORD bytes_ret = 0;
    BOOL ok = DeviceIoControl(h, SMART_RCV_DRIVE_DATA,
                              &in_params, (DWORD)(sizeof(SENDCMDINPARAMS) - 1),
                              out_buf, out_size, &bytes_ret, NULL);
    bool got = false;
    if (ok && bytes_ret >= out_size) {
        const SENDCMDOUTPARAMS *op = (const SENDCMDOUTPARAMS *)out_buf;
        if (op->DriverStatus.bDriverError == SMART_NO_ERROR) {
            memcpy(out_512, op->bBuffer, DISK_ATA_SMART_SIZE);
            got = true;
        }
    }

    free(out_buf);
    return got;
}

typedef struct {
    WORD Index;
    SHORT Temperature;
    SHORT OverThreshold;
    SHORT UnderThreshold;
    BOOLEAN OverThresholdChangable;
    BOOLEAN UnderThresholdChangable;
    BOOLEAN EventGenerated;
    BYTE Reserved0;
    DWORD Reserved1;
} DISK_STORAGE_TEMP_INFO;

typedef struct {
    DWORD Version;
    DWORD Size;
    SHORT CriticalTemperature;
    SHORT WarningTemperature;
    WORD InfoCount;
    BYTE Reserved0[2];
    DWORD Reserved1[2];
    DISK_STORAGE_TEMP_INFO TemperatureInfo[8];
} DISK_STORAGE_TEMP_DESC;

static bool query_storage_temp_ioctl(HANDLE h, int *temp_c_out) {
    STORAGE_PROPERTY_QUERY spq;
    memset(&spq, 0, sizeof spq);
    spq.PropertyId = (STORAGE_PROPERTY_ID)39; /* StorageDeviceTemperatureProperty */
    spq.QueryType = PropertyStandardQuery;

    DISK_STORAGE_TEMP_DESC desc;
    memset(&desc, 0, sizeof desc);
    DWORD bytes = 0;
    if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY,
                        &spq, sizeof spq, &desc, sizeof desc, &bytes, NULL) &&
        bytes >= 40 && desc.InfoCount > 0) {
        WORD cnt = desc.InfoCount < 8 ? desc.InfoCount : 8;
        for (WORD i = 0; i < cnt; ++i) {
            int c = (int)desc.TemperatureInfo[i].Temperature;
            if (c >= 5 && c <= 110) {
                *temp_c_out = c;
                return true;
            }
        }
    }
    return false;
}

bool disk_smart_query_drive(int disk_index, const char *bus_type, disk_smart_info *out) {
    if (!out) return false;
    memset(out, 0, sizeof *out);
    out->disk_index = disk_index;
    out->status = DISK_SMART_UNAVAILABLE;

    if (disk_index < 0) {
        snprintf(out->unavailable_reason, sizeof out->unavailable_reason, "Invalid physical disk number.");
        disk_smart_classify_health(out);
        return false;
    }

    wchar_t path[64];
    swprintf(path, sizeof path / sizeof path[0], L"\\\\.\\PhysicalDrive%d", disk_index);

    /* Try RW first (needed for ATA SMART_RCV_DRIVE_DATA), then RO, then metadata-only (works for NVMe on Win10/11) */
    HANDLE h = INVALID_HANDLE_VALUE;
    bool access_denied = false;
    static const DWORD accesses[3] = { GENERIC_READ | GENERIC_WRITE, GENERIC_READ, 0u };
    for (int i = 0; i < 3; ++i) {
        h = CreateFileW(path, accesses[i], FILE_SHARE_READ | FILE_SHARE_WRITE,
                        NULL, OPEN_EXISTING, 0, NULL);
        if (h != INVALID_HANDLE_VALUE) break;
        if (GetLastError() == ERROR_ACCESS_DENIED) access_denied = true;
    }
    if (h == INVALID_HANDLE_VALUE) {
        snprintf(out->unavailable_reason, sizeof out->unavailable_reason, "%s",
                 access_denied
                     ? "Administrator privileges are required to query S.M.A.R.T. health on this drive."
                     : "Could not open physical drive handle for S.M.A.R.T. query.");
        disk_smart_classify_health(out);
        return false;
    }

    /* Check OS-level failure prediction (works across ATA and many NVMe drivers) */
    STORAGE_PREDICT_FAILURE spf;
    memset(&spf, 0, sizeof spf);
    DWORD pred_bytes = 0;
    BOOL has_predict = DeviceIoControl(h, IOCTL_STORAGE_PREDICT_FAILURE,
                                       NULL, 0, &spf, sizeof spf, &pred_bytes, NULL);
    bool predict_failure = (has_predict && pred_bytes >= sizeof(DWORD) && spf.PredictFailure != 0);
    out->predict_failure = predict_failure;

    bool prefer_nvme = bus_type && winkit_str_eq_ci(bus_type, "NVMe");

    /* 1. NVMe Health Information Log Page (0x02) */
    if (prefer_nvme) {
        if (query_nvme_health_ioctl(h, StorageDeviceProtocolSpecificProperty, out) ||
            query_nvme_health_ioctl(h, StorageAdapterProtocolSpecificProperty, out)) {
            if (!out->has_temp) {
                int tc = 0;
                if (query_storage_temp_ioctl(h, &tc)) {
                    out->has_temp = true;
                    out->temp_c = tc;
                    disk_smart_classify_health(out);
                }
            }
            CloseHandle(h);
            return true;
        }
    }

    /* 2. ATA / SATA S.M.A.R.T. via SMART_RCV_DRIVE_DATA (READ_ATTRIBUTES + READ_THRESHOLDS) */
    uint8_t attr_buf[DISK_ATA_SMART_SIZE];
    uint8_t thresh_buf[DISK_ATA_SMART_SIZE];
    memset(attr_buf, 0, sizeof attr_buf);
    memset(thresh_buf, 0, sizeof thresh_buf);
    bool got_attrs = query_ata_smart_cmd(h, disk_index, READ_ATTRIBUTES, attr_buf);
    bool got_thresh = got_attrs && query_ata_smart_cmd(h, disk_index, READ_THRESHOLDS, thresh_buf);

    if (got_attrs &&
        disk_smart_parse_ata_attributes(attr_buf, sizeof attr_buf,
                                        got_thresh ? thresh_buf : NULL,
                                        got_thresh ? sizeof thresh_buf : 0,
                                        predict_failure, out)) {
        if (!out->has_temp) {
            int tc = 0;
            if (query_storage_temp_ioctl(h, &tc)) {
                out->has_temp = true;
                out->temp_c = tc;
                disk_smart_classify_health(out);
            }
        }
        CloseHandle(h);
        return true;
    }

    /* 3. Fallback: NVMe Health Log even when bus_type wasn't explicitly "NVMe" (e.g. NVMe USB/RAID bridge) */
    if (!prefer_nvme) {
        if (query_nvme_health_ioctl(h, StorageDeviceProtocolSpecificProperty, out) ||
            query_nvme_health_ioctl(h, StorageAdapterProtocolSpecificProperty, out)) {
            CloseHandle(h);
            return true;
        }
    }

    /* 4. Fallback: parse VendorSpecific[512] from IOCTL_STORAGE_PREDICT_FAILURE if it holds ATA SMART */
    if (has_predict && pred_bytes >= sizeof spf) {
        if (disk_smart_parse_ata_attributes(spf.VendorSpecific, sizeof spf.VendorSpecific,
                                            NULL, 0, predict_failure, out)) {
            if (!out->has_temp) {
                int tc = 0;
                if (query_storage_temp_ioctl(h, &tc)) {
                    out->has_temp = true;
                    out->temp_c = tc;
                    disk_smart_classify_health(out);
                }
            }
            CloseHandle(h);
            return true;
        }
    }

    /* 5. Fallback: PredictFailure alone succeeded without attribute table (e.g. SCSI/SAS/RAID) */
    if (has_predict && pred_bytes >= sizeof(DWORD)) {
        out->supported = true;
        out->protocol = DISK_SMART_PROTO_ATA;
        out->predict_failure = predict_failure;
        int tc = 0;
        if (query_storage_temp_ioctl(h, &tc)) {
            out->has_temp = true;
            out->temp_c = tc;
        }
        disk_smart_classify_health(out);
        CloseHandle(h);
        return true;
    }

    CloseHandle(h);

    if (access_denied) {
        snprintf(out->unavailable_reason, sizeof out->unavailable_reason,
                 "Administrator privileges may be required to read S.M.A.R.T. health on this drive.");
    } else if (bus_type && (winkit_str_eq_ci(bus_type, "USB") ||
                            winkit_str_eq_ci(bus_type, "SD") ||
                            winkit_str_eq_ci(bus_type, "MMC") ||
                            winkit_str_eq_ci(bus_type, "Virtual") ||
                            winkit_str_eq_ci(bus_type, "Storage Spaces"))) {
        snprintf(out->unavailable_reason, sizeof out->unavailable_reason,
                 "S.M.A.R.T. is not exposed by this %s bridge or controller.", bus_type);
    } else {
        snprintf(out->unavailable_reason, sizeof out->unavailable_reason,
                 "Drive or storage controller does not report S.M.A.R.T. telemetry.");
    }
    disk_smart_classify_health(out);
    return false;
}
