#ifndef WINKIT_ENV_MODEL_H
#define WINKIT_ENV_MODEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    ENV_NAME_MAX = 256,
    ENV_PATH_ENTRY_MAX = 1024,
    ENV_PATH_LEGACY_LIMIT = 2047,
    ENV_PATH_HARD_LIMIT = 32767,
};

typedef enum {
    ENV_SCOPE_USER = 0,
    ENV_SCOPE_SYSTEM = 1,
} env_scope;

typedef enum {
    ENV_TYPE_SZ = 0,
    ENV_TYPE_EXPAND_SZ = 1,
} env_reg_type;

/* ---------------- PATH Entries ---------------- */

typedef struct {
    char raw[ENV_PATH_ENTRY_MAX];
    char expanded[ENV_PATH_ENTRY_MAX];
    bool exists;
    bool checked_exists;
    bool is_duplicate;
    bool has_unexpanded_vars;
} env_path_entry;

typedef struct {
    env_path_entry *items;
    size_t count;
    size_t cap;
    env_reg_type reg_type;
    bool present_in_registry;
} env_path_list;

typedef struct {
    size_t total;
    size_t missing_count;
    size_t duplicate_count;
    size_t char_length;
    bool over_legacy_limit;
    bool over_hard_limit;
} env_path_health;

/* ---------------- Environment Variables ---------------- */

typedef struct {
    char name[ENV_NAME_MAX];
    env_scope scope;
    env_reg_type type;
    char *raw_value;
    char *expanded_value;
    bool is_critical;
    bool is_path_var;
} env_var_item;

typedef struct {
    env_var_item *items;
    size_t count;
    size_t cap;
} env_var_list;

/* ---------------- Snapshot & Import Diff ---------------- */

typedef struct {
    env_var_list user_vars;
    env_var_list system_vars;
    char exported_at[64];
} env_snapshot;

typedef enum {
    ENV_DIFF_ADD = 0,
    ENV_DIFF_MODIFY,
    ENV_DIFF_UNCHANGED,
} env_diff_kind;

typedef struct {
    env_scope scope;
    env_diff_kind kind;
    char name[ENV_NAME_MAX];
    env_reg_type old_type;
    env_reg_type new_type;
    char *old_value;
    char *new_value;
    bool is_critical;
} env_import_diff_item;

typedef struct {
    env_import_diff_item *items;
    size_t count;
    size_t cap;
    size_t add_count;
    size_t modify_count;
    size_t unchanged_count;
} env_import_diff;

/* ---------------- Labels & Classification ---------------- */

const char *env_scope_label(env_scope scope);
const char *env_scope_short_label(env_scope scope);
const char *env_reg_type_label(env_reg_type type);
bool env_reg_type_from_label(const char *label, env_reg_type *out);

/* Returns true if `name` is a critical Windows system variable (e.g. SystemRoot,
 * ComSpec, windir, OS, PATHEXT) in ENV_SCOPE_SYSTEM. */
bool env_is_critical_system_var(const char *name);
bool env_is_critical_var(const char *name, env_scope scope);
const char *env_critical_var_reason(const char *name);

/* Validate an environment variable name for Windows Registry storage. */
bool env_validate_var_name(const char *name, char *err, size_t err_cap);

/* Returns true if `value` contains a `%VAR%`-style environment variable reference. */
bool env_value_has_var_ref(const char *value);

/* ---------------- PATH List Operations (Pure) ---------------- */

void env_path_list_init(env_path_list *list);
void env_path_list_free(env_path_list *list);
void env_path_list_clear(env_path_list *list);
bool env_path_list_copy(const env_path_list *src, env_path_list *dst);
bool env_path_list_equals(const env_path_list *a, const env_path_list *b);

/* Normalize a path string for case-insensitive, slash-normalized,
 * trailing-slash-stripped duplicate comparison. */
bool env_path_normalize_key(const char *path, char *out, size_t cap);

/* Split a `;`-delimited PATH string into ordered entries and mark duplicates. */
bool env_path_split(const char *raw_path, env_path_list *out);

/* Join ordered entries into a heap-allocated `;`-delimited string (caller frees). */
char *env_path_join(const env_path_list *list);
size_t env_path_joined_length(const env_path_list *list);

/* Recompute `is_duplicate` across all entries (keeping first occurrence). */
void env_path_list_mark_duplicates(env_path_list *list);

/* Compute total, missing, duplicate, and length health metrics. */
void env_path_compute_health(const env_path_list *list, env_path_health *out);

/* Mutators (all automatically re-mark duplicates). */
bool env_path_list_add(env_path_list *list, const char *raw_path);
bool env_path_list_set(env_path_list *list, size_t idx, const char *raw_path);
bool env_path_list_remove(env_path_list *list, size_t idx);
bool env_path_list_move_up(env_path_list *list, size_t idx);
bool env_path_list_move_down(env_path_list *list, size_t idx);
bool env_path_list_move_top(env_path_list *list, size_t idx);
size_t env_path_list_deduplicate(env_path_list *list);
size_t env_path_list_remove_missing(env_path_list *list);

/* Determine the recommended registry type when saving a PATH list. */
env_reg_type env_path_recommended_reg_type(const env_path_list *list);

/* ---------------- Variable List Operations (Pure) ---------------- */

void env_var_list_init(env_var_list *list);
void env_var_list_free(env_var_list *list);
void env_var_list_clear(env_var_list *list);
bool env_var_list_copy(const env_var_list *src, env_var_list *dst);
bool env_var_list_push(env_var_list *list, env_scope scope, const char *name,
                       env_reg_type type, const char *raw_value,
                       const char *expanded_value);
bool env_var_list_upsert(env_var_list *list, env_scope scope, const char *name,
                         env_reg_type type, const char *raw_value,
                         const char *expanded_value);
bool env_var_list_remove(env_var_list *list, const char *name);
env_var_item *env_var_list_find(env_var_list *list, const char *name);
const env_var_item *env_var_list_find_const(const env_var_list *list, const char *name);

/* ---------------- JSON Snapshot Export / Import ---------------- */

void env_snapshot_init(env_snapshot *snap);
void env_snapshot_free(env_snapshot *snap);

/* Serialize User + System variables to pretty-printed JSON (caller frees). */
char *env_export_snapshot_json(const env_var_list *user_vars,
                               const env_var_list *system_vars);

/* Parse a JSON snapshot created by env_export_snapshot_json(). */
bool env_parse_snapshot_json(const char *json, env_snapshot *out,
                             char *err, size_t err_cap);

/* ---------------- Import Diff Preview ---------------- */

void env_import_diff_init(env_import_diff *diff);
void env_import_diff_free(env_import_diff *diff);
bool env_compute_import_diff(const env_var_list *cur_user,
                             const env_var_list *cur_system,
                             const env_snapshot *imported,
                             bool include_user,
                             bool include_system,
                             env_import_diff *out);

#endif /* WINKIT_ENV_MODEL_H */
