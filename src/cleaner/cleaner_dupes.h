#ifndef WINKIT_CLEANER_DUPES_H
#define WINKIT_CLEANER_DUPES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    CLEANER_DUPES_PATH_MAX = 512,
    CLEANER_DUPES_EXT_MAX = 256,
    CLEANER_DUPES_MAX_CANDIDATES = 500000,
};

typedef enum {
    CLEANER_DUPES_STAGE_IDLE = 0,
    CLEANER_DUPES_STAGE_WALKING,       /* Stage 1: walk tree & group by file size */
    CLEANER_DUPES_STAGE_PARTIAL_HASH,  /* Stage 2: 4 KiB head + 4 KiB tail SHA-256 */
    CLEANER_DUPES_STAGE_FULL_HASH,     /* Stage 3: full SHA-256 verification */
    CLEANER_DUPES_STAGE_DONE,
} cleaner_dupes_stage;

typedef enum {
    CLEANER_DUPES_KEEP_OLDEST = 0,
    CLEANER_DUPES_KEEP_NEWEST,
    CLEANER_DUPES_KEEP_SHORTEST_PATH,
    CLEANER_DUPES_CLEAR_SELECTION,
} cleaner_dupes_preset;

typedef struct {
    char root_path[CLEANER_DUPES_PATH_MAX];
    uint64_t min_size_bytes; /* 0 = Any non-empty file (>= 1 B) */
    char extensions[CLEANER_DUPES_EXT_MAX]; /* Optional comma/semicolon list e.g. ".jpg,.png" */
} cleaner_dupes_options;

typedef struct {
    char path[CLEANER_DUPES_PATH_MAX];
    char name[260];
    uint64_t size_bytes;
    uint64_t modified_ft;         /* Windows FILETIME (100ns ticks since 1601-01-01) */
    char modified_display[32];    /* Local "YYYY-MM-DD HH:MM" */
    bool selected;
    bool can_recycle;
} cleaner_dupe_file;

typedef struct {
    uint64_t file_size;
    uint64_t wasted_bytes;        /* file_size * (file_count - 1) */
    char sha256[65];              /* Lowercase 64-hex SHA-256 digest */
    size_t first_file;            /* Offset into cleaner_dupes_result.files */
    size_t file_count;
    bool expanded;
} cleaner_dupe_group;

typedef struct {
    cleaner_dupe_group *groups;
    size_t group_count;
    cleaner_dupe_file *files;
    size_t file_count;

    uint64_t total_scanned_files;
    uint64_t size_candidates;     /* Files sharing size with >= 1 other file (Stage 1) */
    uint64_t partial_candidates;  /* Files matching 4 KiB head+tail hash (Stage 2) */
    uint64_t total_wasted_bytes;
    bool cancelled;
    bool truncated;
} cleaner_dupes_result;

typedef struct {
    bool scan_busy;
    bool scan_loaded;
    bool cancel_requested;
    bool cancelled;
    bool truncated;
    cleaner_dupes_stage stage;
    float progress;               /* 0..1 (indeterminate during Stage 1) */
    uint64_t generation;

    char root_path[CLEANER_DUPES_PATH_MAX];
    char current_path[CLEANER_DUPES_PATH_MAX];
    uint64_t files_walked;
    uint64_t stage_done;
    uint64_t stage_total;

    size_t group_count;
    size_t duplicate_file_count;
    uint64_t total_wasted_bytes;
    char error[160];
} cleaner_dupes_status;

typedef struct cleaner_dupes_service cleaner_dupes_service;

/* ---------------- Pure & synchronous helpers (unit-testable) ---------------- */

void cleaner_dupes_result_init(cleaner_dupes_result *res);
void cleaner_dupes_result_free(cleaner_dupes_result *res);
bool cleaner_dupes_result_clone(const cleaner_dupes_result *src, cleaner_dupes_result *dst);

/* Returns true if full_dir_path is a protected OS/system directory skipped during duplicate scan. */
bool cleaner_dupes_is_skipped_dir(const char *full_dir_path);

/* Returns true if filename matches an optional comma/semicolon-separated extension filter. */
bool cleaner_dupes_matches_extensions(const char *filename, const char *ext_filter);

/* Synchronous 3-stage duplicate scan (Size -> Head+Tail 4 KiB Hash -> Full SHA-256). */
bool cleaner_dupes_scan_sync(const cleaner_dupes_options *opts, bool *cancel_flag,
                             cleaner_dupes_result *out);

/* Smart auto-selection presets.
 * ALWAYS leaves at least 1 copy unchecked in every duplicate group. */
void cleaner_dupes_apply_preset(cleaner_dupes_result *res, cleaner_dupes_preset preset);

/* Count selected duplicate files, their total size, and how many groups have ALL copies selected. */
void cleaner_dupes_count_selection(const cleaner_dupes_result *res,
                                   size_t *sel_files_out,
                                   uint64_t *sel_bytes_out,
                                   size_t *fully_selected_groups_out);

/* Move selected duplicate files to Windows Recycle Bin and prune deleted items from res.
 * Returns number of files successfully moved to Recycle Bin. */
size_t cleaner_dupes_recycle_selected(cleaner_dupes_result *res,
                                      uint64_t *freed_bytes_out,
                                      size_t *failed_count_out,
                                      char *last_err, size_t err_cap);

const char *cleaner_dupes_stage_label(cleaner_dupes_stage stage);

/* ---------------- Async duplicate finder service ---------------- */

cleaner_dupes_service *cleaner_dupes_service_create(void);
void cleaner_dupes_service_destroy(cleaner_dupes_service *svc);

bool cleaner_dupes_service_request_scan(cleaner_dupes_service *svc,
                                        const cleaner_dupes_options *opts);
void cleaner_dupes_service_cancel(cleaner_dupes_service *svc);

void cleaner_dupes_service_get_status(cleaner_dupes_service *svc, cleaner_dupes_status *out);
bool cleaner_dupes_service_is_busy(cleaner_dupes_service *svc);
bool cleaner_dupes_service_copy_result(cleaner_dupes_service *svc, cleaner_dupes_result *out);

#endif
