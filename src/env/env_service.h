#ifndef WINKIT_ENV_SERVICE_H
#define WINKIT_ENV_SERVICE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "env_model.h"

typedef struct env_service env_service;

typedef enum {
    ENV_EVENT_OK = 0,
    ENV_EVENT_WARN,
    ENV_EVENT_ERROR,
} env_event_level;

typedef struct {
    env_event_level level;
    char message[256];
} env_event;

typedef struct {
    bool is_admin;
    bool scan_busy;
    bool loaded;
    bool action_busy;
    size_t queued_actions;
    char active_action_label[160];
    char last_error[256];
    uint64_t generation;
    uint64_t path_saved_gen[2]; /* per-scope revision bumped whenever PATH is written */
    bool has_backup;
    bool session_backup_saved;
    char backup_path[512];
} env_service_status;

env_service *env_service_create(const char *settings_dir);
void env_service_destroy(env_service *svc);

void env_service_get_status(env_service *svc, env_service_status *out);
bool env_service_is_busy(env_service *svc);

/* Async read & mutation requests */
void env_service_request_scan(env_service *svc);
bool env_service_save_path(env_service *svc, env_scope scope, const env_path_list *path_list);
bool env_service_set_var(env_service *svc, env_scope scope, const char *old_name,
                         const char *name, env_reg_type type, const char *raw_value);
bool env_service_delete_var(env_service *svc, env_scope scope, const char *name);
bool env_service_import_snapshot(env_service *svc, const env_snapshot *snap,
                                 bool apply_user, bool apply_system);
bool env_service_request_backup(env_service *svc);

/* Thread-safe snapshot copy & toast event queue */
bool env_service_copy_snapshot(env_service *svc,
                               env_var_list *user_vars,
                               env_var_list *system_vars,
                               env_path_list *user_path,
                               env_path_list *system_path);
bool env_service_pop_event(env_service *svc, env_event *out);

/* Fast synchronous Win32 helpers */
void env_service_expand_string(const char *raw_utf8, char *out, size_t cap);
void env_service_probe_path_entry(env_path_entry *entry);
bool env_service_open_in_explorer(const char *path_utf8);
bool env_service_write_utf8_file(const char *path_utf8, const char *content);
char *env_service_read_utf8_file(const char *path_utf8);

#endif /* WINKIT_ENV_SERVICE_H */
