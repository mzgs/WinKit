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

/* ---------------- Native CNG cryptographic hashing ---------------- */

typedef enum {
    WINKIT_HASH_MD5 = 0,
    WINKIT_HASH_SHA1,
    WINKIT_HASH_SHA256,
    WINKIT_HASH_SHA512,
    WINKIT_HASH_COUNT,
} winkit_hash_alg;

const char *winkit_hash_alg_name(winkit_hash_alg alg);

/* Compute lowercase hex digest of an in-memory buffer via Windows CNG (bcrypt). */
bool winkit_hash_buffer(const void *data, size_t len, winkit_hash_alg alg,
                        char *hex_out, size_t hex_cap);

/* Stream-hash a file (UTF-8 path) with optional cancellation & 0..1 progress callback. */
bool winkit_hash_file(const char *path_utf8, winkit_hash_alg alg,
                      char *hex_out, size_t hex_cap,
                      winkit_cancel_cb should_cancel, void *user,
                      float *progress_out,
                      char *err, size_t err_cap);

/* ---------------- Authenticode digital signature verification ---------------- */

typedef enum {
    WINKIT_SIG_UNKNOWN = 0,
    WINKIT_SIG_SIGNED_VALID,
    WINKIT_SIG_UNSIGNED,
    WINKIT_SIG_INVALID,
    WINKIT_SIG_NOT_FOUND,
} winkit_sig_status;

const char *winkit_sig_status_label(winkit_sig_status status);

/* Verify embedded Authenticode signature or Windows system catalog signature
 * (without network revocation checks so calls stay fast and offline-safe).
 * Writes signer Common Name into signer_out when available. */
winkit_sig_status winkit_verify_file_signature(const char *path_utf8,
                                               char *signer_out, size_t signer_cap);

/* ---------------- System state & ACPI OEM key helpers ---------------- */

/* Detect whether Windows has a pending reboot (CBS, Windows Update, or PendingFileRename). */
bool winkit_is_reboot_pending(char *reason_out, size_t reason_cap);

/* Pure parser for an ACPI MSDM firmware table buffer (unit-testable). */
bool winkit_parse_msdm_table(const uint8_t *buf, size_t len, char *key_out, size_t key_cap);

/* Read embedded OEM Windows product key from motherboard ACPI MSDM table (if present). */
bool winkit_read_oem_product_key(char *key_out, size_t key_cap);

#endif
