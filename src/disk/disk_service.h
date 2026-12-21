#ifndef WINKIT_DISK_SERVICE_H
#define WINKIT_DISK_SERVICE_H

#include "disk_model.h"
#include "disk_virus.h"
#include "disk_smart.h"
#include "disk_bench.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct disk_service disk_service;

typedef struct {
    disk_wipe_scope scope;

    /* Target for DISK_WIPE_SCOPE_ENTIRE_DRIVE */
    int disk_index;
    char expected_model[160];
    char expected_serial[96];
    uint64_t expected_size_bytes;

    /* Target for DISK_WIPE_SCOPE_FREE_SPACE */
    char volume_root[16];          /* e.g. "E:\\" */

    /* Wipe options */
    disk_wipe_method method;
    bool verify_after_wipe;        /* Spot-check written sectors after final pass */
    bool format_after_wipe;        /* Re-initialize & quick-format after entire-drive wipe */
    disk_format_fs format_fs;
    bool format_use_gpt;           /* true = GPT, false = MBR */
    char format_label[DISK_WIPE_LABEL_MAX + 1];
    bool scrub_filenames;          /* Free-space mode: scrub MFT / deleted filenames */
} disk_wipe_request;

typedef struct {
    int disk_index;
    char expected_model[160];
    char expected_serial[96];
    uint64_t expected_size_bytes;
    disk_format_fs format_fs;
    bool format_use_gpt;           /* true = GPT, false = MBR */
    char format_label[DISK_WIPE_LABEL_MAX + 1];
} disk_fix_request;

typedef struct {
    bool is_admin;
    bool scan_busy;
    bool scan_loaded;
    uint64_t generation;

    bool wipe_active;
    bool fix_active;
    bool wipe_cancelling;

    /* USB Virus Cleaner & Defender status */
    bool virus_scan_busy;
    bool virus_clean_busy;
    bool defender_busy;
    bool defender_available;
    uint64_t virus_generation;
    uint64_t defender_generation;

    /* S.M.A.R.T. & NVMe health status */
    bool smart_busy;
    bool smart_loaded;
    uint64_t smart_generation;

    /* Quick Disk Speed Benchmark status */
    bool bench_active;
    bool bench_cancelling;
    char bench_target[16];
    char bench_phase[96];
    float bench_progress;
    double bench_live_mbps;
    uint64_t bench_generation;

    /* Fake USB Capacity Tester status */
    bool usb_test_active;
    bool usb_test_cancelling;
    disk_usb_test_mode usb_test_mode;
    char usb_test_target[16];
    char usb_test_phase[96];
    float usb_test_progress;
    uint64_t usb_test_bytes_done;
    uint64_t usb_test_bytes_total;
    double usb_test_speed_bps;
    double usb_test_eta_seconds;
    uint64_t usb_test_generation;
    disk_wipe_scope wipe_scope;
    disk_wipe_method wipe_method;
    int wipe_disk_index;
    char wipe_target_label[192];
    char wipe_phase[96];
    int pass_current;
    int pass_total;
    uint64_t pass_bytes_done;
    uint64_t pass_bytes_total;
    uint64_t overall_bytes_done;
    uint64_t overall_bytes_total;
    float overall_progress;        /* 0.0f .. 1.0f */
    double speed_bps;
    double eta_seconds;
    double elapsed_seconds;
} disk_service_status;

typedef struct {
    bool is_wipe;                  /* true = wipe finished */
    bool is_fix;                   /* true = fix & restore capacity finished */
    bool is_virus_clean;           /* true = USB virus clean/unhide finished */
    bool is_bench;                 /* true = speed benchmark finished */
    bool is_usb_test;              /* true = USB capacity test finished */
    bool usb_genuine;              /* For is_usb_test: true = genuine capacity verified */
    bool succeeded;
    bool cancelled;
    bool verified;
    bool formatted;
    disk_wipe_scope scope;
    int disk_index;
    char target_label[192];
    char summary[320];
    char error[256];
    double elapsed_seconds;
    uint64_t bytes_overwritten;
    int passes_completed;
} disk_service_event;

/* Lifecycle */
disk_service *disk_service_create(void);
void disk_service_destroy(disk_service *svc);

/* Inventory scan */
void disk_service_request_scan(disk_service *svc);
void disk_service_scan_sync(disk_service *svc);
void disk_service_get_status(disk_service *svc, disk_service_status *out);
bool disk_service_copy_inventory(disk_service *svc, disk_inventory *out);
bool disk_service_is_busy(disk_service *svc);

/* Irreversible Drive Wiper */
bool disk_service_start_wipe(disk_service *svc, const disk_wipe_request *req,
                             char *err, size_t err_cap);
void disk_service_cancel_wipe(disk_service *svc);

/* Fix partitioned / reduced-capacity USB flash & external drives (reset & restore full capacity) */
bool disk_service_start_fix_capacity(disk_service *svc, const disk_fix_request *req,
                                     char *err, size_t err_cap);

/* USB Flash Drive Virus Cleaner & Microsoft Defender Scan */
bool disk_service_request_virus_scan(disk_service *svc, const char *volume_root,
                                     char *err, size_t err_cap);
bool disk_service_copy_virus_report(disk_service *svc, disk_virus_report *out);
bool disk_service_start_virus_clean(disk_service *svc, const disk_virus_report *report,
                                    const bool *selected, size_t count,
                                    char *err, size_t err_cap);
bool disk_service_start_defender_scan(disk_service *svc, const char *volume_root,
                                      char *err, size_t err_cap);
void disk_service_cancel_defender_scan(disk_service *svc);
bool disk_service_copy_defender_result(disk_service *svc, disk_defender_result *out);

/* Safe USB / External eject (runs synchronously or async — safe & quick) */
bool disk_service_eject_disk(disk_service *svc, int disk_index, const char *pnp_instance_id,
                             char *err, size_t err_cap);

/* S.M.A.R.T. & NVMe Health Inspector */
void disk_service_request_smart_scan(disk_service *svc);
size_t disk_service_copy_smart_all(disk_service *svc, disk_smart_info *out, size_t cap);
bool disk_service_copy_smart_for_disk(disk_service *svc, int disk_index, disk_smart_info *out);

/* Quick Disk Speed Benchmark */
bool disk_service_start_benchmark(disk_service *svc, const disk_bench_request *req,
                                  char *err, size_t err_cap);
void disk_service_cancel_benchmark(disk_service *svc);
bool disk_service_copy_bench_result(disk_service *svc, disk_bench_result *out);

/* Fake USB Capacity Tester */
bool disk_service_start_usb_test(disk_service *svc, const disk_usb_test_request *req,
                                 char *err, size_t err_cap);
void disk_service_cancel_usb_test(disk_service *svc);
bool disk_service_copy_usb_test_result(disk_service *svc, disk_usb_test_result *out);

/* Completion event queue */
bool disk_service_pop_event(disk_service *svc, disk_service_event *out);

/* Utility launchers */
bool disk_open_in_explorer(const char *root_path);
bool disk_open_disk_management(void);

/* Direct read-only enumeration and sandbox-safe engine hooks (used by unit tests) */
bool disk_enumerate_all(disk_inventory *out);
bool disk_wipe_test_file(const char *file_path, uint64_t length_bytes, uint32_t sector_size,
                         disk_wipe_method method, bool verify,
                         const volatile bool *cancel_flag,
                         uint64_t *bytes_written_out, bool *verified_out,
                         char *err, size_t err_cap);
bool disk_wipe_free_space_bounded(const char *dir_root, uint64_t max_bytes,
                                  disk_wipe_method method, bool scrub_filenames,
                                  const volatile bool *cancel_flag,
                                  uint64_t *bytes_written_out,
                                  char *err, size_t err_cap);
bool disk_clear_layout_test_file(const char *file_path, uint64_t length_bytes,
                                 uint32_t sector_size, char *err, size_t err_cap);

#endif
