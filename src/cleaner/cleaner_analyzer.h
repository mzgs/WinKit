#ifndef WINKIT_CLEANER_ANALYZER_H
#define WINKIT_CLEANER_ANALYZER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    CLEANER_ANALYZER_PATH_MAX = 512,
    CLEANER_ANALYZER_TOP_FILES = 32,
    CLEANER_ANALYZER_MAX_NODES = 400000,
    CLEANER_ANALYZER_MAX_DRIVES = 26,
    CLEANER_ANALYZER_MAX_BREADCRUMBS = 64,
};

typedef struct {
    char root[8];         /* e.g. "C:\\" */
    char label[64];       /* e.g. "Windows (C:)" */
    uint64_t total_bytes;
    uint64_t free_bytes;
    uint64_t used_bytes;
} cleaner_drive_info;

typedef struct {
    int parent;           /* -1 for root */
    int first_child;      /* -1 if none */
    int next_sibling;     /* -1 if last */
    uint32_t name_off;    /* byte offset into cleaner_disk_tree.names */
    uint64_t size_bytes;  /* recursive bytes (direct files + subdirs) */
    uint64_t file_count;  /* recursive file count */
    uint64_t dir_count;   /* recursive subdirectory count */
    uint64_t direct_bytes;
    uint64_t direct_files;
    bool access_denied;
    bool deleted;         /* set when recycled from UI without full rescan */
} cleaner_disk_node;

typedef struct {
    char path[CLEANER_ANALYZER_PATH_MAX];
    char name[256];
    uint64_t size_bytes;
} cleaner_large_file;

typedef struct {
    char root_path[CLEANER_ANALYZER_PATH_MAX];
    cleaner_disk_node *nodes;
    size_t node_count;
    size_t node_cap;

    char *names;
    size_t names_len;
    size_t names_cap;

    cleaner_large_file top_files[CLEANER_ANALYZER_TOP_FILES];
    size_t top_file_count;

    uint64_t total_bytes;
    uint64_t total_files;
    uint64_t total_dirs;
    uint64_t denied_dirs;
    bool cancelled;
    bool truncated;
} cleaner_disk_tree;

typedef struct {
    char name[260];
    char full_path[CLEANER_ANALYZER_PATH_MAX];
    int tree_node_index;  /* >= 0 for directories in scanned tree, -1 for direct files */
    uint64_t size_bytes;
    uint64_t file_count;
    uint64_t dir_count;
    float share_percent;  /* 0..100 share of parent folder total */
    bool is_dir;
    bool access_denied;
    bool can_recycle;
} cleaner_analyzer_entry;

typedef struct {
    cleaner_analyzer_entry *items;
    size_t count;
    size_t cap;
} cleaner_analyzer_entry_list;

typedef struct {
    bool valid;
    int node_index;
    int parent_index;
    char full_path[CLEANER_ANALYZER_PATH_MAX];
    char name[260];
    uint64_t size_bytes;
    uint64_t file_count;
    uint64_t dir_count;
    uint64_t direct_bytes;
    uint64_t direct_files;
    bool access_denied;
} cleaner_analyzer_node_info;

typedef struct {
    char labels[CLEANER_ANALYZER_MAX_BREADCRUMBS][128];
    int node_indices[CLEANER_ANALYZER_MAX_BREADCRUMBS];
    size_t count;
} cleaner_analyzer_breadcrumbs;

typedef struct {
    bool scan_busy;
    bool scan_loaded;
    bool cancel_requested;
    bool cancelled;
    bool truncated;
    uint64_t generation;
    char root_path[CLEANER_ANALYZER_PATH_MAX];
    char current_scan_path[CLEANER_ANALYZER_PATH_MAX];
    uint64_t scanned_bytes;
    uint64_t scanned_files;
    uint64_t scanned_dirs;
    uint64_t denied_dirs;
    char error[160];
} cleaner_analyzer_status;

typedef struct cleaner_analyzer_service cleaner_analyzer_service;

/* ---------------- Pure & synchronous helpers (unit-testable) ---------------- */

void cleaner_disk_tree_init(cleaner_disk_tree *tree);
void cleaner_disk_tree_free(cleaner_disk_tree *tree);

void cleaner_analyzer_entry_list_init(cleaner_analyzer_entry_list *list);
void cleaner_analyzer_entry_list_free(cleaner_analyzer_entry_list *list);

/* Safety guard for sending a file/folder to the Recycle Bin from Disk Analyzer.
 * Blocks drive roots, Windows OS trees, Program Files roots, and user profile roots,
 * while permitting specific user files/subfolders inside Downloads/Videos/etc. */
bool cleaner_is_safe_recycle_path(const char *path);

/* Enumerate fixed local drives with free/used space. */
size_t cleaner_enumerate_drives(cleaner_drive_info *out, size_t cap);

/* Resolve common quick-access folders:
 * 0=User Profile, 1=Downloads, 2=AppData, 3=Program Files,
 * 4=Documents, 5=Pictures, 6=Desktop. */
bool cleaner_get_quick_folder(int kind, char *label_out, size_t label_cap,
                              char *path_out, size_t path_cap);

/* Build the full path of node_idx inside tree. */
bool cleaner_disk_tree_build_path(const cleaner_disk_tree *tree, int node_idx,
                                  char *out, size_t cap);

/* Synchronous scan of root_path into out (skips reparse points/junctions). */
bool cleaner_analyzer_scan_sync(const char *root_path, bool *cancel_flag,
                                cleaner_disk_tree *out);

/* List child directories from tree plus direct files on disk for node_idx. */
bool cleaner_disk_tree_list_children(const cleaner_disk_tree *tree, int node_idx,
                                     cleaner_analyzer_entry_list *entries_out,
                                     cleaner_analyzer_node_info *node_info_out);

/* ---------------- Async analyzer service ---------------- */

cleaner_analyzer_service *cleaner_analyzer_service_create(void);
void cleaner_analyzer_service_destroy(cleaner_analyzer_service *svc);

bool cleaner_analyzer_service_request_scan(cleaner_analyzer_service *svc, const char *root_path);
void cleaner_analyzer_service_cancel(cleaner_analyzer_service *svc);

void cleaner_analyzer_service_get_status(cleaner_analyzer_service *svc,
                                         cleaner_analyzer_status *out);
bool cleaner_analyzer_service_is_busy(cleaner_analyzer_service *svc);

/* Thread-safe queries into the latest completed tree. */
bool cleaner_analyzer_service_copy_children(cleaner_analyzer_service *svc, int node_idx,
                                            cleaner_analyzer_entry_list *entries_out,
                                            cleaner_analyzer_node_info *node_info_out);
bool cleaner_analyzer_service_get_breadcrumbs(cleaner_analyzer_service *svc, int node_idx,
                                              cleaner_analyzer_breadcrumbs *out);
size_t cleaner_analyzer_service_copy_top_files(cleaner_analyzer_service *svc,
                                               cleaner_large_file *out, size_t cap);
int cleaner_analyzer_service_find_path(cleaner_analyzer_service *svc, const char *path);

/* Send a file or directory to the Windows Recycle Bin (FOF_ALLOWUNDO) and
 * deduct its size from the cached tree immediately. */
bool cleaner_analyzer_service_recycle(cleaner_analyzer_service *svc,
                                      const char *full_path,
                                      int tree_node_index,
                                      int parent_node_index,
                                      uint64_t known_size_bytes,
                                      char *err_out, size_t err_cap);

/* Move a single file or directory to the Windows Recycle Bin (FOF_ALLOWUNDO).
 * Enforces cleaner_is_safe_recycle_path() before touching the filesystem. */
bool cleaner_send_to_recycle_bin(const char *full_path, char *err_out, size_t err_cap);

/* Reveal a file or folder in Windows Explorer (selects files, opens folders). */
bool cleaner_analyzer_reveal_in_explorer(const char *path, bool is_dir);

#endif
