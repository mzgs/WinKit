#ifndef WINKIT_CTXMENU_MODEL_H
#define WINKIT_CTXMENU_MODEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---------------- Common Enums ---------------- */

typedef enum {
    CTXMENU_HIVE_HKCU = 0,
    CTXMENU_HIVE_HKLM = 1,
} ctxmenu_hive;

typedef enum {
    CTXMENU_TARGET_FILES = 0,         /* * */
    CTXMENU_TARGET_ALL_FS,            /* AllFilesystemObjects */
    CTXMENU_TARGET_FOLDER,            /* Directory */
    CTXMENU_TARGET_FOLDER_BG,         /* Directory\Background */
    CTXMENU_TARGET_DESKTOP_BG,        /* DesktopBackground */
    CTXMENU_TARGET_DRIVE,             /* Drive */
    CTXMENU_TARGET_VIRTUAL_FOLDER,    /* Folder */
    CTXMENU_TARGET_SHORTCUT,          /* lnkfile */
    CTXMENU_TARGET_COUNT,
} ctxmenu_target;

typedef enum {
    CTXMENU_EXT_CLASSIC_COM = 0,      /* shellex\ContextMenuHandlers */
    CTXMENU_EXT_WIN11_PACKAGED,       /* MSIX / Sparse FileExplorerContextMenus */
    CTXMENU_EXT_BLOCKED_ONLY,         /* Listed in Shell Extensions\Blocked without active registration */
} ctxmenu_ext_kind;

enum {
    CTXMENU_MAX_SUBITEMS = 16,
};

/* ---------------- Shell Verbs (shell\) ---------------- */

typedef struct {
    char id[384];
    char key_name[192];
    char display_name[192];
    char raw_label[256];
    char command[1024];
    char delegate_clsid[64];
    char icon_path[512];
    char target_path[512];
    char publisher[160];
    char description[256];
    char position[32];
    char reg_path[384];
    char subkey_path[320];
    ctxmenu_target target;
    ctxmenu_hive hive;
    size_t subitem_count;
    bool enabled;
    bool extended_shift;
    bool programmatic_only;
    bool has_subcommands;
    bool is_local_submenu;
    bool needs_admin;
    bool target_missing;
    bool is_microsoft;
    bool is_protected;
} ctxmenu_verb_item;

typedef struct {
    ctxmenu_verb_item *items;
    size_t count;
    size_t capacity;
} ctxmenu_verb_list;

/* Child entry inside a local cascading submenu (<parent>\shell\<child>) */
typedef struct {
    char id[512];
    char parent_id[384];
    char key_name[192];
    char display_name[192];
    char command[1024];
    char icon_path[512];
    char target_path[512];
    char reg_path[512];
    char subkey_path[448];
    ctxmenu_hive hive;
    bool enabled;
    bool needs_admin;
    bool target_missing;
} ctxmenu_subitem;

typedef struct {
    ctxmenu_subitem *items;
    size_t count;
    size_t capacity;
} ctxmenu_subitem_list;

/* Draft input item for creating a cascading submenu or adding a submenu entry */
typedef struct {
    char label[128];
    char command[1024];
    char icon_path[512];
} ctxmenu_subitem_draft;

/* ---------------- Shell Extensions (COM & Win11 Packaged) ---------------- */

typedef struct {
    char id[96];
    char clsid[64];
    char name[192];
    char key_names[256];
    char dll_path[512];
    char publisher[160];
    char description[256];
    char package_name[256];
    char custom_types[192];
    char reg_locations[768];
    uint32_t targets_mask;
    ctxmenu_ext_kind kind;
    bool enabled;
    bool blocked_hkcu;
    bool blocked_hklm;
    bool disabled_by_dash;
    bool is_hklm_reg;
    bool dll_missing;
    bool is_microsoft;
    bool is_core_shell;
} ctxmenu_ext_item;

typedef struct {
    ctxmenu_ext_item *items;
    size_t count;
    size_t capacity;
} ctxmenu_ext_list;

/* ---------------- Send To Entries ---------------- */

typedef struct {
    char id[320];
    char file_name[260];
    char display_name[192];
    char full_path[512];
    char target_path[512];
    char arguments[256];
    char publisher[160];
    char description[256];
    bool enabled;
    bool is_shortcut;
    bool is_builtin;
    bool target_missing;
} ctxmenu_sendto_item;

typedef struct {
    ctxmenu_sendto_item *items;
    size_t count;
    size_t capacity;
} ctxmenu_sendto_list;

/* ---------------- New Submenu (ShellNew) ---------------- */

typedef struct {
    char id[320];
    char extension[64];
    char prog_id[160];
    char display_name[192];
    char handler_kind[32];
    char detail[512];
    char reg_path[384];
    char parent_subkey[320];
    char key_name[64];
    ctxmenu_hive hive;
    bool enabled;
    bool needs_admin;
    bool is_protected;
} ctxmenu_shellnew_item;

typedef struct {
    ctxmenu_shellnew_item *items;
    size_t count;
    size_t capacity;
} ctxmenu_shellnew_list;

/* ---------------- AppxManifest FileExplorerContextMenus Parser ---------------- */

typedef struct {
    char verb_id[128];
    char clsid[64];
    char item_type[128];
    char dll_rel_path[260];
    char identity_name[160];
    char publisher[160];
} ctxmenu_appx_verb;

/* ---------------- Dynamic List Operations ---------------- */

void ctxmenu_verb_list_init(ctxmenu_verb_list *list);
void ctxmenu_verb_list_free(ctxmenu_verb_list *list);
bool ctxmenu_verb_list_push(ctxmenu_verb_list *list, const ctxmenu_verb_item *item);
bool ctxmenu_verb_list_copy(ctxmenu_verb_list *dst, const ctxmenu_verb_list *src);

void ctxmenu_subitem_list_init(ctxmenu_subitem_list *list);
void ctxmenu_subitem_list_free(ctxmenu_subitem_list *list);
bool ctxmenu_subitem_list_push(ctxmenu_subitem_list *list, const ctxmenu_subitem *item);
bool ctxmenu_subitem_list_copy(ctxmenu_subitem_list *dst, const ctxmenu_subitem_list *src);

void ctxmenu_ext_list_init(ctxmenu_ext_list *list);
void ctxmenu_ext_list_free(ctxmenu_ext_list *list);
bool ctxmenu_ext_list_push(ctxmenu_ext_list *list, const ctxmenu_ext_item *item);
bool ctxmenu_ext_list_copy(ctxmenu_ext_list *dst, const ctxmenu_ext_list *src);

void ctxmenu_sendto_list_init(ctxmenu_sendto_list *list);
void ctxmenu_sendto_list_free(ctxmenu_sendto_list *list);
bool ctxmenu_sendto_list_push(ctxmenu_sendto_list *list, const ctxmenu_sendto_item *item);
bool ctxmenu_sendto_list_copy(ctxmenu_sendto_list *dst, const ctxmenu_sendto_list *src);

void ctxmenu_shellnew_list_init(ctxmenu_shellnew_list *list);
void ctxmenu_shellnew_list_free(ctxmenu_shellnew_list *list);
bool ctxmenu_shellnew_list_push(ctxmenu_shellnew_list *list, const ctxmenu_shellnew_item *item);
bool ctxmenu_shellnew_list_copy(ctxmenu_shellnew_list *dst, const ctxmenu_shellnew_list *src);

/* ---------------- Labels & Formatting Helpers ---------------- */

const char *ctxmenu_target_label(ctxmenu_target target);
const char *ctxmenu_target_short_label(ctxmenu_target target);
const char *ctxmenu_target_reg_prefix(ctxmenu_target target);
const char *ctxmenu_target_default_arg(ctxmenu_target target);
const char *ctxmenu_hive_label(ctxmenu_hive hive);
const char *ctxmenu_ext_kind_label(ctxmenu_ext_kind kind);

/* Format a target bitmask (plus optional extra types string) into a compact label. */
void ctxmenu_format_targets_mask(uint32_t mask, const char *custom_types, char *out, size_t cap);

/* Strip Windows '&' menu mnemonics ("Open &With" -> "Open With", "A && B" -> "A & B"). */
void ctxmenu_strip_mnemonic(const char *src, char *out, size_t cap);

/* Normalize a GUID/CLSID string into canonical uppercase "{XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX}".
 * Handles optional leading '-' disable prefix and optional braces. Returns false if invalid. */
bool ctxmenu_normalize_clsid(const char *raw, char *out, size_t cap, bool *was_dashed_out);

/* Look up friendly metadata for well-known Windows & popular third-party shell extension CLSIDs. */
bool ctxmenu_lookup_known_clsid(const char *clsid, const char **name_out,
                                const char **publisher_out, const char **desc_out,
                                bool *core_shell_out);

/* Safety guards & input validators */
bool ctxmenu_is_protected_verb(const char *verb_key);
bool ctxmenu_is_protected_shellnew_ext(const char *ext);
bool ctxmenu_is_builtin_sendto(const char *file_name);
bool ctxmenu_is_disabled_shellnew_key(const char *subkey_name);
bool ctxmenu_sanitize_key_name(const char *label, char *out, size_t cap);
bool ctxmenu_format_subitem_key(size_t one_based_index, const char *label, char *out, size_t cap);
bool ctxmenu_normalize_extension(const char *raw, char *out, size_t cap);

/* Command-line & publisher helpers */
bool ctxmenu_extract_exe_path(const char *command, char *out, size_t cap);
bool ctxmenu_build_command_line(const char *exe_path, const char *args, char *out, size_t cap);
bool ctxmenu_is_microsoft_publisher(const char *publisher, const char *path_or_pkg);

/* Parse Windows 11 AppxManifest.xml for windows.fileExplorerContextMenus verbs & COM class DLLs. */
size_t ctxmenu_parse_appx_context_menus(const char *xml, ctxmenu_appx_verb *out, size_t cap);

/* Map an Appx ItemType string (e.g. "Directory\\Background", "*") to a target bit, or 0 if custom. */
uint32_t ctxmenu_target_bit_from_type(const char *item_type);

/* Export full Context Menu snapshot as formatted JSON (caller frees returned string). */
char *ctxmenu_export_snapshot_json(bool classic_menu_enabled,
                                   const ctxmenu_verb_list *verbs,
                                   const ctxmenu_subitem_list *subitems,
                                   const ctxmenu_ext_list *exts,
                                   const ctxmenu_sendto_list *sendto,
                                   const ctxmenu_shellnew_list *shellnew);

#endif
