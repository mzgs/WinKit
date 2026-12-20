#ifndef WINKIT_CTXMENU_SERVICE_H
#define WINKIT_CTXMENU_SERVICE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "ctxmenu_model.h"

typedef struct ctxmenu_service ctxmenu_service;

typedef enum {
    CTXMENU_EVENT_OK = 0,
    CTXMENU_EVENT_WARN,
    CTXMENU_EVENT_ERROR,
} ctxmenu_event_level;

typedef struct {
    ctxmenu_event_level level;
    char message[256];
} ctxmenu_event;

typedef struct {
    bool is_admin;
    bool is_windows11;
    bool classic_menu_enabled;
    bool explorer_restart_recommended;

    bool verbs_busy;
    bool verbs_loaded;
    uint64_t verbs_gen;
    char verbs_error[256];

    bool exts_busy;
    bool exts_loaded;
    uint64_t exts_gen;
    char exts_error[256];

    bool sendto_busy;
    bool sendto_loaded;
    uint64_t sendto_gen;
    char sendto_error[256];

    bool shellnew_busy;
    bool shellnew_loaded;
    uint64_t shellnew_gen;
    char shellnew_error[256];

    bool action_busy;
    size_t queued_actions;
    char active_action_label[160];
} ctxmenu_service_status;

ctxmenu_service *ctxmenu_service_create(const char *settings_dir);
void ctxmenu_service_destroy(ctxmenu_service *svc);

void ctxmenu_service_get_status(ctxmenu_service *svc, ctxmenu_service_status *out);
bool ctxmenu_service_is_busy(ctxmenu_service *svc);

/* Async scan triggers */
void ctxmenu_service_request_scan_verbs(ctxmenu_service *svc);
void ctxmenu_service_request_scan_exts(ctxmenu_service *svc);
void ctxmenu_service_request_scan_sendto(ctxmenu_service *svc);
void ctxmenu_service_request_scan_shellnew(ctxmenu_service *svc);
void ctxmenu_service_request_scan_all(ctxmenu_service *svc);

/* Snapshot copy helpers (thread-safe) */
bool ctxmenu_service_copy_verbs(ctxmenu_service *svc, ctxmenu_verb_list *out);
bool ctxmenu_service_copy_subitems(ctxmenu_service *svc, ctxmenu_subitem_list *out);
bool ctxmenu_service_copy_exts(ctxmenu_service *svc, ctxmenu_ext_list *out);
bool ctxmenu_service_copy_sendto(ctxmenu_service *svc, ctxmenu_sendto_list *out);
bool ctxmenu_service_copy_shellnew(ctxmenu_service *svc, ctxmenu_shellnew_list *out);

/* Event queue for UI toasts */
bool ctxmenu_service_pop_event(ctxmenu_service *svc, ctxmenu_event *out);

/* Win11 Classic vs Modern Context Menu style */
bool ctxmenu_service_set_classic_menu(ctxmenu_service *svc, bool enabled);

/* Shell verb mutations */
bool ctxmenu_service_set_verb_enabled(ctxmenu_service *svc, const ctxmenu_verb_item *item, bool enabled);
bool ctxmenu_service_set_verb_extended(ctxmenu_service *svc, const ctxmenu_verb_item *item, bool shift_only);
bool ctxmenu_service_add_verb(ctxmenu_service *svc, ctxmenu_target target, ctxmenu_hive hive,
                              const char *display_name, const char *command,
                              const char *icon_path, const char *position, bool shift_only);
bool ctxmenu_service_add_submenu(ctxmenu_service *svc, ctxmenu_target target, ctxmenu_hive hive,
                                 const char *display_name, const char *icon_path,
                                 const char *position, bool shift_only,
                                 const ctxmenu_subitem_draft *items, size_t item_count);
bool ctxmenu_service_add_subitem(ctxmenu_service *svc, const ctxmenu_verb_item *parent,
                                 const char *label, const char *command, const char *icon_path);
bool ctxmenu_service_set_subitem_enabled(ctxmenu_service *svc, const ctxmenu_subitem *item, bool enabled);
bool ctxmenu_service_delete_subitem(ctxmenu_service *svc, const ctxmenu_subitem *item);
bool ctxmenu_service_delete_verb(ctxmenu_service *svc, const ctxmenu_verb_item *item);

/* Shell extension mutations */
bool ctxmenu_service_set_ext_enabled(ctxmenu_service *svc, const ctxmenu_ext_item *item, bool enabled);

/* Send To mutations */
bool ctxmenu_service_set_sendto_enabled(ctxmenu_service *svc, const ctxmenu_sendto_item *item, bool enabled);
bool ctxmenu_service_add_sendto_shortcut(ctxmenu_service *svc, const char *name,
                                         const char *target_path, const char *arguments);
bool ctxmenu_service_delete_sendto(ctxmenu_service *svc, const ctxmenu_sendto_item *item);

/* New Menu (ShellNew) mutations */
bool ctxmenu_service_set_shellnew_enabled(ctxmenu_service *svc, const ctxmenu_shellnew_item *item, bool enabled);
bool ctxmenu_service_add_shellnew(ctxmenu_service *svc, const char *extension,
                                  const char *friendly_name, ctxmenu_hive hive);
bool ctxmenu_service_delete_shellnew(ctxmenu_service *svc, const ctxmenu_shellnew_item *item);

/* Async Explorer restart */
bool ctxmenu_service_restart_explorer(ctxmenu_service *svc);

/* Async non-blocking native Windows IFileOpenDialog picker (runs on a dedicated STA thread) */
typedef struct ctxmenu_file_picker ctxmenu_file_picker;
ctxmenu_file_picker *ctxmenu_picker_start(const char *title, const char *filter_name,
                                          const char *filter_spec, bool pick_folder,
                                          void *owner_hwnd);
bool ctxmenu_picker_poll(ctxmenu_file_picker *picker, bool *accepted_out,
                         char *path_out, size_t path_cap);
void ctxmenu_picker_release(ctxmenu_file_picker *picker);

/* Non-blocking OS/Shell utilities */
bool ctxmenu_service_reveal_in_explorer(const char *file_path);
bool ctxmenu_service_open_sendto_folder(void);
bool ctxmenu_service_open_in_regedit(const char *reg_path);
bool ctxmenu_service_write_utf8_file(const char *path, const char *content);

#endif
