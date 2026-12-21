#ifndef WINKIT_DISK_SMART_H
#define WINKIT_DISK_SMART_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    DISK_SMART_MAX_ATTRS = 30,
};

typedef enum {
    DISK_SMART_PROTO_NONE = 0,
    DISK_SMART_PROTO_NVME,
    DISK_SMART_PROTO_ATA,
} disk_smart_protocol;

typedef enum {
    DISK_SMART_UNAVAILABLE = 0,
    DISK_SMART_HEALTHY,
    DISK_SMART_CAUTION,
    DISK_SMART_CRITICAL,
} disk_smart_status;

typedef struct {
    uint8_t id;
    uint16_t flags;
    uint8_t current;
    uint8_t worst;
    uint8_t threshold;
    bool has_threshold;
    uint64_t raw_value;
    char name[48];
} disk_smart_attr;

typedef struct {
    int disk_index;
    bool supported;
    disk_smart_protocol protocol;
    disk_smart_status status;

    /* Common normalized health telemetry */
    bool predict_failure;
    uint8_t critical_warning;       /* NVMe Critical Warning bitmask */
    bool has_temp;
    int temp_c;                     /* Composite / drive temperature in Celsius */
    bool has_wear;
    uint8_t wear_percent;           /* 0..255 (Percentage Used) */
    uint8_t health_remaining;       /* 0..100 (100 - clamped wear) */
    bool has_spare;
    uint8_t available_spare;        /* NVMe Available Spare % */
    bool has_spare_threshold;
    uint8_t spare_threshold;        /* NVMe Available Spare Threshold % */

    bool has_bytes_read;
    uint64_t bytes_read;            /* Total Bytes Read */
    bool has_bytes_written;
    uint64_t bytes_written;         /* Total Bytes Written (TBW) */
    bool has_power_cycles;
    uint64_t power_cycles;
    bool has_power_on_hours;
    uint64_t power_on_hours;
    bool has_unsafe_shutdowns;
    uint64_t unsafe_shutdowns;
    bool has_media_errors;
    uint64_t media_errors;          /* NVMe Media & Data Integrity Errors */
    uint64_t error_log_entries;     /* NVMe Number of Error Information Log Entries */

    /* Key ATA sector counters */
    bool has_reallocated;
    uint64_t reallocated_sectors;   /* ID 0x05 */
    bool has_pending;
    uint64_t pending_sectors;       /* ID 0xC5 */
    bool has_uncorrectable;
    uint64_t uncorrectable_sectors; /* ID 0xC6 */

    /* Parsed ATA attribute table */
    size_t attr_count;
    disk_smart_attr attrs[DISK_SMART_MAX_ATTRS];

    char summary[224];
    char unavailable_reason[192];
} disk_smart_info;

/* Display & label helpers */
const char *disk_smart_status_label(disk_smart_status status);
const char *disk_smart_protocol_label(disk_smart_protocol proto);
const char *disk_smart_ata_attr_name(uint8_t attr_id);
void disk_smart_format_nvme_warnings(uint8_t critical_warning, char *out, size_t cap);

/* Pure classification & parsers (directly unit-testable) */
disk_smart_status disk_smart_classify_health(disk_smart_info *info);
bool disk_smart_parse_nvme_log(const uint8_t *log_512, size_t len, disk_smart_info *out);
bool disk_smart_parse_ata_attributes(const uint8_t *attr_512, size_t attr_len,
                                     const uint8_t *thresh_512, size_t thresh_len,
                                     bool predict_failure,
                                     disk_smart_info *out);

/* Live native Win32 query for \\.\PhysicalDriveN (NVMe Log Page 0x02 + ATA SMART) */
bool disk_smart_query_drive(int disk_index, const char *bus_type, disk_smart_info *out);

#endif
