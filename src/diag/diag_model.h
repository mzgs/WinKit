#ifndef WINKIT_DIAG_MODEL_H
#define WINKIT_DIAG_MODEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    DIAG_MAX_EVENT_XML = 4096,
    DIAG_MAX_DUMP_MODULES = 16,
    DIAG_MAX_DUMP_SCAN_BYTES = 512 * 1024,
    DIAG_MAX_MEMORY_DMP_SCAN_BYTES = 256 * 1024,
};

/* ---------------- BugCheck Catalog ---------------- */

typedef struct {
    uint32_t code;
    const char *name;
    const char *category;
    const char *summary;
    const char *advice;
} diag_bugcheck_desc;

/* Look up a Windows Stop / BugCheck code in the curated catalog (60+ entries).
 * Returns NULL if the code is not in the curated catalog. */
const diag_bugcheck_desc *diag_bugcheck_info(uint32_t code);

/* Return catalog size and entry by index for enumeration/testing. */
size_t diag_bugcheck_catalog_count(void);
const diag_bugcheck_desc *diag_bugcheck_catalog_at(size_t index);

/* Look up a common user-mode NTSTATUS exception code (e.g. 0xC0000005). */
const diag_bugcheck_desc *diag_usermode_exception_info(uint32_t code);

/* ---------------- BSOD / Minidump Model ---------------- */

typedef enum {
    DIAG_CRASH_MINIDUMP = 0,
    DIAG_CRASH_MEMORY_DMP,
    DIAG_CRASH_EVENTLOG_BUGCHECK,
} diag_crash_source;

typedef enum {
    DIAG_DUMP_NONE = 0,
    DIAG_DUMP_PAGEDU64,
    DIAG_DUMP_PAGEDUMP,
    DIAG_DUMP_MDMP,
} diag_dump_format;

typedef struct {
    char id[256];
    diag_crash_source source;
    diag_dump_format dump_format;
    bool is_usermode_dump;

    uint32_t bugcheck_code;
    char bugcheck_hex[16];
    char bugcheck_name[96];
    char bugcheck_category[48];
    char bugcheck_summary[256];
    char bugcheck_advice[384];

    uint64_t param1;
    uint64_t param2;
    uint64_t param3;
    uint64_t param4;

    uint32_t os_major;
    uint32_t os_minor;
    uint32_t os_build;
    uint32_t num_processors;
    char arch[16];

    int64_t timestamp;          /* Unix epoch seconds (UTC), 0 if unknown */
    char time_display[32];      /* "YYYY-MM-DD HH:MM:SS" */

    char probable_driver[64];   /* Most likely driver/module e.g. "nvlddmkm.sys" */
    char modules_list[256];     /* Comma-separated detected drivers/modules */
    char dump_path[512];
    char dump_filename[128];
    uint64_t dump_size_bytes;
    bool dump_exists;
    bool header_parsed;
    bool access_denied;

    char report_id[64];
    char raw_note[256];
} diag_crash_item;

typedef struct {
    diag_crash_item *items;
    size_t count;
    size_t cap;
} diag_crash_list;

void diag_crash_list_init(diag_crash_list *list);
void diag_crash_list_clear(diag_crash_list *list);
void diag_crash_list_free(diag_crash_list *list);
bool diag_crash_list_push(diag_crash_list *list, const diag_crash_item *item);
bool diag_crash_list_copy(diag_crash_list *dst, const diag_crash_list *src);

const char *diag_crash_source_label(diag_crash_source source);
const char *diag_dump_format_label(diag_dump_format fmt);

/* Populate bugcheck_hex, bugcheck_name, bugcheck_category, summary, and advice
 * from bugcheck_code & is_usermode_dump. */
void diag_crash_populate_bugcheck_meta(diag_crash_item *item);

/* Pure binary Windows dump parser (PAGEDU64, PAGEDUMP, and MDMP).
 * Strictly bounds-checked; safe on truncated or malformed input.
 * Returns true if a valid dump header was recognized and parsed. */
bool diag_parse_dump_buffer(const uint8_t *buf, size_t len, diag_crash_item *out);

/* Scan binary dump metadata (ASCII and UTF-16LE) for .sys/.dll/.exe module names,
 * picking the most probable culprit driver into probable_out and listing top
 * modules into modules_out. Returns number of unique modules detected. */
size_t diag_extract_dump_modules(const uint8_t *buf, size_t len,
                                 char *probable_out, size_t probable_cap,
                                 char *modules_out, size_t modules_cap);

/* ---------------- Event Log Model ---------------- */

typedef enum {
    DIAG_LEVEL_ALL = 0,
    DIAG_LEVEL_CRITICAL = 1,
    DIAG_LEVEL_ERROR = 2,
    DIAG_LEVEL_WARNING = 3,
    DIAG_LEVEL_INFO = 4,
} diag_event_level;

typedef enum {
    DIAG_CAT_ALL = 0,
    DIAG_CAT_UNEXPECTED_SHUTDOWN,
    DIAG_CAT_APP_CRASH,
    DIAG_CAT_DISK_NTFS,
    DIAG_CAT_HARDWARE_WHEA,
    DIAG_CAT_DRIVER_SERVICE,
    DIAG_CAT_OTHER,
    DIAG_CAT_COUNT,
} diag_event_category;

typedef struct {
    char id[64];
    uint64_t record_id;
    uint32_t event_id;
    diag_event_level level;
    diag_event_category category;

    int64_t timestamp;          /* Unix epoch seconds (UTC) */
    char time_display[32];      /* "YYYY-MM-DD HH:MM:SS" */

    char channel[32];           /* "System" or "Application" */
    char provider[128];
    char computer[96];
    char summary[320];
    char data_fields[768];
    char raw_xml[DIAG_MAX_EVENT_XML];

    /* Structured fields extracted from well-known events */
    char fault_app[128];
    char fault_module[128];
    char fault_exception[32];
    uint32_t bugcheck_code;
    uint64_t bugcheck_param1;
    uint64_t bugcheck_param2;
    uint64_t bugcheck_param3;
    uint64_t bugcheck_param4;
    char dump_file[512];
    char report_id[64];
} diag_event_item;

typedef struct {
    diag_event_item *items;
    size_t count;
    size_t cap;
} diag_event_list;

void diag_event_list_init(diag_event_list *list);
void diag_event_list_clear(diag_event_list *list);
void diag_event_list_free(diag_event_list *list);
bool diag_event_list_push(diag_event_list *list, const diag_event_item *item);
bool diag_event_list_copy(diag_event_list *dst, const diag_event_list *src);

const char *diag_event_level_label(diag_event_level level);
const char *diag_event_category_label(diag_event_category cat);
const char *diag_event_category_short_label(diag_event_category cat);

/* Classify a Windows Event Log record into a curated diagnostic category. */
diag_event_category diag_classify_event(const char *channel, const char *provider,
                                        uint32_t event_id);

/* Pure XML parser for Windows Event Log XML (from EvtRenderEventXml).
 * Extracts System metadata, structured EventData, category, and human summary. */
bool diag_parse_event_xml(const char *xml, diag_event_item *out);

/* Convert a BugCheck EventID=1001 event into a BSOD crash record.
 * Returns false if ev is not a BugCheck 1001 record. */
bool diag_event_to_bugcheck_crash(const diag_event_item *ev, diag_crash_item *out);

/* ---------------- Summary & Formatting Helpers ---------------- */

typedef struct {
    size_t total_minidumps;
    bool memory_dmp_exists;
    uint64_t memory_dmp_size;
    size_t total_crashes;
    int64_t last_bsod_time;
    char last_bsod_display[32];
    char last_bsod_name[96];

    size_t kp41_count;
    size_t app_crash_count;
    size_t disk_error_count;
    size_t whea_count;
    size_t driver_service_count;

    size_t total_events;
    size_t critical_events;
    size_t error_events;
    size_t warning_events;
} diag_summary;

void diag_compute_summary(const diag_crash_list *crashes,
                          const diag_event_list *events,
                          bool memory_dmp_exists,
                          uint64_t memory_dmp_size,
                          diag_summary *out);

/* Pure timestamp helpers */
int64_t diag_filetime_to_unix(uint64_t filetime);
bool diag_parse_iso8601_utc(const char *iso, int64_t *unix_out, char *display_out, size_t display_cap);
void diag_format_timestamp_utc(int64_t unix_sec, char *out, size_t cap);
void diag_format_timestamp_local(int64_t unix_sec, char *out, size_t cap);

/* Clipboard & Report Export serializers (caller must free() returned heap strings) */
char *diag_format_crash_clipboard(const diag_crash_item *c);
char *diag_format_event_clipboard(const diag_event_item *ev);
char *diag_export_report_json(const diag_summary *summary,
                              const diag_crash_list *crashes,
                              const diag_event_list *events);
char *diag_export_report_markdown(const diag_summary *summary,
                                  const diag_crash_list *crashes,
                                  const diag_event_list *events);

#endif
