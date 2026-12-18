#ifndef WINKIT_COMMON_H
#define WINKIT_COMMON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---------------- Case-insensitive ASCII string helpers ---------------- */

/* Case-insensitive equality (treats NULL as empty string). */
bool winkit_str_eq_ci(const char *a, const char *b);

/* Case-insensitive substring search (empty or NULL needle matches everything). */
bool winkit_str_contains_ci(const char *haystack, const char *needle);

/* Case-insensitive lexicographical compare (treats NULL as empty string). */
int winkit_str_cmp_ci(const char *a, const char *b);

/* Case-insensitive prefix / suffix checks. */
bool winkit_str_starts_with_ci(const char *text, const char *prefix);
bool winkit_str_ends_with_ci(const char *text, const char *suffix);

/* ---------------- Byte size formatting ---------------- */

typedef enum {
    WINKIT_BYTES_DEFAULT = 0,   /* "0 B", "%.1f KB/MB/GB/TB" ("%.0f" when >= 100) */
    WINKIT_BYTES_DASH_ZERO,     /* "—" for 0, "%.1f KB/MB", "%.2f GB/TB" */
    WINKIT_BYTES_EXACT_WHOLE,   /* "0 B", integer exact KB/MB ("512 KB", "32 MB"), "%.1f GB", "%.2f TB" */
    WINKIT_BYTES_DECIMAL_DISK,  /* "—" for 0, base-1000 ("1.00 TB", "512 GB", "500 MB") */
} winkit_bytes_style;

void winkit_format_bytes(uint64_t bytes, winkit_bytes_style style, char *out, size_t cap);

/* Compact sidebar badge size (>= 1 MiB only). Returns false if below 1 MiB. */
bool winkit_format_badge_bytes(uint64_t bytes, char *out, size_t cap);

/* ---------------- Windows System Restore Point helper ---------------- */

typedef void (*winkit_output_cb)(const char *text, size_t len, void *user);
typedef bool (*winkit_cancel_cb)(void *user);

/* Build a validated PowerShell Checkpoint-Computer command line. */
bool winkit_build_restore_point_cmd(const char *description, char *out, size_t cap);

/* Run Checkpoint-Computer hidden with optional output streaming and cancellation.
 * Requires Administrator privileges (checked via app_is_process_elevated()). */
bool winkit_create_restore_point(const char *description,
                                 winkit_output_cb on_output,
                                 winkit_cancel_cb should_cancel,
                                 void *user,
                                 bool *cancelled_out,
                                 int *exit_code_out,
                                 char *err, size_t err_cap);

#endif
