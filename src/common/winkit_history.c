#include "winkit_history.h"
#include "winkit_common.h"
#include <yyjson.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <windows.h>

typedef struct {
    CRITICAL_SECTION lock;
    bool lock_init;
    bool initialized;
    char file_path[4096];
    winkit_history_entry items[WINKIT_HISTORY_MAX_ENTRIES];
    size_t count; /* Stored newest-first (items[0] is newest) */
    uint64_t next_id;
    uint64_t generation;
} history_store;

static history_store g_hist;
static INIT_ONCE g_hist_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK init_lock_once(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once;
    (void)param;
    (void)ctx;
    InitializeCriticalSection(&g_hist.lock);
    g_hist.lock_init = true;
    g_hist.next_id = 1;
    return TRUE;
}

static void ensure_lock(void) {
    InitOnceExecuteOnce(&g_hist_once, init_lock_once, NULL, NULL);
}

static void format_local_time(int64_t ts, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (ts <= 0) return;
    time_t t = (time_t)ts;
    struct tm tm_buf;
    if (localtime_s(&tm_buf, &t) == 0) {
        strftime(out, cap, "%Y-%m-%d %H:%M:%S", &tm_buf);
    }
}

static bool write_file_atomic_utf8(const char *path_utf8, const char *data, size_t len) {
    if (!path_utf8 || !path_utf8[0] || !data) return false;
    wchar_t wpath[4096];
    wchar_t wtmp[4096];
    if (MultiByteToWideChar(CP_UTF8, 0, path_utf8, -1, wpath, 4096) <= 0) return false;
    if (_snwprintf(wtmp, 4096, L"%ls.tmp", wpath) <= 0) return false;
    wtmp[4095] = L'\0';

    HANDLE h = CreateFileW(wtmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;

    size_t written_total = 0;
    bool ok = true;
    while (written_total < len) {
        DWORD chunk = (len - written_total > 65536u) ? 65536u : (DWORD)(len - written_total);
        DWORD wrote = 0;
        if (!WriteFile(h, data + written_total, chunk, &wrote, NULL) || wrote != chunk) {
            ok = false;
            break;
        }
        written_total += wrote;
    }
    CloseHandle(h);
    if (!ok) {
        DeleteFileW(wtmp);
        return false;
    }
    if (!MoveFileExW(wtmp, wpath, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(wtmp);
        return false;
    }
    return true;
}

static char *read_entire_file_utf8(const char *path_utf8, size_t *len_out) {
    if (len_out) *len_out = 0;
    if (!path_utf8 || !path_utf8[0]) return NULL;
    wchar_t wpath[4096];
    if (MultiByteToWideChar(CP_UTF8, 0, path_utf8, -1, wpath, 4096) <= 0) return NULL;

    HANDLE h = CreateFileW(wpath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;

    LARGE_INTEGER sz;
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || sz.QuadPart > 8LL * 1024LL * 1024LL) {
        CloseHandle(h);
        return NULL;
    }
    size_t size = (size_t)sz.QuadPart;
    char *buf = malloc(size + 1);
    if (!buf) {
        CloseHandle(h);
        return NULL;
    }
    DWORD got = 0;
    BOOL ok = ReadFile(h, buf, (DWORD)size, &got, NULL);
    CloseHandle(h);
    if (!ok) {
        free(buf);
        return NULL;
    }
    buf[got] = '\0';
    if (len_out) *len_out = (size_t)got;
    return buf;
}

char *winkit_history_serialize_json(const winkit_history_entry *entries, size_t count) {
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    if (!doc) return NULL;
    yyjson_mut_val *root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_int(doc, root, "version", 1);
    yyjson_mut_val *arr = yyjson_mut_arr(doc);
    yyjson_mut_obj_add_val(doc, root, "entries", arr);

    for (size_t i = 0; i < count; ++i) {
        const winkit_history_entry *e = &entries[i];
        yyjson_mut_val *obj = yyjson_mut_obj(doc);
        yyjson_mut_obj_add_uint(doc, obj, "id", e->id);
        yyjson_mut_obj_add_sint(doc, obj, "timestamp", e->timestamp);
        yyjson_mut_obj_add_str(doc, obj, "time_display", e->time_display);
        yyjson_mut_obj_add_str(doc, obj, "module", e->module);
        yyjson_mut_obj_add_str(doc, obj, "page_slug", e->page_slug);
        yyjson_mut_obj_add_str(doc, obj, "action", e->action);
        yyjson_mut_obj_add_str(doc, obj, "detail", e->detail);
        yyjson_mut_obj_add_str(doc, obj, "undo_hint", e->undo_hint);
        yyjson_mut_obj_add_bool(doc, obj, "success", e->success);
        yyjson_mut_arr_append(arr, obj);
    }

    char *out = yyjson_mut_write(doc, YYJSON_WRITE_PRETTY, NULL);
    yyjson_mut_doc_free(doc);
    return out;
}

static void copy_json_str(yyjson_val *obj, const char *key, char *dst, size_t cap) {
    if (!dst || cap == 0) return;
    dst[0] = '\0';
    yyjson_val *v = yyjson_obj_get(obj, key);
    if (v && yyjson_is_str(v)) {
        const char *s = yyjson_get_str(v);
        if (s) snprintf(dst, cap, "%s", s);
    }
}

size_t winkit_history_parse_json(const char *json, winkit_history_entry *out, size_t cap) {
    if (!json || !out || cap == 0) return 0;
    yyjson_doc *doc = yyjson_read(json, strlen(json), 0);
    if (!doc) return 0;
    yyjson_val *root = yyjson_doc_get_root(doc);
    yyjson_val *arr = yyjson_is_obj(root) ? yyjson_obj_get(root, "entries") : NULL;
    if (!arr || !yyjson_is_arr(arr)) {
        yyjson_doc_free(doc);
        return 0;
    }

    size_t written = 0;
    size_t idx, max;
    yyjson_val *val;
    yyjson_arr_foreach(arr, idx, max, val) {
        if (written >= cap) break;
        if (!yyjson_is_obj(val)) continue;
        winkit_history_entry e;
        memset(&e, 0, sizeof e);
        yyjson_val *vid = yyjson_obj_get(val, "id");
        if (vid && yyjson_is_uint(vid)) e.id = yyjson_get_uint(vid);
        else if (vid && yyjson_is_sint(vid) && yyjson_get_sint(vid) > 0) e.id = (uint64_t)yyjson_get_sint(vid);
        yyjson_val *vts = yyjson_obj_get(val, "timestamp");
        if (vts && yyjson_is_int(vts)) e.timestamp = yyjson_get_sint(vts);
        copy_json_str(val, "time_display", e.time_display, sizeof e.time_display);
        if (!e.time_display[0] && e.timestamp > 0) {
            format_local_time(e.timestamp, e.time_display, sizeof e.time_display);
        }
        copy_json_str(val, "module", e.module, sizeof e.module);
        copy_json_str(val, "page_slug", e.page_slug, sizeof e.page_slug);
        copy_json_str(val, "action", e.action, sizeof e.action);
        copy_json_str(val, "detail", e.detail, sizeof e.detail);
        copy_json_str(val, "undo_hint", e.undo_hint, sizeof e.undo_hint);
        yyjson_val *vsuc = yyjson_obj_get(val, "success");
        e.success = (vsuc && yyjson_is_bool(vsuc)) ? yyjson_get_bool(vsuc) : true;
        if (e.action[0] || e.module[0]) {
            out[written++] = e;
        }
    }

    yyjson_doc_free(doc);
    return written;
}

static void persist_locked(void) {
    if (!g_hist.file_path[0]) return;
    char *json = winkit_history_serialize_json(g_hist.items, g_hist.count);
    if (!json) return;
    (void)write_file_atomic_utf8(g_hist.file_path, json, strlen(json));
    free(json);
}

void winkit_history_init(const char *settings_dir) {
    ensure_lock();
    EnterCriticalSection(&g_hist.lock);
    g_hist.count = 0;
    g_hist.next_id = 1;
    g_hist.file_path[0] = '\0';
    g_hist.initialized = true;

    if (settings_dir && settings_dir[0]) {
        size_t len = strlen(settings_dir);
        const char *sep = (len > 0 && (settings_dir[len - 1] == '\\' || settings_dir[len - 1] == '/')) ? "" : "\\";
        snprintf(g_hist.file_path, sizeof g_hist.file_path, "%s%shistory.json", settings_dir, sep);

        size_t flen = 0;
        char *text = read_entire_file_utf8(g_hist.file_path, &flen);
        if (text) {
            g_hist.count = winkit_history_parse_json(text, g_hist.items, WINKIT_HISTORY_MAX_ENTRIES);
            uint64_t max_id = 0;
            for (size_t i = 0; i < g_hist.count; ++i) {
                if (g_hist.items[i].id > max_id) max_id = g_hist.items[i].id;
            }
            g_hist.next_id = max_id + 1;
            free(text);
        }
    }
    g_hist.generation++;
    LeaveCriticalSection(&g_hist.lock);
}

void winkit_history_shutdown(void) {
    ensure_lock();
    EnterCriticalSection(&g_hist.lock);
    g_hist.initialized = false;
    g_hist.file_path[0] = '\0';
    LeaveCriticalSection(&g_hist.lock);
}

void winkit_history_record(const char *module,
                           const char *page_slug,
                           const char *action,
                           const char *detail,
                           const char *undo_hint,
                           bool success) {
    if (!action || !action[0]) return;
    ensure_lock();
    EnterCriticalSection(&g_hist.lock);

    winkit_history_entry e;
    memset(&e, 0, sizeof e);
    e.id = g_hist.next_id++;
    e.timestamp = (int64_t)time(NULL);
    format_local_time(e.timestamp, e.time_display, sizeof e.time_display);
    snprintf(e.module, sizeof e.module, "%s", (module && module[0]) ? module : "System");
    snprintf(e.page_slug, sizeof e.page_slug, "%s", page_slug ? page_slug : "");
    snprintf(e.action, sizeof e.action, "%s", action);
    snprintf(e.detail, sizeof e.detail, "%s", detail ? detail : "");
    snprintf(e.undo_hint, sizeof e.undo_hint, "%s", undo_hint ? undo_hint : "");
    e.success = success;

    size_t keep = g_hist.count < WINKIT_HISTORY_MAX_ENTRIES ? g_hist.count : (WINKIT_HISTORY_MAX_ENTRIES - 1);
    if (keep > 0) {
        memmove(&g_hist.items[1], &g_hist.items[0], keep * sizeof(winkit_history_entry));
    }
    g_hist.items[0] = e;
    g_hist.count = keep + 1;
    g_hist.generation++;

    persist_locked();
    LeaveCriticalSection(&g_hist.lock);
}

size_t winkit_history_snapshot(winkit_history_entry *out, size_t cap, size_t *total_out) {
    ensure_lock();
    EnterCriticalSection(&g_hist.lock);
    if (total_out) *total_out = g_hist.count;
    size_t n = 0;
    if (out && cap > 0) {
        n = g_hist.count < cap ? g_hist.count : cap;
        if (n > 0) memcpy(out, g_hist.items, n * sizeof(winkit_history_entry));
    }
    LeaveCriticalSection(&g_hist.lock);
    return n;
}

uint64_t winkit_history_generation(void) {
    ensure_lock();
    EnterCriticalSection(&g_hist.lock);
    uint64_t gen = g_hist.generation;
    LeaveCriticalSection(&g_hist.lock);
    return gen;
}

void winkit_history_clear(void) {
    ensure_lock();
    EnterCriticalSection(&g_hist.lock);
    g_hist.count = 0;
    g_hist.generation++;
    persist_locked();
    LeaveCriticalSection(&g_hist.lock);
}

char *winkit_history_export_json(void) {
    ensure_lock();
    EnterCriticalSection(&g_hist.lock);
    char *json = winkit_history_serialize_json(g_hist.items, g_hist.count);
    LeaveCriticalSection(&g_hist.lock);
    return json;
}
