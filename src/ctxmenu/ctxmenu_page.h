#ifndef WINKIT_CTXMENU_PAGE_H
#define WINKIT_CTXMENU_PAGE_H

#include <cui/cui.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "app_chrome.h"
#include "ctxmenu_service.h"

typedef enum {
    CTXMENU_TAB_VERBS = 0,
    CTXMENU_TAB_EXTS,
    CTXMENU_TAB_SENDTO,
    CTXMENU_TAB_NEWMENU,
    CTXMENU_TAB_COUNT,
} ctxmenu_tab;

typedef enum {
    CTXMENU_INSPECT_NONE = 0,
    CTXMENU_INSPECT_VERB,
    CTXMENU_INSPECT_EXT,
    CTXMENU_INSPECT_SENDTO,
    CTXMENU_INSPECT_SHELLNEW,
} ctxmenu_inspect_kind;

typedef enum {
    CTXMENU_BROWSE_NONE = 0,
    CTXMENU_BROWSE_VERB_EXE,
    CTXMENU_BROWSE_VERB_ICON,
    CTXMENU_BROWSE_SUBITEM_FORM_EXE,
    CTXMENU_BROWSE_ADD_SUBITEM_EXE,
    CTXMENU_BROWSE_SENDTO_FILE,
    CTXMENU_BROWSE_SENDTO_FOLDER,
} ctxmenu_browse_slot;

typedef struct {
    char label[128];
    char exe[512];
    char args[256];
    char icon[512];
} ctxmenu_subitem_form;

typedef struct {
    ctxmenu_service *service;
    bool screenshot_mode;
    bool initial_scan_started;

    int active_tab;

    /* Tab 0: Shell Verbs filters & sort */
    char verbs_filter[128];
    int verbs_status_filter;    /* 0 = All, 1 = Enabled, 2 = Disabled */
    int verbs_target_filter;    /* 0 = All Contexts, 1..7 = specific target */
    bool verbs_third_party_only;
    bool verbs_show_programmatic;
    cui_table_sort verbs_sort;

    /* Tab 1: Shell Extensions filters & sort */
    char exts_filter[128];
    int exts_status_filter;     /* 0 = All, 1 = Active, 2 = Blocked */
    int exts_kind_filter;       /* 0 = All Types, 1 = Classic COM, 2 = Win11 Packaged, 3 = Blocked Policy */
    bool exts_third_party_only;
    cui_table_sort exts_sort;

    /* Tab 2: Send To filters & sort */
    char sendto_filter[128];
    int sendto_status_filter;   /* 0 = All, 1 = Enabled, 2 = Disabled */
    bool sendto_custom_only;
    cui_table_sort sendto_sort;

    /* Tab 3: New Menu (ShellNew) filters & sort */
    char newmenu_filter[128];
    int newmenu_status_filter;  /* 0 = All, 1 = Active, 2 = Disabled */
    cui_table_sort newmenu_sort;

    bool focus_search_pending;

    /* Slide-over detail inspector */
    bool inspector_open;
    ctxmenu_inspect_kind inspect_kind;
    char inspect_id[384];

    /* Add Custom Shell Verb / Cascading Submenu dialog */
    bool add_verb_open;
    int add_verb_mode;          /* 0 = Single Action, 1 = Submenu (Cascading) */
    char add_verb_name[128];
    int add_verb_target;        /* 0..5 -> Files, All FS, Folders, Folder BG, Desktop BG, Drives */
    int add_verb_prev_target;
    char add_verb_exe[512];
    char add_verb_args[256];
    char add_verb_icon[512];
    int add_verb_position;      /* 0 = Default, 1 = Top, 2 = Bottom */
    int add_verb_scope;         /* 0 = Current User (HKCU), 1 = All Users (HKLM) */
    bool add_verb_shift_only;
    ctxmenu_subitem_form add_subitems[CTXMENU_MAX_SUBITEMS];
    int add_subitem_count;
    char add_verb_error[192];

    /* Add Item to Existing Submenu dialog */
    bool add_subitem_open;
    char add_subitem_parent_id[384];
    char add_subitem_label[128];
    char add_subitem_exe[512];
    char add_subitem_args[256];
    char add_subitem_icon[512];
    char add_subitem_error[192];

    /* Add Send To Shortcut dialog */
    bool add_sendto_open;
    char add_sendto_name[128];
    char add_sendto_target[512];
    char add_sendto_args[256];
    char add_sendto_error[192];

    /* Add New File Type (ShellNew) dialog */
    bool add_new_open;
    char add_new_ext[32];
    char add_new_label[128];
    int add_new_scope;          /* 0 = Current User (HKCU), 1 = All Users (HKLM) */
    char add_new_error[192];

    /* Async file/folder picker state */
    ctxmenu_file_picker *picker;
    ctxmenu_browse_slot picker_slot;
    int picker_subitem_idx;

    /* Cached service state & snapshots */
    ctxmenu_service_status status;
    uint64_t synced_verbs_gen;
    uint64_t synced_exts_gen;
    uint64_t synced_sendto_gen;
    uint64_t synced_shellnew_gen;

    ctxmenu_verb_list verbs;
    ctxmenu_subitem_list subitems;
    ctxmenu_ext_list exts;
    ctxmenu_sendto_list sendto;
    ctxmenu_shellnew_list shellnew;

    /* Reusable scratch array for filtered/sorted view indices */
    int *view_indices;
    size_t view_cap;

    /* Sidebar badge cache */
    char badge_buf[16];
} ctxmenu_page_state;

void ctxmenu_page_init(ctxmenu_page_state *page, bool screenshot_mode, const char *settings_dir);
void ctxmenu_page_shutdown(ctxmenu_page_state *page);

void ctxmenu_page_draw(ctxmenu_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow);
void ctxmenu_page_tick_background(ctxmenu_page_state *page, cui_ctx *ui, app_chrome *chrome);
void ctxmenu_page_focus_search(ctxmenu_page_state *page);
void ctxmenu_page_trigger_export(ctxmenu_page_state *page, cui_ctx *ui, app_chrome *chrome);
const char *ctxmenu_page_sidebar_badge(ctxmenu_page_state *page);
void ctxmenu_page_provide_palette_commands(ctxmenu_page_state *page, app_palette_builder *builder);

#endif
