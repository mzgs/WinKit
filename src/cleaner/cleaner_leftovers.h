#ifndef WINKIT_CLEANER_LEFTOVERS_H
#define WINKIT_CLEANER_LEFTOVERS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    CLEANER_LEFTOVERS_PATH_MAX = 512,
};

typedef enum {
    CLEANER_LEFTOVER_MODE_APPDATA = 0,
    CLEANER_LEFTOVER_MODE_EMPTY_DIRS,
} cleaner_leftover_mode;

typedef struct {
    char display_name[192];
    char publisher[128];
    char install_location[CLEANER_LEFTOVERS_PATH_MAX];
    char folder_hint[128];
} cleaner_installed_app;

typedef struct {
    cleaner_installed_app *items;
    size_t count;
    size_t cap;
} cleaner_installed_app_list;

typedef struct {
    cleaner_leftover_mode mode;
    char name[260];
    char full_path[CLEANER_LEFTOVERS_PATH_MAX];
    char location[64];          /* "Roaming", "Local", or parent folder name for empty dirs */
    uint64_t size_bytes;        /* Recursive bytes (0 for empty dirs) */
    uint64_t file_count;        /* Recursive file count (0 for empty dirs) */
    uint64_t dir_count;         /* Recursive subdirectory count */
    uint64_t modified_ft;       /* Windows FILETIME */
    char modified_display[32];  /* Local "YYYY-MM-DD HH:MM" */
    bool selected;
    bool can_recycle;
} cleaner_leftover_item;

typedef struct {
    cleaner_leftover_mode mode;
    cleaner_leftover_item *items;
    size_t count;
    size_t cap;
    uint64_t total_bytes;
    uint64_t total_files;
    uint64_t scanned_dirs;
    size_t installed_apps_count;
    bool cancelled;
} cleaner_leftovers_result;

typedef struct {
    bool scan_busy;
    bool scan_loaded;
    bool cancel_requested;
    bool cancelled;
    cleaner_leftover_mode mode;
    uint64_t generation;

    char root_path[CLEANER_LEFTOVERS_PATH_MAX];
    char current_path[CLEANER_LEFTOVERS_PATH_MAX];
    uint64_t scanned_dirs;
    size_t found_count;
    uint64_t total_bytes;
    size_t installed_apps_count;
    char error[160];
} cleaner_leftovers_status;

typedef struct cleaner_leftovers_service cleaner_leftovers_service;

/* ---------------- Pure & synchronous helpers (unit-testable) ---------------- */

void cleaner_installed_app_list_init(cleaner_installed_app_list *list);
void cleaner_installed_app_list_free(cleaner_installed_app_list *list);
bool cleaner_installed_app_list_add(cleaner_installed_app_list *list,
                                    const char *display_name,
                                    const char *publisher,
                                    const char *install_location,
                                    const char *folder_hint);

/* Collect installed applications from HKLM/HKCU Uninstall keys, Program Files,
 * Program Files (x86), and %LOCALAPPDATA%\Programs. */
size_t cleaner_leftovers_collect_installed_apps(cleaner_installed_app_list *out);

/* Pure safety classifier: returns true for protected Windows/Microsoft/system/runtime
 * AppData folder names that must NEVER be flagged as leftovers. */
bool cleaner_leftovers_is_protected_appdata_dir(const char *folder_name);

/* Pure fuzzy/case-insensitive matcher: returns true if folder_name matches any installed app's
 * DisplayName, Publisher, InstallLocation segments, or folder hint. */
bool cleaner_leftovers_matches_installed_app(const char *folder_name,
                                             const cleaner_installed_app_list *apps);

void cleaner_leftovers_result_init(cleaner_leftovers_result *res);
void cleaner_leftovers_result_free(cleaner_leftovers_result *res);
bool cleaner_leftovers_result_clone(const cleaner_leftovers_result *src,
                                    cleaner_leftovers_result *dst);

/* Synchronous Orphaned AppData scan over explicit Roaming/Local roots (unit-testable).
 * Either root may be NULL/empty to skip. */
bool cleaner_leftovers_scan_appdata_roots_sync(const char *roaming_dir,
                                               const char *local_dir,
                                               const cleaner_installed_app_list *installed_apps,
                                               bool *cancel_flag,
                                               cleaner_leftovers_result *out);

/* Synchronous Empty Folders scan under root_path (finds topmost completely empty directory
 * trees with 0 files recursively; skips reparse points & protected OS roots). */
bool cleaner_leftovers_scan_empty_dirs_sync(const char *root_path,
                                            bool *cancel_flag,
                                            cleaner_leftovers_result *out);

/* Move selected leftover/empty folders to Windows Recycle Bin and remove recycled entries from res.
 * Returns number of folders successfully moved to Recycle Bin. */
size_t cleaner_leftovers_recycle_selected(cleaner_leftovers_result *res,
                                          uint64_t *freed_bytes_out,
                                          size_t *failed_count_out,
                                          char *last_err, size_t err_cap);

/* ---------------- Async leftovers service ---------------- */

cleaner_leftovers_service *cleaner_leftovers_service_create(void);
void cleaner_leftovers_service_destroy(cleaner_leftovers_service *svc);

bool cleaner_leftovers_service_request_appdata_scan(cleaner_leftovers_service *svc);
bool cleaner_leftovers_service_request_empty_scan(cleaner_leftovers_service *svc,
                                                  const char *root_path);
void cleaner_leftovers_service_cancel(cleaner_leftovers_service *svc);

void cleaner_leftovers_service_get_status(cleaner_leftovers_service *svc,
                                          cleaner_leftovers_status *out);
bool cleaner_leftovers_service_is_busy(cleaner_leftovers_service *svc);
bool cleaner_leftovers_service_copy_result(cleaner_leftovers_service *svc,
                                           cleaner_leftovers_result *out);

#endif
