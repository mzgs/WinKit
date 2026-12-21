#ifndef WINKIT_FILETOOLS_MODEL_H
#define WINKIT_FILETOOLS_MODEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    FILETOOLS_PATH_MAX       = 1024,
    FILETOOLS_LOCK_MAX_FILES = 512,
    FILETOOLS_LOCK_MAX_DEPTH = 6,
};

/* ---------------- File Lock Finder Model ---------------- */

typedef enum {
    FILETOOLS_PROC_UNKNOWN = 0,
    FILETOOLS_PROC_APPLICATION,
    FILETOOLS_PROC_SERVICE,
    FILETOOLS_PROC_EXPLORER,
    FILETOOLS_PROC_CRITICAL,
} filetools_proc_type;

typedef struct {
    uint32_t pid;
    char app_name[256];
    char service_short_name[128];
    char image_path[FILETOOLS_PATH_MAX];
    filetools_proc_type proc_type;
    bool restartable;
    bool is_critical_blocked;
    uint32_t app_status;
} filetools_lock_entry;

typedef struct {
    filetools_lock_entry *items;
    size_t count;
    size_t capacity;
} filetools_lock_list;

void filetools_lock_list_init(filetools_lock_list *list);
void filetools_lock_list_free(filetools_lock_list *list);
bool filetools_lock_list_push(filetools_lock_list *list, const filetools_lock_entry *item);
bool filetools_lock_list_copy(filetools_lock_list *dst, const filetools_lock_list *src);

const char *filetools_proc_type_label(filetools_proc_type type);

/* Strict guard against terminating critical Windows OS processes or WinKit itself. */
bool filetools_is_critical_process(uint32_t pid,
                                   uint32_t self_pid,
                                   const char *app_name,
                                   const char *image_path,
                                   filetools_proc_type proc_type);

/* Strict guard against deleting drive roots, OS roots, user profile roots,
 * or paths with traversal segments. Returns true if the path MUST BE BLOCKED. */
bool filetools_is_protected_path(const char *path, char *reason_out, size_t reason_cap);

#endif
