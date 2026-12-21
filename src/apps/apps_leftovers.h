#ifndef WINKIT_APPS_LEFTOVERS_H
#define WINKIT_APPS_LEFTOVERS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    APPS_LEFTOVER_FOLDER = 0,
    APPS_LEFTOVER_REGKEY,
} apps_leftover_kind;

typedef enum {
    APPS_LEFTOVER_HIVE_NONE = 0,
    APPS_LEFTOVER_HIVE_HKCU,
    APPS_LEFTOVER_HIVE_HKLM,
} apps_leftover_reg_hive;

enum {
    APPS_LEFTOVER_PATH_MAX = 520,
    APPS_LEFTOVER_MAX_ITEMS = 128,
};

typedef struct {
    apps_leftover_kind kind;
    apps_leftover_reg_hive reg_hive;
    char path[APPS_LEFTOVER_PATH_MAX];       /* Disk folder path or "HKCU\\Software\\..." display path */
    char reg_subkey[APPS_LEFTOVER_PATH_MAX]; /* Registry subkey under hive (for REGKEY items) */
    char location[64];                       /* Display location badge (e.g. "%APPDATA%", "HKCU\\Software") */
    uint64_t size_bytes;                     /* Folder size in bytes (0 for registry keys) */
    uint32_t item_count;                     /* Number of files inside folder or subkeys/values in key */
    bool selected;
    bool removed;
} apps_leftover_item;

typedef struct {
    apps_leftover_item *items;
    size_t count;
    size_t capacity;
    uint64_t total_bytes;
} apps_leftover_list;

void apps_leftover_list_init(apps_leftover_list *list);
void apps_leftover_list_clear(apps_leftover_list *list);
void apps_leftover_list_free(apps_leftover_list *list);
bool apps_leftover_list_push(apps_leftover_list *list, const apps_leftover_item *item);

/* Strict safety guards preventing OS, Microsoft, WinKit, or generic paths/keys from matching or deletion. */
bool apps_leftover_is_safe_token(const char *token);
bool apps_leftover_is_safe_path(const char *full_path);
bool apps_leftover_is_safe_regkey(apps_leftover_reg_hive hive, const char *subkey);

/* Pure/targeted scanners (safe for unit testing against temporary directories). */
size_t apps_leftover_scan_dir_root(const char *root_dir,
                                   const char *location_label,
                                   const char *app_name,
                                   const char *pkg_id,
                                   apps_leftover_list *out);

size_t apps_leftover_scan_reg_root(apps_leftover_reg_hive hive,
                                   const char *base_subkey,
                                   const char *location_label,
                                   const char *app_name,
                                   const char *pkg_id,
                                   apps_leftover_list *out);

/* Full read-only leftover scan across AppData, LocalAppData, ProgramData, Program Files, and Registry. */
size_t apps_leftover_scan_all(const char *app_name, const char *pkg_id, apps_leftover_list *out);

/* Safe removal & reveal helpers (re-validates safety guards before touching disk or Registry). */
bool apps_leftover_remove_folder(const char *full_path, char *err_out, size_t err_cap);
bool apps_leftover_remove_regkey(apps_leftover_reg_hive hive, const char *subkey,
                                 char *err_out, size_t err_cap);
bool apps_leftover_reveal_in_explorer(const char *full_path);

/* Lightweight async scanner so UI frame callbacks remain responsive. */
typedef struct apps_leftover_scanner apps_leftover_scanner;
typedef void (*apps_leftover_wakeup_fn)(void *user);

typedef struct {
    bool busy;
    bool removing;
    bool scan_done;
    uint64_t generation;
    char target_name[160];
    char target_id[160];
    size_t item_count;
    uint64_t total_bytes;
    bool has_remove_event;
} apps_leftover_scanner_status;

apps_leftover_scanner *apps_leftover_scanner_create(void);
void apps_leftover_scanner_destroy(apps_leftover_scanner *sc);
void apps_leftover_scanner_set_wakeup(apps_leftover_scanner *sc,
                                      apps_leftover_wakeup_fn fn, void *user);
void apps_leftover_scanner_start_scan(apps_leftover_scanner *sc,
                                      const char *app_name, const char *pkg_id);
bool apps_leftover_scanner_start_remove(apps_leftover_scanner *sc,
                                        const apps_leftover_item *items, size_t count);
void apps_leftover_scanner_get_status(apps_leftover_scanner *sc,
                                      apps_leftover_scanner_status *out);
bool apps_leftover_scanner_is_busy(apps_leftover_scanner *sc);
bool apps_leftover_scanner_copy_results(apps_leftover_scanner *sc, apps_leftover_list *dst);
bool apps_leftover_scanner_pop_remove_event(apps_leftover_scanner *sc,
                                            size_t *ok_out, size_t *fail_out,
                                            uint64_t *bytes_out,
                                            char *err_out, size_t err_cap);

#endif
