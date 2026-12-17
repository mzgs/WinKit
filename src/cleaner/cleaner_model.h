#ifndef WINKIT_CLEANER_MODEL_H
#define WINKIT_CLEANER_MODEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    CLEANER_CAT_SYSTEM = 0,
    CLEANER_CAT_CACHE,
    CLEANER_CAT_BROWSERS,
    CLEANER_CAT_APPS,
    CLEANER_CAT_COUNT,
} cleaner_category;

typedef enum {
    CLEANER_RISK_SAFE = 0,
    CLEANER_RISK_MODERATE,
} cleaner_risk;

typedef enum {
    CLEANER_KIND_DIRS = 0,
    CLEANER_KIND_RECYCLE_BIN,
    CLEANER_KIND_COMMAND,
} cleaner_target_kind;

enum {
    CLEANER_MAX_TARGETS = 32,
    CLEANER_MAX_PATHS = 6,
    CLEANER_PATH_MAX = 512,
};

typedef struct {
    char id[48];
    char name[96];
    char description[200];
    cleaner_category category;
    cleaner_risk risk;
    cleaner_target_kind kind;
    bool needs_admin;
    bool default_selected;
    bool respect_recent_filter;

    char paths[CLEANER_MAX_PATHS][CLEANER_PATH_MAX];
    size_t path_count;
    char file_pattern[64]; /* Optional filename wildcard (e.g. "thumbcache_*.db") */
    char command[256];     /* For CLEANER_KIND_COMMAND */

    /* Live scan / cleanup telemetry */
    bool scanned;
    bool available;
    uint64_t reclaimable_bytes;
    uint64_t file_count;
    uint64_t last_freed_bytes;
    uint64_t last_deleted_files;
    uint64_t last_skipped_files;
    char status_note[128];
} cleaner_target;

typedef struct {
    bool valid;
    char drive_label[16];
    uint64_t total_bytes;
    uint64_t free_bytes;
    uint64_t used_bytes;
} cleaner_disk_space;

const char *cleaner_category_label(cleaner_category cat);
const char *cleaner_category_icon(cleaner_category cat);
const char *cleaner_risk_label(cleaner_risk risk);

bool cleaner_str_eq_ci(const char *a, const char *b);
bool cleaner_str_contains_ci(const char *text, const char *query);

void cleaner_format_bytes(uint64_t bytes, char *out, size_t cap);
bool cleaner_format_badge_bytes(uint64_t bytes, char *out, size_t cap);

/* Pure path guard: verifies a cleanup path is specific and not a protected OS/user root. */
bool cleaner_is_safe_cleanup_path(const char *path);

/* Simple '*' / '?' case-insensitive filename wildcard match. */
bool cleaner_wildcard_match_ci(const char *pattern, const char *text);

/* Populate the default Windows cleanup target list with resolved paths. */
size_t cleaner_build_default_targets(cleaner_target *out, size_t cap);

#endif
