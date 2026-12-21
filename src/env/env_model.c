#include "env_model.h"
#include "winkit_common.h"
#include <yyjson.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ---------------- Internal String Helpers ---------------- */

static char *dup_str_safe(const char *s) {
    if (!s) s = "";
    size_t len = strlen(s);
    char *copy = malloc(len + 1);
    if (!copy) return NULL;
    memcpy(copy, s, len + 1);
    return copy;
}

static void trim_copy(const char *src, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!src) return;
    const char *start = src;
    while (*start && isspace((unsigned char)*start)) ++start;
    size_t len = strlen(start);
    while (len > 0 && isspace((unsigned char)start[len - 1])) --len;
    if (len >= cap) len = cap - 1;
    memcpy(out, start, len);
    out[len] = '\0';
}

static void format_utc_iso8601(char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    time_t now = time(NULL);
    struct tm tm_utc;
    if (gmtime_s(&tm_utc, &now) == 0) {
        strftime(out, cap, "%Y-%m-%dT%H:%M:%SZ", &tm_utc);
    }
}

/* ---------------- Labels & Classification ---------------- */

const char *env_scope_label(env_scope scope) {
    return scope == ENV_SCOPE_SYSTEM ? "System (HKLM)" : "User (HKCU)";
}

const char *env_scope_short_label(env_scope scope) {
    return scope == ENV_SCOPE_SYSTEM ? "System" : "User";
}

const char *env_reg_type_label(env_reg_type type) {
    return type == ENV_TYPE_EXPAND_SZ ? "REG_EXPAND_SZ" : "REG_SZ";
}

bool env_reg_type_from_label(const char *label, env_reg_type *out) {
    if (!label || !out) return false;
    if (winkit_str_eq_ci(label, "REG_EXPAND_SZ")) {
        *out = ENV_TYPE_EXPAND_SZ;
        return true;
    }
    if (winkit_str_eq_ci(label, "REG_SZ")) {
        *out = ENV_TYPE_SZ;
        return true;
    }
    return false;
}

typedef struct {
    const char *name;
    const char *reason;
} critical_var_info;

static const critical_var_info k_critical_system_vars[] = {
    { "SystemRoot",             "Defines the Windows installation folder. Changing or deleting it can prevent Windows and system apps from starting." },
    { "ComSpec",                "Points to the default command interpreter (cmd.exe). Breaking it stops batch scripts, installers, and shell commands." },
    { "windir",                 "Legacy Windows directory pointer used by countless apps and installers." },
    { "OS",                     "Identifies the Windows NT operating system family to scripts and installers." },
    { "PATHEXT",                "Defines executable file extensions (.EXE, .CMD, .BAT, etc.). Corrupting it breaks running commands without extensions." },
    { "SystemDrive",            "Identifies the drive containing Windows (usually C:). Required by system services and paths." },
    { "ProgramFiles",           "Default installation root for 64-bit applications." },
    { "ProgramFiles(x86)",      "Default installation root for 32-bit applications on 64-bit Windows." },
    { "ProgramData",            "Shared application data directory used by Windows services and installed software." },
    { "PROCESSOR_ARCHITECTURE", "Reports CPU architecture (AMD64/ARM64) to installers and build tools." },
};

bool env_is_critical_system_var(const char *name) {
    if (!name || !name[0]) return false;
    for (size_t i = 0; i < sizeof k_critical_system_vars / sizeof k_critical_system_vars[0]; ++i) {
        if (winkit_str_eq_ci(name, k_critical_system_vars[i].name)) return true;
    }
    return false;
}

bool env_is_critical_var(const char *name, env_scope scope) {
    if (scope != ENV_SCOPE_SYSTEM) return false;
    return env_is_critical_system_var(name);
}

const char *env_critical_var_reason(const char *name) {
    if (!name || !name[0]) return "Modifying critical Windows system variables can break applications or OS startup.";
    for (size_t i = 0; i < sizeof k_critical_system_vars / sizeof k_critical_system_vars[0]; ++i) {
        if (winkit_str_eq_ci(name, k_critical_system_vars[i].name)) {
            return k_critical_system_vars[i].reason;
        }
    }
    return "Modifying critical Windows system variables can break applications or OS startup.";
}

bool env_validate_var_name(const char *name, char *err, size_t err_cap) {
    if (err && err_cap > 0) err[0] = '\0';
    if (!name || !name[0]) {
        if (err && err_cap > 0) snprintf(err, err_cap, "Variable name cannot be empty.");
        return false;
    }
    size_t len = strlen(name);
    if (len >= ENV_NAME_MAX) {
        if (err && err_cap > 0) {
            snprintf(err, err_cap, "Variable name must be shorter than %d characters.", ENV_NAME_MAX);
        }
        return false;
    }
    if (isspace((unsigned char)name[0]) || isspace((unsigned char)name[len - 1])) {
        if (err && err_cap > 0) {
            snprintf(err, err_cap, "Variable name cannot start or end with whitespace.");
        }
        return false;
    }
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)name[i];
        if (c < 0x20 || c == 0x7F) {
            if (err && err_cap > 0) {
                snprintf(err, err_cap, "Variable name cannot contain control characters.");
            }
            return false;
        }
        if (c == '=') {
            if (err && err_cap > 0) {
                snprintf(err, err_cap, "Variable name cannot contain '='.");
            }
            return false;
        }
        if (c == '%' || c == '\\' || c == '/') {
            if (err && err_cap > 0) {
                snprintf(err, err_cap, "Variable name cannot contain '%c'.", (char)c);
            }
            return false;
        }
    }
    return true;
}

bool env_value_has_var_ref(const char *value) {
    if (!value || !value[0]) return false;
    const char *p = value;
    while (*p) {
        if (*p == '%') {
            const char *close = strchr(p + 1, '%');
            if (!close) return false;
            if (close > p + 1) {
                bool valid = true;
                for (const char *q = p + 1; q < close; ++q) {
                    unsigned char c = (unsigned char)*q;
                    if (c < 0x20 || c == '=' || c == ';' || c == '\\' || c == '/') {
                        valid = false;
                        break;
                    }
                }
                if (valid) return true;
            }
            p = close + 1;
        } else {
            ++p;
        }
    }
    return false;
}

/* ---------------- PATH List Operations ---------------- */

void env_path_list_init(env_path_list *list) {
    if (!list) return;
    memset(list, 0, sizeof *list);
    list->reg_type = ENV_TYPE_EXPAND_SZ;
}

void env_path_list_free(env_path_list *list) {
    if (!list) return;
    free(list->items);
    memset(list, 0, sizeof *list);
    list->reg_type = ENV_TYPE_EXPAND_SZ;
}

void env_path_list_clear(env_path_list *list) {
    if (!list) return;
    list->count = 0;
}

static bool env_path_list_reserve(env_path_list *list, size_t needed) {
    if (needed <= list->cap) return true;
    size_t next = list->cap ? list->cap * 2 : 32;
    while (next < needed) next *= 2;
    env_path_entry *grown = realloc(list->items, next * sizeof(env_path_entry));
    if (!grown) return false;
    list->items = grown;
    list->cap = next;
    return true;
}

bool env_path_list_copy(const env_path_list *src, env_path_list *dst) {
    if (!dst) return false;
    env_path_list_clear(dst);
    if (!src) {
        dst->reg_type = ENV_TYPE_EXPAND_SZ;
        dst->present_in_registry = false;
        return true;
    }
    dst->reg_type = src->reg_type;
    dst->present_in_registry = src->present_in_registry;
    if (src->count == 0) return true;
    if (!env_path_list_reserve(dst, src->count)) return false;
    memcpy(dst->items, src->items, src->count * sizeof(env_path_entry));
    dst->count = src->count;
    return true;
}

bool env_path_list_equals(const env_path_list *a, const env_path_list *b) {
    if (a == b) return true;
    if (!a || !b) return false;
    if (a->count != b->count) return false;
    for (size_t i = 0; i < a->count; ++i) {
        if (strcmp(a->items[i].raw, b->items[i].raw) != 0) return false;
    }
    return true;
}

bool env_path_normalize_key(const char *path, char *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = '\0';
    if (!path) return false;

    const char *s = path;
    while (*s && isspace((unsigned char)*s)) ++s;
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) --len;
    if (len >= 2 && s[0] == '"' && s[len - 1] == '"') {
        ++s;
        len -= 2;
        while (len > 0 && isspace((unsigned char)*s)) { ++s; --len; }
        while (len > 0 && isspace((unsigned char)s[len - 1])) --len;
    }
    if (len == 0) return false;

    size_t w = 0;
    bool is_unc = (len >= 2 && (s[0] == '\\' || s[0] == '/') && (s[1] == '\\' || s[1] == '/'));
    size_t start_i = 0;
    if (is_unc) {
        if (cap < 3) return false;
        out[w++] = '\\';
        out[w++] = '\\';
        start_i = 2;
        while (start_i < len && (s[start_i] == '\\' || s[start_i] == '/')) ++start_i;
    }

    for (size_t i = start_i; i < len && w + 1 < cap; ++i) {
        unsigned char c = (unsigned char)s[i];
        char ch = (c == '/') ? '\\' : (char)tolower(c);
        if (ch == '\\' && w > 0 && out[w - 1] == '\\') {
            continue;
        }
        out[w++] = ch;
    }
    out[w] = '\0';

    /* Strip trailing backslashes except for drive roots ("c:\") and UNC prefix ("\\") */
    while (w > 0 && out[w - 1] == '\\') {
        if (w == 3 && isalpha((unsigned char)out[0]) && out[1] == ':' && out[2] == '\\') {
            break;
        }
        if (is_unc && w <= 2) {
            break;
        }
        out[--w] = '\0';
    }

    return w > 0;
}

void env_path_list_mark_duplicates(env_path_list *list) {
    if (!list) return;
    if (list->count == 0) return;

    char (*keys)[ENV_PATH_ENTRY_MAX] = calloc(list->count, sizeof *keys);
    if (!keys) {
        /* Fallback O(n^2) without allocation */
        for (size_t i = 0; i < list->count; ++i) {
            char ki[ENV_PATH_ENTRY_MAX];
            const char *si = list->items[i].expanded[0] ? list->items[i].expanded : list->items[i].raw;
            bool has_ki = env_path_normalize_key(si, ki, sizeof ki);
            bool dup = false;
            if (has_ki) {
                for (size_t j = 0; j < i; ++j) {
                    char kj[ENV_PATH_ENTRY_MAX];
                    const char *sj = list->items[j].expanded[0] ? list->items[j].expanded : list->items[j].raw;
                    if (env_path_normalize_key(sj, kj, sizeof kj) && strcmp(ki, kj) == 0) {
                        dup = true;
                        break;
                    }
                }
            }
            list->items[i].is_duplicate = dup;
        }
        return;
    }

    for (size_t i = 0; i < list->count; ++i) {
        const char *src = list->items[i].expanded[0] ? list->items[i].expanded : list->items[i].raw;
        env_path_normalize_key(src, keys[i], ENV_PATH_ENTRY_MAX);
        bool dup = false;
        if (keys[i][0]) {
            for (size_t j = 0; j < i; ++j) {
                if (keys[j][0] && strcmp(keys[i], keys[j]) == 0) {
                    dup = true;
                    break;
                }
            }
        }
        list->items[i].is_duplicate = dup;
    }
    free(keys);
}

bool env_path_split(const char *raw_path, env_path_list *out) {
    if (!out) return false;
    env_path_list_clear(out);
    if (!raw_path || !raw_path[0]) return true;

    const char *p = raw_path;
    for (;;) {
        const char *semi = strchr(p, ';');
        size_t seg_len = semi ? (size_t)(semi - p) : strlen(p);

        /* Trim leading/trailing whitespace within this segment */
        const char *s = p;
        while (seg_len > 0 && isspace((unsigned char)*s)) {
            ++s;
            --seg_len;
        }
        while (seg_len > 0 && isspace((unsigned char)s[seg_len - 1])) {
            --seg_len;
        }

        if (seg_len > 0) {
            if (!env_path_list_reserve(out, out->count + 1)) return false;
            env_path_entry *e = &out->items[out->count];
            memset(e, 0, sizeof *e);
            if (seg_len >= ENV_PATH_ENTRY_MAX) seg_len = ENV_PATH_ENTRY_MAX - 1;
            memcpy(e->raw, s, seg_len);
            e->raw[seg_len] = '\0';
            e->has_unexpanded_vars = env_value_has_var_ref(e->raw);
            out->count++;
        }

        if (!semi) break;
        p = semi + 1;
    }

    env_path_list_mark_duplicates(out);
    return true;
}

size_t env_path_joined_length(const env_path_list *list) {
    if (!list || list->count == 0) return 0;
    size_t total = 0;
    size_t non_empty = 0;
    for (size_t i = 0; i < list->count; ++i) {
        size_t len = strlen(list->items[i].raw);
        if (len == 0) continue;
        if (non_empty > 0) total += 1; /* ';' separator */
        total += len;
        non_empty++;
    }
    return total;
}

char *env_path_join(const env_path_list *list) {
    size_t total = env_path_joined_length(list);
    char *buf = malloc(total + 1);
    if (!buf) return NULL;
    size_t pos = 0;
    size_t non_empty = 0;
    if (list) {
        for (size_t i = 0; i < list->count; ++i) {
            size_t len = strlen(list->items[i].raw);
            if (len == 0) continue;
            if (non_empty > 0) buf[pos++] = ';';
            memcpy(buf + pos, list->items[i].raw, len);
            pos += len;
            non_empty++;
        }
    }
    buf[pos] = '\0';
    return buf;
}

void env_path_compute_health(const env_path_list *list, env_path_health *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (!list) return;
    out->total = list->count;
    for (size_t i = 0; i < list->count; ++i) {
        if (list->items[i].checked_exists && !list->items[i].exists) {
            out->missing_count++;
        }
        if (list->items[i].is_duplicate) {
            out->duplicate_count++;
        }
    }
    out->char_length = env_path_joined_length(list);
    out->over_legacy_limit = out->char_length > ENV_PATH_LEGACY_LIMIT;
    out->over_hard_limit = out->char_length > ENV_PATH_HARD_LIMIT;
}

bool env_path_list_add(env_path_list *list, const char *raw_path) {
    if (!list || !raw_path) return false;
    char trimmed[ENV_PATH_ENTRY_MAX];
    trim_copy(raw_path, trimmed, sizeof trimmed);
    if (!trimmed[0]) return false;
    if (!env_path_list_reserve(list, list->count + 1)) return false;

    env_path_entry *e = &list->items[list->count];
    memset(e, 0, sizeof *e);
    snprintf(e->raw, sizeof e->raw, "%s", trimmed);
    e->has_unexpanded_vars = env_value_has_var_ref(e->raw);
    list->count++;
    env_path_list_mark_duplicates(list);
    return true;
}

bool env_path_list_set(env_path_list *list, size_t idx, const char *raw_path) {
    if (!list || !raw_path || idx >= list->count) return false;
    char trimmed[ENV_PATH_ENTRY_MAX];
    trim_copy(raw_path, trimmed, sizeof trimmed);
    if (!trimmed[0]) return false;

    env_path_entry *e = &list->items[idx];
    memset(e, 0, sizeof *e);
    snprintf(e->raw, sizeof e->raw, "%s", trimmed);
    e->has_unexpanded_vars = env_value_has_var_ref(e->raw);
    env_path_list_mark_duplicates(list);
    return true;
}

bool env_path_list_remove(env_path_list *list, size_t idx) {
    if (!list || idx >= list->count) return false;
    if (idx + 1 < list->count) {
        memmove(&list->items[idx], &list->items[idx + 1],
                (list->count - idx - 1) * sizeof(env_path_entry));
    }
    list->count--;
    env_path_list_mark_duplicates(list);
    return true;
}

bool env_path_list_move_up(env_path_list *list, size_t idx) {
    if (!list || idx == 0 || idx >= list->count) return false;
    env_path_entry tmp = list->items[idx - 1];
    list->items[idx - 1] = list->items[idx];
    list->items[idx] = tmp;
    env_path_list_mark_duplicates(list);
    return true;
}

bool env_path_list_move_down(env_path_list *list, size_t idx) {
    if (!list || idx + 1 >= list->count) return false;
    env_path_entry tmp = list->items[idx + 1];
    list->items[idx + 1] = list->items[idx];
    list->items[idx] = tmp;
    env_path_list_mark_duplicates(list);
    return true;
}

bool env_path_list_move_top(env_path_list *list, size_t idx) {
    if (!list || idx == 0 || idx >= list->count) return false;
    env_path_entry tmp = list->items[idx];
    memmove(&list->items[1], &list->items[0], idx * sizeof(env_path_entry));
    list->items[0] = tmp;
    env_path_list_mark_duplicates(list);
    return true;
}

size_t env_path_list_deduplicate(env_path_list *list) {
    if (!list || list->count == 0) return 0;
    env_path_list_mark_duplicates(list);
    size_t write = 0;
    size_t removed = 0;
    for (size_t i = 0; i < list->count; ++i) {
        if (list->items[i].is_duplicate) {
            removed++;
            continue;
        }
        if (write != i) list->items[write] = list->items[i];
        write++;
    }
    list->count = write;
    env_path_list_mark_duplicates(list);
    return removed;
}

size_t env_path_list_remove_missing(env_path_list *list) {
    if (!list || list->count == 0) return 0;
    size_t write = 0;
    size_t removed = 0;
    for (size_t i = 0; i < list->count; ++i) {
        if (list->items[i].checked_exists && !list->items[i].exists) {
            removed++;
            continue;
        }
        if (write != i) list->items[write] = list->items[i];
        write++;
    }
    list->count = write;
    env_path_list_mark_duplicates(list);
    return removed;
}

env_reg_type env_path_recommended_reg_type(const env_path_list *list) {
    if (!list) return ENV_TYPE_EXPAND_SZ;
    if (list->reg_type == ENV_TYPE_EXPAND_SZ) return ENV_TYPE_EXPAND_SZ;
    for (size_t i = 0; i < list->count; ++i) {
        if (list->items[i].has_unexpanded_vars || env_value_has_var_ref(list->items[i].raw)) {
            return ENV_TYPE_EXPAND_SZ;
        }
    }
    return ENV_TYPE_SZ;
}

/* ---------------- Variable List Operations ---------------- */

static void env_var_item_release(env_var_item *item) {
    if (!item) return;
    free(item->raw_value);
    free(item->expanded_value);
    item->raw_value = NULL;
    item->expanded_value = NULL;
}

void env_var_list_init(env_var_list *list) {
    if (!list) return;
    memset(list, 0, sizeof *list);
}

void env_var_list_clear(env_var_list *list) {
    if (!list) return;
    for (size_t i = 0; i < list->count; ++i) {
        env_var_item_release(&list->items[i]);
    }
    list->count = 0;
}

void env_var_list_free(env_var_list *list) {
    if (!list) return;
    env_var_list_clear(list);
    free(list->items);
    memset(list, 0, sizeof *list);
}

static bool env_var_list_reserve(env_var_list *list, size_t needed) {
    if (needed <= list->cap) return true;
    size_t next = list->cap ? list->cap * 2 : 32;
    while (next < needed) next *= 2;
    env_var_item *grown = realloc(list->items, next * sizeof(env_var_item));
    if (!grown) return false;
    list->items = grown;
    list->cap = next;
    return true;
}

bool env_var_list_push(env_var_list *list, env_scope scope, const char *name,
                       env_reg_type type, const char *raw_value,
                       const char *expanded_value) {
    if (!list || !name || !name[0]) return false;
    if (!env_var_list_reserve(list, list->count + 1)) return false;

    char *raw_dup = dup_str_safe(raw_value);
    char *exp_dup = dup_str_safe(expanded_value ? expanded_value : raw_value);
    if (!raw_dup || !exp_dup) {
        free(raw_dup);
        free(exp_dup);
        return false;
    }

    env_var_item *it = &list->items[list->count];
    memset(it, 0, sizeof *it);
    snprintf(it->name, sizeof it->name, "%s", name);
    it->scope = scope;
    it->type = type;
    it->raw_value = raw_dup;
    it->expanded_value = exp_dup;
    it->is_critical = env_is_critical_var(it->name, scope);
    it->is_path_var = winkit_str_eq_ci(it->name, "Path");
    list->count++;
    return true;
}

bool env_var_list_copy(const env_var_list *src, env_var_list *dst) {
    if (!dst) return false;
    env_var_list_clear(dst);
    if (!src || src->count == 0) return true;
    if (!env_var_list_reserve(dst, src->count)) return false;
    for (size_t i = 0; i < src->count; ++i) {
        const env_var_item *s = &src->items[i];
        if (!env_var_list_push(dst, s->scope, s->name, s->type,
                               s->raw_value, s->expanded_value)) {
            env_var_list_clear(dst);
            return false;
        }
    }
    return true;
}

env_var_item *env_var_list_find(env_var_list *list, const char *name) {
    if (!list || !name || !name[0]) return NULL;
    for (size_t i = 0; i < list->count; ++i) {
        if (winkit_str_eq_ci(list->items[i].name, name)) return &list->items[i];
    }
    return NULL;
}

const env_var_item *env_var_list_find_const(const env_var_list *list, const char *name) {
    if (!list || !name || !name[0]) return NULL;
    for (size_t i = 0; i < list->count; ++i) {
        if (winkit_str_eq_ci(list->items[i].name, name)) return &list->items[i];
    }
    return NULL;
}

bool env_var_list_upsert(env_var_list *list, env_scope scope, const char *name,
                         env_reg_type type, const char *raw_value,
                         const char *expanded_value) {
    if (!list || !name || !name[0]) return false;
    env_var_item *existing = env_var_list_find(list, name);
    if (!existing) {
        return env_var_list_push(list, scope, name, type, raw_value, expanded_value);
    }
    char *raw_dup = dup_str_safe(raw_value);
    char *exp_dup = dup_str_safe(expanded_value ? expanded_value : raw_value);
    if (!raw_dup || !exp_dup) {
        free(raw_dup);
        free(exp_dup);
        return false;
    }
    free(existing->raw_value);
    free(existing->expanded_value);
    snprintf(existing->name, sizeof existing->name, "%s", name);
    existing->scope = scope;
    existing->type = type;
    existing->raw_value = raw_dup;
    existing->expanded_value = exp_dup;
    existing->is_critical = env_is_critical_var(existing->name, scope);
    existing->is_path_var = winkit_str_eq_ci(existing->name, "Path");
    return true;
}

bool env_var_list_remove(env_var_list *list, const char *name) {
    if (!list || !name || !name[0]) return false;
    for (size_t i = 0; i < list->count; ++i) {
        if (winkit_str_eq_ci(list->items[i].name, name)) {
            env_var_item_release(&list->items[i]);
            if (i + 1 < list->count) {
                memmove(&list->items[i], &list->items[i + 1],
                        (list->count - i - 1) * sizeof(env_var_item));
            }
            list->count--;
            return true;
        }
    }
    return false;
}

/* ---------------- JSON Snapshot Export / Import ---------------- */

void env_snapshot_init(env_snapshot *snap) {
    if (!snap) return;
    memset(snap, 0, sizeof *snap);
    env_var_list_init(&snap->user_vars);
    env_var_list_init(&snap->system_vars);
}

void env_snapshot_free(env_snapshot *snap) {
    if (!snap) return;
    env_var_list_free(&snap->user_vars);
    env_var_list_free(&snap->system_vars);
    snap->exported_at[0] = '\0';
}

static void append_var_array(yyjson_mut_doc *doc, yyjson_mut_val *parent,
                             const char *section_key, const env_var_list *vars) {
    yyjson_mut_val *sec = yyjson_mut_obj(doc);
    yyjson_mut_obj_add_val(doc, parent, section_key, sec);
    yyjson_mut_val *arr = yyjson_mut_arr(doc);
    yyjson_mut_obj_add_val(doc, sec, "variables", arr);

    if (!vars) return;
    for (size_t i = 0; i < vars->count; ++i) {
        const env_var_item *v = &vars->items[i];
        yyjson_mut_val *o = yyjson_mut_obj(doc);
        yyjson_mut_obj_add_str(doc, o, "name", v->name);
        yyjson_mut_obj_add_str(doc, o, "type", env_reg_type_label(v->type));
        yyjson_mut_obj_add_str(doc, o, "value", v->raw_value ? v->raw_value : "");
        yyjson_mut_arr_append(arr, o);
    }
}

char *env_export_snapshot_json(const env_var_list *user_vars,
                               const env_var_list *system_vars) {
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    if (!doc) return NULL;
    yyjson_mut_val *root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);

    char ts[64] = { 0 };
    format_utc_iso8601(ts, sizeof ts);

    yyjson_mut_obj_add_int(doc, root, "schema_version", 1);
    yyjson_mut_obj_add_strcpy(doc, root, "exported_at", ts);

    append_var_array(doc, root, "user", user_vars);
    append_var_array(doc, root, "system", system_vars);

    char *json = yyjson_mut_write(doc, YYJSON_WRITE_PRETTY_TWO_SPACES, NULL);
    yyjson_mut_doc_free(doc);
    return json;
}

static bool parse_var_section(yyjson_val *sec, env_scope scope, env_var_list *out) {
    if (!sec || !yyjson_is_obj(sec)) return false;
    yyjson_val *arr = yyjson_obj_get(sec, "variables");
    if (!arr || !yyjson_is_arr(arr)) return false;

    size_t idx = 0, max = 0;
    yyjson_val *elem = NULL;
    yyjson_arr_foreach(arr, idx, max, elem) {
        if (!yyjson_is_obj(elem)) continue;
        yyjson_val *vname = yyjson_obj_get(elem, "name");
        yyjson_val *vval = yyjson_obj_get(elem, "value");
        yyjson_val *vtype = yyjson_obj_get(elem, "type");
        if (!vname || !yyjson_is_str(vname)) continue;

        const char *name = yyjson_get_str(vname);
        if (!env_validate_var_name(name, NULL, 0)) continue;

        const char *val = (vval && yyjson_is_str(vval)) ? yyjson_get_str(vval) : "";
        env_reg_type rtype = ENV_TYPE_SZ;
        if (vtype && yyjson_is_str(vtype)) {
            if (!env_reg_type_from_label(yyjson_get_str(vtype), &rtype)) {
                rtype = env_value_has_var_ref(val) ? ENV_TYPE_EXPAND_SZ : ENV_TYPE_SZ;
            }
        } else if (env_value_has_var_ref(val)) {
            rtype = ENV_TYPE_EXPAND_SZ;
        }

        if (!env_var_list_upsert(out, scope, name, rtype, val, val)) {
            return false;
        }
    }
    return true;
}

bool env_parse_snapshot_json(const char *json, env_snapshot *out,
                             char *err, size_t err_cap) {
    if (err && err_cap > 0) err[0] = '\0';
    if (!out) return false;
    env_var_list_clear(&out->user_vars);
    env_var_list_clear(&out->system_vars);
    out->exported_at[0] = '\0';

    if (!json || !json[0]) {
        if (err && err_cap > 0) snprintf(err, err_cap, "Snapshot JSON is empty.");
        return false;
    }

    yyjson_read_err rerr;
    memset(&rerr, 0, sizeof rerr);
    yyjson_doc *doc = yyjson_read_opts((char *)json, strlen(json), 0, NULL, &rerr);
    if (!doc) {
        if (err && err_cap > 0) {
            snprintf(err, err_cap, "Invalid JSON: %s", rerr.msg ? rerr.msg : "parse error");
        }
        return false;
    }

    yyjson_val *root = yyjson_doc_get_root(doc);
    if (!root || !yyjson_is_obj(root)) {
        yyjson_doc_free(doc);
        if (err && err_cap > 0) snprintf(err, err_cap, "Snapshot root must be a JSON object.");
        return false;
    }

    yyjson_val *vts = yyjson_obj_get(root, "exported_at");
    if (vts && yyjson_is_str(vts)) {
        snprintf(out->exported_at, sizeof out->exported_at, "%s", yyjson_get_str(vts));
    }

    yyjson_val *vuser = yyjson_obj_get(root, "user");
    yyjson_val *vsys = yyjson_obj_get(root, "system");
    bool has_user = parse_var_section(vuser, ENV_SCOPE_USER, &out->user_vars);
    bool has_sys = parse_var_section(vsys, ENV_SCOPE_SYSTEM, &out->system_vars);

    yyjson_doc_free(doc);

    if (!has_user && !has_sys) {
        if (err && err_cap > 0) {
            snprintf(err, err_cap, "JSON does not contain valid 'user.variables' or 'system.variables' sections.");
        }
        return false;
    }
    return true;
}

/* ---------------- Import Diff Preview ---------------- */

void env_import_diff_init(env_import_diff *diff) {
    if (!diff) return;
    memset(diff, 0, sizeof *diff);
}

void env_import_diff_free(env_import_diff *diff) {
    if (!diff) return;
    for (size_t i = 0; i < diff->count; ++i) {
        free(diff->items[i].old_value);
        free(diff->items[i].new_value);
    }
    free(diff->items);
    memset(diff, 0, sizeof *diff);
}

static bool diff_push(env_import_diff *diff, env_scope scope, env_diff_kind kind,
                      const char *name, env_reg_type old_type, env_reg_type new_type,
                      const char *old_val, const char *new_val) {
    if (diff->count >= diff->cap) {
        size_t next = diff->cap ? diff->cap * 2 : 32;
        env_import_diff_item *grown = realloc(diff->items, next * sizeof(env_import_diff_item));
        if (!grown) return false;
        diff->items = grown;
        diff->cap = next;
    }
    char *od = old_val ? dup_str_safe(old_val) : NULL;
    char *nd = dup_str_safe(new_val);
    if ((old_val && !od) || !nd) {
        free(od);
        free(nd);
        return false;
    }
    env_import_diff_item *it = &diff->items[diff->count++];
    memset(it, 0, sizeof *it);
    it->scope = scope;
    it->kind = kind;
    snprintf(it->name, sizeof it->name, "%s", name);
    it->old_type = old_type;
    it->new_type = new_type;
    it->old_value = od;
    it->new_value = nd;
    it->is_critical = env_is_critical_var(it->name, scope);

    if (kind == ENV_DIFF_ADD) diff->add_count++;
    else if (kind == ENV_DIFF_MODIFY) diff->modify_count++;
    else diff->unchanged_count++;
    return true;
}

static bool compute_scope_diff(const env_var_list *cur, const env_var_list *imp,
                               env_scope scope, env_import_diff *out) {
    if (!imp) return true;
    for (size_t i = 0; i < imp->count; ++i) {
        const env_var_item *nv = &imp->items[i];
        const env_var_item *ov = env_var_list_find_const(cur, nv->name);
        const char *new_raw = nv->raw_value ? nv->raw_value : "";
        if (!ov) {
            if (!diff_push(out, scope, ENV_DIFF_ADD, nv->name,
                           nv->type, nv->type, NULL, new_raw)) {
                return false;
            }
        } else {
            const char *old_raw = ov->raw_value ? ov->raw_value : "";
            bool same = (ov->type == nv->type) && (strcmp(old_raw, new_raw) == 0);
            if (!diff_push(out, scope, same ? ENV_DIFF_UNCHANGED : ENV_DIFF_MODIFY,
                           nv->name, ov->type, nv->type, old_raw, new_raw)) {
                return false;
            }
        }
    }
    return true;
}

bool env_compute_import_diff(const env_var_list *cur_user,
                             const env_var_list *cur_system,
                             const env_snapshot *imported,
                             bool include_user,
                             bool include_system,
                             env_import_diff *out) {
    if (!out) return false;
    env_import_diff_free(out);
    env_import_diff_init(out);
    if (!imported) return true;

    if (include_user) {
        if (!compute_scope_diff(cur_user, &imported->user_vars, ENV_SCOPE_USER, out)) {
            env_import_diff_free(out);
            return false;
        }
    }
    if (include_system) {
        if (!compute_scope_diff(cur_system, &imported->system_vars, ENV_SCOPE_SYSTEM, out)) {
            env_import_diff_free(out);
            return false;
        }
    }
    return true;
}
