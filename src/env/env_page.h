#ifndef WINKIT_ENV_PAGE_H
#define WINKIT_ENV_PAGE_H

#include <cui/cui.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "app_chrome.h"
#include "env_service.h"

typedef enum {
    ENV_TAB_PATH = 0,
    ENV_TAB_USER,
    ENV_TAB_SYSTEM,
    ENV_TAB_COUNT,
} env_tab;

typedef struct {
    env_service *service;
    bool screenshot_mode;
    bool initial_scan_started;

    int active_tab;
    int path_scope; /* 0 = User PATH, 1 = System PATH */

    /* Filters & sorting */
    char path_filter[128];
    int path_issue_filter; /* 0 = All, 1 = Issues, 2 = Missing, 3 = Duplicates */

    char user_filter[128];
    int user_type_filter; /* 0 = All, 1 = REG_SZ, 2 = REG_EXPAND_SZ */
    cui_table_sort user_sort;

    char system_filter[128];
    int system_type_filter; /* 0 = All, 1 = REG_SZ, 2 = REG_EXPAND_SZ */
    cui_table_sort system_sort;

    bool focus_search_pending;

    /* Synced snapshot from env_service */
    env_service_status status;
    uint64_t synced_gen;
    uint64_t synced_path_saved_gen[2];

    env_var_list user_vars;
    env_var_list system_vars;
    env_path_list committed_path[2];
    env_path_list staged_path[2];
    bool path_dirty[2];

    /* Add / Edit PATH entry dialog */
    bool path_dlg_open;
    bool path_dlg_editing;
    env_scope path_dlg_scope;
    size_t path_dlg_index;
    char path_dlg_raw[ENV_PATH_ENTRY_MAX];
    char path_dlg_expanded[ENV_PATH_ENTRY_MAX];
    bool path_dlg_exists;
    bool path_dlg_checked;
    char path_dlg_error[192];

    /* Add / Edit Variable dialog */
    bool var_dlg_open;
    bool var_dlg_editing;
    env_scope var_dlg_scope;
    char var_dlg_orig_name[ENV_NAME_MAX];
    char var_dlg_name[ENV_NAME_MAX];
    int var_dlg_type; /* 0 = REG_SZ, 1 = REG_EXPAND_SZ */
    char *var_dlg_value;
    char *var_dlg_expanded;
    size_t var_dlg_value_cap;
    bool var_dlg_is_critical;
    bool var_dlg_critical_ack;
    char var_dlg_error[192];

    /* Critical System Variable Delete Confirmation dialog */
    bool del_critical_open;
    env_scope del_critical_scope;
    char del_critical_name[ENV_NAME_MAX];
    bool del_critical_ack;

    /* Import JSON Preview & Apply dialog */
    bool import_dlg_open;
    char import_file_path[1024];
    env_snapshot import_snap;
    env_import_diff import_diff;
    bool import_include_user;
    bool import_include_system;
    bool import_diff_dirty;
    char import_error[256];

    /* Reusable scratch array for filtered/sorted view indices */
    int *view_indices;
    size_t view_cap;

    /* Sidebar badge cache (dead + duplicate PATH issues) */
    char badge_buf[16];
} env_page_state;

void env_page_init(env_page_state *page, bool screenshot_mode, const char *settings_dir);
void env_page_shutdown(env_page_state *page);

void env_page_draw(env_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow);
void env_page_tick_background(env_page_state *page, cui_ctx *ui, app_chrome *chrome);
void env_page_focus_search(env_page_state *page);
void env_page_trigger_export(env_page_state *page, cui_ctx *ui, app_chrome *chrome);
const char *env_page_sidebar_badge(env_page_state *page);
void env_page_provide_palette_commands(env_page_state *page, app_palette_builder *builder);

#endif /* WINKIT_ENV_PAGE_H */
