#ifndef WINKIT_DISK_BENCH_H
#define WINKIT_DISK_BENCH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    DISK_BENCH_SIZE_64MB = 0,
    DISK_BENCH_SIZE_128MB,
    DISK_BENCH_SIZE_256MB,
    DISK_BENCH_SIZE_COUNT,
};

typedef enum {
    DISK_USB_TEST_QUICK = 0,     /* Quick Spot-Check: tagged 1 MiB blocks up to 256 MiB */
    DISK_USB_TEST_FULL,          /* Full Free-Space Verify: 64 MiB chunks across available free space */
    DISK_USB_TEST_MODE_COUNT,
} disk_usb_test_mode;

typedef enum {
    DISK_USB_VERDICT_NONE = 0,
    DISK_USB_VERDICT_GENUINE,
    DISK_USB_VERDICT_FAKE_OR_FAULTY,
    DISK_USB_VERDICT_CANCELLED,
    DISK_USB_VERDICT_ERROR,
} disk_usb_verdict;

typedef enum {
    DISK_USB_BLOCK_OK = 0,
    DISK_USB_BLOCK_CORRUPTED,
    DISK_USB_BLOCK_WRAPPED,
} disk_usb_block_status;

typedef struct {
    char volume_root[16];        /* e.g. "C:\\" */
    uint64_t test_size_bytes;    /* e.g. 64/128/256 MiB */
} disk_bench_request;

typedef struct {
    bool completed;
    bool cancelled;
    bool unbuffered;
    char volume_root[16];
    uint64_t test_size_bytes;
    double seq_write_mbps;
    double seq_read_mbps;
    double rand4k_read_mbps;
    double rand4k_read_iops;
    double rand4k_write_mbps;
    double rand4k_write_iops;
    double elapsed_seconds;
    char tier_label[48];
    char summary[256];
    char error[256];
} disk_bench_result;

typedef struct {
    char volume_root[16];        /* e.g. "E:\\" */
    disk_usb_test_mode mode;
} disk_usb_test_request;

typedef struct {
    disk_usb_verdict verdict;
    disk_usb_test_mode mode;
    char volume_root[16];
    uint64_t planned_bytes;
    uint64_t written_bytes;
    uint64_t verified_bytes;
    uint64_t corrupted_bytes;
    uint64_t wrapped_bytes;
    bool has_first_bad_offset;
    uint64_t first_bad_offset;
    bool has_wrap_target_offset;
    uint64_t wrap_target_offset;
    double avg_write_mbps;
    double avg_read_mbps;
    double elapsed_seconds;
    char summary[320];
    char error[256];
} disk_usb_test_result;

typedef struct {
    const char *phase;
    float progress;              /* 0.0f .. 1.0f */
    uint64_t bytes_done;
    uint64_t bytes_total;
    double speed_bps;
    double eta_seconds;
} disk_bench_progress;

typedef void (*disk_bench_progress_fn)(const disk_bench_progress *p, void *user);
typedef void (*disk_usb_post_write_hook)(const char *test_dir_utf8, void *user);

/* Pure math, preset & label helpers (unit-testable) */
uint64_t disk_bench_preset_bytes(int preset);
const char *disk_bench_preset_label(int preset);
double disk_bench_calc_mbps(uint64_t bytes, double seconds);
double disk_bench_calc_iops(uint64_t ops, double seconds);
const char *disk_bench_classify_tier(double seq_read_mbps, double rand4k_read_iops);
const char *disk_usb_verdict_label(disk_usb_verdict verdict);

/* Pure tagged block generator & verifier (4096-byte page granularity) */
void disk_usb_fill_tagged_block(uint8_t *buf, size_t len,
                                uint64_t nonce_lo, uint64_t nonce_hi,
                                uint64_t logical_offset);
disk_usb_block_status disk_usb_verify_tagged_block(const uint8_t *buf, size_t len,
                                                   uint64_t nonce_lo, uint64_t nonce_hi,
                                                   uint64_t expected_offset,
                                                   uint64_t *found_offset_out);

/* Quick Disk Speed Benchmark engine (safe on volumes or sandbox dirs; always deletes temp file) */
bool disk_bench_run_volume(const char *volume_root, uint64_t test_size_bytes,
                           const volatile bool *cancel_flag,
                           disk_bench_progress_fn progress_cb, void *progress_user,
                           disk_bench_result *out);
bool disk_bench_run_in_dir(const char *dir_path, uint64_t test_size_bytes,
                           bool enforce_free_margin,
                           const volatile bool *cancel_flag,
                           disk_bench_progress_fn progress_cb, void *progress_user,
                           disk_bench_result *out);

/* Fake USB Capacity Tester (never touches existing user files; always deletes temp folder) */
bool disk_usb_capacity_test_volume(const char *volume_root, disk_usb_test_mode mode,
                                   const volatile bool *cancel_flag,
                                   disk_bench_progress_fn progress_cb, void *progress_user,
                                   disk_usb_test_result *out);
bool disk_usb_capacity_test_bounded(const char *dir_root, uint64_t max_bytes,
                                    disk_usb_test_mode mode,
                                    const volatile bool *cancel_flag,
                                    disk_bench_progress_fn progress_cb, void *progress_user,
                                    disk_usb_test_result *out);
bool disk_usb_capacity_test_bounded_ex(const char *dir_root, uint64_t max_bytes,
                                       disk_usb_test_mode mode,
                                       bool enforce_free_margin,
                                       const volatile bool *cancel_flag,
                                       disk_bench_progress_fn progress_cb, void *progress_user,
                                       disk_usb_post_write_hook post_write_hook, void *hook_user,
                                       disk_usb_test_result *out);

#endif
