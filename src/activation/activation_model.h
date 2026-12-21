#ifndef WINKIT_ACTIVATION_MODEL_H
#define WINKIT_ACTIVATION_MODEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    ACTIVATION_LICENSE_UNKNOWN = 0,
    ACTIVATION_LICENSE_LICENSED,
    ACTIVATION_LICENSE_UNLICENSED,
    ACTIVATION_LICENSE_OOB_GRACE,
    ACTIVATION_LICENSE_OOT_GRACE,
    ACTIVATION_LICENSE_NON_GENUINE,
    ACTIVATION_LICENSE_NOTIFICATION,
    ACTIVATION_LICENSE_EXTENDED_GRACE,
} activation_license_status;

typedef struct {
    bool queried;
    bool found;
    activation_license_status status;
    char status_text[64];
    char product_name[160];
    char description[192];
    char channel[64];
    char partial_key[16];
    char expiration_text[160];
    char error[160];
    bool has_oem_key;
    char oem_product_key[36];
} activation_status_info;

#define ACTIVATION_MAX_DETAIL_ENTRIES 32

typedef struct {
    char key[96];
    char value[256];
} activation_detail_entry;

typedef struct {
    bool loaded;
    activation_detail_entry entries[ACTIVATION_MAX_DETAIL_ENTRIES];
    size_t count;
    char raw_text[4096];
} activation_details_info;

typedef enum {
    ACTIVATION_SCRIPT_NONE = 0,
    ACTIVATION_SCRIPT_PS1,
    ACTIVATION_SCRIPT_CMD,
    ACTIVATION_SCRIPT_VBS,
    ACTIVATION_SCRIPT_URL,
} activation_script_kind;

#define ACTIVATION_DEFAULT_SCRIPT_INPUT "https://get.activated.win"

/* Human-readable label for a Windows license status enum. */
const char *activation_license_status_label(activation_license_status st);

/* Detect supported script target kind (HTTPS URL or local .ps1, .cmd, .bat, .vbs). */
activation_script_kind activation_detect_script_kind(const char *path);

/* Human-readable label for a script kind (e.g. "PowerShell (.ps1)", "PowerShell URL (HTTPS)"). */
const char *activation_script_kind_label(activation_script_kind kind);

/* Parse output of `cscript //nologo slmgr.vbs /dli` into `out`.
 * Preserves existing expiration_text if already populated. */
bool activation_parse_slmgr_dli(const char *text, activation_status_info *out);

/* Parse output of `cscript //nologo slmgr.vbs /dlv` into `details_out`
 * (key/value rows + cleaned raw text). If `status_out` is non-NULL, also
 * extracts summary license fields while preserving expiration_text. */
bool activation_parse_slmgr_dlv(const char *text,
                                activation_details_info *details_out,
                                activation_status_info *status_out);

/* Parse output of `cscript //nologo slmgr.vbs /xpr` into `out->expiration_text`. */
bool activation_parse_slmgr_xpr(const char *text, activation_status_info *out);

/* Validate and normalize a 25-character Windows product key into
 * uppercase XXXXX-XXXXX-XXXXX-XXXXX-XXXXX form. */
bool activation_validate_product_key(const char *raw, char *normalized_out, size_t cap);

/* Mask a 25-character Windows product key as XXXXX-XXXXX-XXXXX-XXXXX-LAST5
 * for safe on-screen display. Returns false if `raw` is not a valid 25-char key. */
bool activation_mask_product_key(const char *raw, char *masked_out, size_t cap);

/* Validate a local script path or HTTPS script URL (rejects empty strings,
 * non-HTTPS URLs, control/injection chars, and unsupported local extensions)
 * and build the host command line. */
bool activation_build_script_command(const char *script_path,
                                     char *cmd_out, size_t cmd_cap,
                                     char *err_out, size_t err_cap);

/* Build an official `cscript.exe //nologo "<System32>\slmgr.vbs" <args>` command.
 * Rejects shell metacharacters or control characters in `args`. */
bool activation_build_slmgr_command(const char *args,
                                    char *cmd_out, size_t cmd_cap);

/* Decode raw child process output (UTF-16LE, UTF-8, or OEM code page) to UTF-8
 * and normalize bare CR / CRLF line endings. */
size_t activation_decode_process_output(const uint8_t *raw, size_t raw_len,
                                        char *out, size_t out_cap);

#endif
