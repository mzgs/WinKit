#ifndef WINKIT_WINGET_PARSER_H
#define WINKIT_WINGET_PARSER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    WINGET_NAME_MAX = 160,
    WINGET_ID_MAX = 160,
    WINGET_VERSION_MAX = 64,
    WINGET_SOURCE_MAX = 32,
    WINGET_MATCH_MAX = 96,
};

typedef struct {
    char name[WINGET_NAME_MAX];
    char id[WINGET_ID_MAX];
    char version[WINGET_VERSION_MAX];
    char available[WINGET_VERSION_MAX];
    char source[WINGET_SOURCE_MAX];
    char match[WINGET_MATCH_MAX];
    bool explicit_target;
    bool is_pinned;
} winget_package;

typedef struct {
    winget_package *items;
    size_t count;
    size_t capacity;
    bool truncated;
} winget_package_list;

typedef enum {
    WINGET_PARSE_LIST = 0,
    WINGET_PARSE_UPGRADE,
    WINGET_PARSE_SEARCH,
} winget_parse_mode;

void winget_package_list_init(winget_package_list *list);
void winget_package_list_clear(winget_package_list *list);
void winget_package_list_free(winget_package_list *list);
bool winget_package_list_push(winget_package_list *list, const winget_package *pkg);

/* Parse fixed-column UTF-8 output from `winget list`, `winget upgrade`, or `winget search`. */
bool winget_parse_table_output(const char *raw_output, winget_parse_mode mode,
                               winget_package_list *out);

/* Parse fixed-column UTF-8 output from `winget pin list` into pinned package entries. */
bool winget_parse_pin_list_output(const char *raw_output, winget_package_list *out);

/* Mark matching package IDs in `list` as pinned (and others as unpinned). Returns pinned count. */
size_t winget_apply_pins(winget_package_list *list, const winget_package_list *pins);

/* Extract version string from `winget --version` output (e.g. "v1.30.320"). */
bool winget_parse_version_output(const char *raw_output, char *version_out, size_t cap);

/* Validation and safe Windows command-line construction. */
bool winget_is_valid_package_id(const char *id);
bool winget_is_valid_source(const char *source);
bool winget_format_win32_arg(const char *arg, char *out, size_t cap);

bool winget_build_list_cmdline(char *out, size_t cap);
bool winget_build_upgrade_list_cmdline(char *out, size_t cap);
bool winget_build_upgrade_list_source_cmdline(const char *source, char *out, size_t cap);
bool winget_build_search_cmdline(const char *query, const char *source, int count,
                                 char *out, size_t cap);
bool winget_build_install_cmdline(const char *id, const char *source, bool silent,
                                  char *out, size_t cap);
bool winget_build_upgrade_cmdline(const char *id, const char *source, bool silent,
                                  char *out, size_t cap);
bool winget_build_uninstall_cmdline(const char *id, const char *source, bool silent,
                                    char *out, size_t cap);
bool winget_build_pin_list_cmdline(char *out, size_t cap);
bool winget_build_pin_add_cmdline(const char *id, const char *source, bool blocking,
                                  char *out, size_t cap);
bool winget_build_pin_remove_cmdline(const char *id, const char *source,
                                     char *out, size_t cap);

/* Export / import installed package lists (WinGet-compatible JSON + WinKit metadata).
 * Caller must free() string returned by winget_export_packages_json. */
char *winget_export_packages_json(const winget_package_list *list);
bool winget_import_packages_json(const char *json, winget_package_list *out);

/* Serialize / deserialize cached inventory snapshots (caller frees returned JSON string). */
char *winget_inventory_cache_to_json(const winget_package_list *installed,
                                     const winget_package_list *updates,
                                     const char *winget_version,
                                     uint64_t saved_at_epoch);
bool winget_inventory_cache_from_json(const char *json,
                                      winget_package_list *installed_out,
                                      winget_package_list *updates_out,
                                      char *version_out, size_t version_cap,
                                      uint64_t *saved_at_out);

/* Case-insensitive ASCII equality helper for winget IDs and sources. */
bool winget_str_eq_ci(const char *a, const char *b);

#endif
