#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0600
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif

#include <windows.h>
#include <shellapi.h>
#include "cleaner_service.h"
#include "app_log.h"
#include "platform.h"
#include "winkit_history.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    CLN_OUTPUT_RING_CAP = 128 * 1024,
    CLN_EVENT_CAP = 16,
    CLN_MAX_DEPTH = 32,
};

struct cleaner_service {
    CRITICAL_SECTION mu;
    bool shutdown;
    bool is_admin;

    HANDLE ev_work;
    HANDLE th_worker;

    /* Requests */
    bool scan_requested;
    bool scan_skip_recent;
    bool clean_requested;
    bool clean_dry_run;
    bool clean_skip_recent;
    bool clean_mask[CLEANER_MAX_TARGETS];
    bool cancel_flag;
    HANDLE active_proc;

    /* State */
    bool scan_busy;
    bool scan_loaded;
    bool clean_busy;
    uint64_t generation;

    cleaner_target targets[CLEANER_MAX_TARGETS];
    size_t target_count;

    uint64_t session_freed_bytes;
    uint64_t session_deleted_files;
    uint64_t session_skipped_files;

    char active_target_name[96];
    size_t clean_done_count;
    size_t clean_total_count;
    cleaner_disk_space sys_drive;

    /* Completion events */
    cleaner_event events[CLN_EVENT_CAP];
    size_t event_head;
    size_t event_count;

    /* Streaming output ring buffer */
    char output_buf[CLN_OUTPUT_RING_CAP];
    size_t output_head;
    size_t output_len;
};

static void lock_svc(cleaner_service *s) { EnterCriticalSection(&s->mu); }
static void unlock_svc(cleaner_service *s) { LeaveCriticalSection(&s->mu); }

static void output_push_locked(cleaner_service *s, const char *data, size_t len) {
    if (!data || len == 0) return;
    if (len >= CLN_OUTPUT_RING_CAP) {
        data += (len - CLN_OUTPUT_RING_CAP);
        len = CLN_OUTPUT_RING_CAP;
        s->output_head = 0;
        s->output_len = 0;
    }
    if (s->output_len + len > CLN_OUTPUT_RING_CAP) {
        size_t drop = (s->output_len + len) - CLN_OUTPUT_RING_CAP;
        s->output_head = (s->output_head + drop) % CLN_OUTPUT_RING_CAP;
        s->output_len -= drop;
    }
    size_t write_pos = (s->output_head + s->output_len) % CLN_OUTPUT_RING_CAP;
    size_t first = CLN_OUTPUT_RING_CAP - write_pos;
    if (first > len) first = len;
    memcpy(s->output_buf + write_pos, data, first);
    if (len > first) {
        memcpy(s->output_buf, data + first, len - first);
    }
    s->output_len += len;
}

static void output_printf(cleaner_service *s, const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    size_t len = (size_t)n;
    if (len >= sizeof buf) len = sizeof buf - 1;
    lock_svc(s);
    output_push_locked(s, buf, len);
    unlock_svc(s);
}

static void event_push_locked(cleaner_service *s, const cleaner_event *ev) {
    if (s->event_count >= CLN_EVENT_CAP) {
        s->event_head = (s->event_head + 1) % CLN_EVENT_CAP;
        s->event_count--;
    }
    size_t idx = (s->event_head + s->event_count) % CLN_EVENT_CAP;
    s->events[idx] = *ev;
    s->event_count++;
}

static wchar_t *utf8_to_wide_alloc(const char *s) {
    if (!s) return NULL;
    int wlen = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (wlen <= 0) return NULL;
    wchar_t *w = malloc((size_t)wlen * sizeof(wchar_t));
    if (!w) return NULL;
    if (MultiByteToWideChar(CP_UTF8, 0, s, -1, w, wlen) <= 0) {
        free(w);
        return NULL;
    }
    return w;
}

static void wide_to_utf8(const wchar_t *w, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!w || !w[0]) return;
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL);
    if (n <= 0) out[0] = '\0';
    else out[cap - 1] = '\0';
}

/* ---------------- Low-level directory scan & clean ---------------- */

static uint64_t filetime_to_u64(FILETIME ft) {
    return ((uint64_t)ft.dwHighDateTime << 32) | (uint64_t)ft.dwLowDateTime;
}

static bool is_older_than(FILETIME ft, uint64_t now_100ns, uint64_t min_age_seconds) {
    if (min_age_seconds == 0) return true;
    uint64_t t = filetime_to_u64(ft);
    if (t >= now_100ns) return false;
    uint64_t diff_sec = (now_100ns - t) / 10000000ULL;
    return diff_sec >= min_age_seconds;
}

static void walk_dir_recursive(const wchar_t *dir_w, const char *file_pattern,
                               uint64_t now_100ns, uint64_t min_age_seconds,
                               bool do_delete, bool dry_run, int depth,
                               bool *cancel_flag, cleaner_dir_stats *stats) {
    if (depth > CLN_MAX_DEPTH) return;
    if (cancel_flag && *cancel_flag) return;

    size_t dir_len = wcslen(dir_w);
    bool has_slash = dir_len > 0 && (dir_w[dir_len - 1] == L'\\' || dir_w[dir_len - 1] == L'/');
    size_t pat_cap = dir_len + 4;
    wchar_t *search_pat = malloc(pat_cap * sizeof(wchar_t));
    if (!search_pat) return;
    swprintf(search_pat, pat_cap, L"%ls%ls*", dir_w, has_slash ? L"" : L"\\");

    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW(search_pat, FindExInfoBasic, &fd,
                                FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    free(search_pat);
    if (h == INVALID_HANDLE_VALUE) return;

    bool has_pattern = (file_pattern && file_pattern[0] != '\0');

    do {
        if (cancel_flag && *cancel_flag) break;
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;

        /* Never follow symlinks / junctions / mount points. */
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;

        size_t name_len = wcslen(fd.cFileName);
        size_t child_cap = dir_len + name_len + 4;
        wchar_t *child = malloc(child_cap * sizeof(wchar_t));
        if (!child) continue;
        swprintf(child, child_cap, L"%ls%ls%ls", dir_w, has_slash ? L"" : L"\\", fd.cFileName);

        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            /* If a specific filename pattern is set (like thumbcache_*.db), don't recurse into unrelated subdirs. */
            if (!has_pattern) {
                walk_dir_recursive(child, NULL, now_100ns, min_age_seconds,
                                   do_delete, dry_run, depth + 1, cancel_flag, stats);
                if (do_delete && !dry_run && !(cancel_flag && *cancel_flag)) {
                    if (fd.dwFileAttributes & FILE_ATTRIBUTE_READONLY) {
                        SetFileAttributesW(child, fd.dwFileAttributes & ~FILE_ATTRIBUTE_READONLY);
                    }
                    (void)RemoveDirectoryW(child);
                }
            }
        } else {
            bool match = true;
            if (has_pattern) {
                char fname[260];
                wide_to_utf8(fd.cFileName, fname, sizeof fname);
                match = cleaner_wildcard_match_ci(file_pattern, fname);
            }
            if (match) {
                if (!is_older_than(fd.ftLastWriteTime, now_100ns, min_age_seconds)) {
                    stats->skipped++;
                } else {
                    uint64_t fsz = ((uint64_t)fd.nFileSizeHigh << 32) | (uint64_t)fd.nFileSizeLow;
                    if (!do_delete || dry_run) {
                        stats->bytes += fsz;
                        stats->files++;
                    } else {
                        if (fd.dwFileAttributes & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) {
                            SetFileAttributesW(child, FILE_ATTRIBUTE_NORMAL);
                        }
                        if (DeleteFileW(child)) {
                            stats->bytes += fsz;
                            stats->files++;
                        } else {
                            stats->skipped++;
                        }
                    }
                }
            }
        }
        free(child);
    } while (FindNextFileW(h, &fd));

    FindClose(h);
}

bool cleaner_scan_directory(const char *dir_path, const char *file_pattern,
                            uint64_t min_age_seconds, bool *cancel_flag,
                            cleaner_dir_stats *out) {
    if (!out) return false;
    memset(out, 0, sizeof *out);
    if (!dir_path || !dir_path[0] || !cleaner_is_safe_cleanup_path(dir_path)) return false;

    wchar_t *wdir = utf8_to_wide_alloc(dir_path);
    if (!wdir) return false;

    DWORD attrs = GetFileAttributesW(wdir);
    if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY) ||
        (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) {
        free(wdir);
        return true;
    }

    out->dir_exists = true;
    FILETIME now_ft;
    GetSystemTimeAsFileTime(&now_ft);
    uint64_t now_100ns = filetime_to_u64(now_ft);

    walk_dir_recursive(wdir, file_pattern, now_100ns, min_age_seconds,
                       false, false, 0, cancel_flag, out);
    free(wdir);
    return true;
}

bool cleaner_clean_directory(const char *dir_path, const char *file_pattern,
                             uint64_t min_age_seconds, bool dry_run,
                             bool *cancel_flag, cleaner_dir_stats *out) {
    if (!out) return false;
    memset(out, 0, sizeof *out);
    if (!dir_path || !dir_path[0] || !cleaner_is_safe_cleanup_path(dir_path)) return false;

    wchar_t *wdir = utf8_to_wide_alloc(dir_path);
    if (!wdir) return false;

    DWORD attrs = GetFileAttributesW(wdir);
    if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY) ||
        (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) {
        free(wdir);
        return true;
    }

    out->dir_exists = true;
    FILETIME now_ft;
    GetSystemTimeAsFileTime(&now_ft);
    uint64_t now_100ns = filetime_to_u64(now_ft);

    walk_dir_recursive(wdir, file_pattern, now_100ns, min_age_seconds,
                       true, dry_run, 0, cancel_flag, out);
    free(wdir);
    return true;
}

/* ---------------- System drive space & hidden process ---------------- */

static void query_system_drive(cleaner_disk_space *out) {
    memset(out, 0, sizeof *out);
    wchar_t wwin[MAX_PATH] = { 0 };
    wchar_t root[8] = L"C:\\";
    if (GetWindowsDirectoryW(wwin, MAX_PATH) >= 3 && wwin[1] == L':') {
        root[0] = wwin[0];
        root[1] = L':';
        root[2] = L'\\';
        root[3] = L'\0';
    }
    ULARGE_INTEGER avail, total, total_free;
    if (GetDiskFreeSpaceExW(root, &avail, &total, &total_free)) {
        out->valid = true;
        snprintf(out->drive_label, sizeof out->drive_label, "%c:", (char)root[0]);
        out->total_bytes = total.QuadPart;
        out->free_bytes = total_free.QuadPart;
        out->used_bytes = total.QuadPart >= total_free.QuadPart
            ? total.QuadPart - total_free.QuadPart : 0;
    }
}

static bool run_hidden_command(cleaner_service *s, const char *cmd_utf8, DWORD *exit_code_out) {
    if (exit_code_out) *exit_code_out = 1;
    wchar_t *wcmd = utf8_to_wide_alloc(cmd_utf8);
    if (!wcmd) return false;

    SECURITY_ATTRIBUTES sa = { .nLength = sizeof sa, .bInheritHandle = TRUE };
    HANDLE rd = NULL, wr = NULL;
    if (!CreatePipe(&rd, &wr, &sa, 0)) {
        free(wcmd);
        return false;
    }
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = wr;
    si.hStdError = wr;

    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof pi);
    BOOL started = CreateProcessW(NULL, wcmd, NULL, NULL, TRUE,
                                  CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    free(wcmd);
    CloseHandle(wr);
    if (!started) {
        CloseHandle(rd);
        return false;
    }

    lock_svc(s);
    s->active_proc = pi.hProcess;
    unlock_svc(s);

    char buf[2048];
    for (;;) {
        DWORD avail = 0;
        if (PeekNamedPipe(rd, NULL, 0, NULL, &avail, NULL) && avail > 0) {
            DWORD got = 0;
            if (ReadFile(rd, buf, sizeof buf, &got, NULL) && got > 0) {
                lock_svc(s);
                output_push_locked(s, buf, got);
                unlock_svc(s);
            }
        } else {
            DWORD wait = WaitForSingleObject(pi.hProcess, 60);
            if (wait == WAIT_OBJECT_0) {
                /* Drain remaining bytes */
                for (;;) {
                    DWORD got = 0;
                    if (!ReadFile(rd, buf, sizeof buf, &got, NULL) || got == 0) break;
                    lock_svc(s);
                    output_push_locked(s, buf, got);
                    unlock_svc(s);
                }
                break;
            }
            lock_svc(s);
            bool cancel = s->cancel_flag || s->shutdown;
            unlock_svc(s);
            if (cancel) {
                TerminateProcess(pi.hProcess, 1);
                WaitForSingleObject(pi.hProcess, 2000);
                break;
            }
        }
    }

    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    if (exit_code_out) *exit_code_out = code;

    lock_svc(s);
    s->active_proc = NULL;
    unlock_svc(s);

    CloseHandle(rd);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return code == 0;
}

/* ---------------- Target scan & clean ---------------- */

static void scan_single_target(cleaner_target *t, uint64_t recent_sec, bool *cancel_flag) {
    t->reclaimable_bytes = 0;
    t->file_count = 0;
    t->status_note[0] = '\0';

    if (t->kind == CLEANER_KIND_RECYCLE_BIN) {
        SHQUERYRBINFO info;
        memset(&info, 0, sizeof info);
        info.cbSize = sizeof info;
        if (SUCCEEDED(SHQueryRecycleBinW(NULL, &info))) {
            t->available = true;
            t->reclaimable_bytes = (uint64_t)info.i64Size;
            t->file_count = (uint64_t)info.i64NumItems;
        } else {
            t->available = true;
            snprintf(t->status_note, sizeof t->status_note, "Could not query Recycle Bin size");
        }
        t->scanned = true;
        return;
    }

    if (t->kind == CLEANER_KIND_COMMAND) {
        t->available = true;
        t->scanned = true;
        snprintf(t->status_note, sizeof t->status_note, "Run command on clean");
        return;
    }

    bool any_exists = false;
    uint64_t min_age = t->respect_recent_filter ? recent_sec : 0;
    for (size_t p = 0; p < t->path_count; ++p) {
        if (cancel_flag && *cancel_flag) break;
        cleaner_dir_stats st;
        if (cleaner_scan_directory(t->paths[p], t->file_pattern[0] ? t->file_pattern : NULL,
                                   min_age, cancel_flag, &st)) {
            if (st.dir_exists) any_exists = true;
            t->reclaimable_bytes += st.bytes;
            t->file_count += st.files;
        }
    }
    t->available = any_exists;
    t->scanned = true;
    if (!any_exists) {
        snprintf(t->status_note, sizeof t->status_note, "Not present on this PC");
    }
}

static void execute_scan(cleaner_service *s, bool skip_recent_24h) {
    uint64_t recent_sec = skip_recent_24h ? (24ULL * 3600ULL) : 0ULL;

    cleaner_target local_targets[CLEANER_MAX_TARGETS];
    size_t count = cleaner_build_default_targets(local_targets, CLEANER_MAX_TARGETS);

    output_printf(s, "\x1b[36m==> Analyzing reclaimable space across %zu cleanup targets…\x1b[0m\n", count);

    for (size_t i = 0; i < count; ++i) {
        lock_svc(s);
        bool stop = s->cancel_flag || s->shutdown;
        snprintf(s->active_target_name, sizeof s->active_target_name, "%s", local_targets[i].name);
        unlock_svc(s);
        if (stop) break;

        scan_single_target(&local_targets[i], recent_sec, &s->cancel_flag);
    }

    cleaner_disk_space drive;
    query_system_drive(&drive);

    uint64_t total_bytes = 0;
    uint64_t total_files = 0;
    for (size_t i = 0; i < count; ++i) {
        total_bytes += local_targets[i].reclaimable_bytes;
        total_files += local_targets[i].file_count;
    }

    char sz_buf[32];
    cleaner_format_bytes(total_bytes, sz_buf, sizeof sz_buf);
    output_printf(s, "\x1b[32mAnalysis complete: %s reclaimable across %llu files.\x1b[0m\n\n",
                  sz_buf, (unsigned long long)total_files);

    lock_svc(s);
    for (size_t i = 0; i < count; ++i) {
        /* Preserve last_freed stats across rescans if same id */
        for (size_t j = 0; j < s->target_count; ++j) {
            if (cleaner_str_eq_ci(s->targets[j].id, local_targets[i].id)) {
                local_targets[i].last_freed_bytes = s->targets[j].last_freed_bytes;
                local_targets[i].last_deleted_files = s->targets[j].last_deleted_files;
                local_targets[i].last_skipped_files = s->targets[j].last_skipped_files;
                break;
            }
        }
    }
    memcpy(s->targets, local_targets, count * sizeof(cleaner_target));
    s->target_count = count;
    s->sys_drive = drive;
    s->scan_loaded = true;
    s->active_target_name[0] = '\0';
    s->generation++;
    unlock_svc(s);
}

static void execute_clean(cleaner_service *s, const bool *mask, bool dry_run, bool skip_recent_24h) {
    uint64_t recent_sec = skip_recent_24h ? (24ULL * 3600ULL) : 0ULL;

    lock_svc(s);
    size_t count = s->target_count;
    for (size_t i = 0; i < count; ++i) {
        if (strncmp(s->targets[i].status_note, "Dry run:", 8) == 0) {
            if (s->targets[i].kind == CLEANER_KIND_COMMAND) {
                snprintf(s->targets[i].status_note, sizeof s->targets[i].status_note,
                         "Run command on clean");
            } else {
                s->targets[i].status_note[0] = '\0';
            }
        }
    }
    cleaner_target work[CLEANER_MAX_TARGETS];
    memcpy(work, s->targets, count * sizeof(cleaner_target));
    bool is_admin = s->is_admin;
    size_t selected_total = 0;
    for (size_t i = 0; i < count; ++i) {
        if (mask[i]) selected_total++;
    }
    s->clean_done_count = 0;
    s->clean_total_count = selected_total;
    unlock_svc(s);

    output_printf(s, "\x1b[36m==> %s %zu selected target%s…\x1b[0m\n",
                  dry_run ? "Dry-run previewing" : "Cleaning",
                  selected_total, selected_total == 1 ? "" : "s");

    uint64_t run_freed = 0;
    uint64_t run_deleted = 0;
    uint64_t run_skipped = 0;
    bool had_errors = false;
    size_t done = 0;

    for (size_t i = 0; i < count; ++i) {
        if (!mask[i]) continue;

        lock_svc(s);
        bool stop = s->cancel_flag || s->shutdown;
        snprintf(s->active_target_name, sizeof s->active_target_name, "%s", work[i].name);
        unlock_svc(s);
        if (stop) break;

        cleaner_target *t = &work[i];
        if (t->needs_admin && !is_admin) {
            output_printf(s, "\x1b[33m[SKIP] %s — requires Administrator privileges.\x1b[0m\n", t->name);
            snprintf(t->status_note, sizeof t->status_note, "Skipped (Administrator required)");
            had_errors = true;
            done++;
            lock_svc(s);
            s->clean_done_count = done;
            unlock_svc(s);
            continue;
        }

        if (t->kind == CLEANER_KIND_RECYCLE_BIN) {
            if (dry_run) {
                char sz[32];
                cleaner_format_bytes(t->reclaimable_bytes, sz, sizeof sz);
                snprintf(t->status_note, sizeof t->status_note,
                         "Dry run: would empty %llu item%s (%s)",
                         (unsigned long long)t->file_count,
                         t->file_count == 1 ? "" : "s", sz);
                output_printf(s, "[DRY RUN] %s — would empty %llu items (%s)\n",
                              t->name, (unsigned long long)t->file_count, sz);
                run_freed += t->reclaimable_bytes;
                run_deleted += t->file_count;
            } else {
                uint64_t before = t->reclaimable_bytes;
                uint64_t before_n = t->file_count;
                HRESULT hr = SHEmptyRecycleBinW(NULL, NULL,
                                                SHERB_NOCONFIRMATION | SHERB_NOPROGRESSUI | SHERB_NOSOUND);
                if (SUCCEEDED(hr) || hr == (HRESULT)0x8000FFFFL /* already empty on some builds */) {
                    t->last_freed_bytes = before;
                    t->last_deleted_files = before_n;
                    t->reclaimable_bytes = 0;
                    t->file_count = 0;
                    run_freed += before;
                    run_deleted += before_n;
                    char sz[32];
                    cleaner_format_bytes(before, sz, sizeof sz);
                    output_printf(s, "\x1b[32m[OK] %s — freed %s (%llu items)\x1b[0m\n",
                                  t->name, sz, (unsigned long long)before_n);
                } else {
                    had_errors = true;
                    snprintf(t->status_note, sizeof t->status_note, "Error 0x%08lX", (unsigned long)hr);
                    output_printf(s, "\x1b[31m[ERR] %s — HRESULT 0x%08lX\x1b[0m\n",
                                  t->name, (unsigned long)hr);
                }
            }
        } else if (t->kind == CLEANER_KIND_COMMAND) {
            if (dry_run) {
                snprintf(t->status_note, sizeof t->status_note,
                         "Dry run: would run %s", t->command);
                output_printf(s, "[DRY RUN] %s — would run: %s\n", t->name, t->command);
            } else {
                output_printf(s, "$ %s\n", t->command);
                DWORD code = 0;
                if (run_hidden_command(s, t->command, &code)) {
                    snprintf(t->status_note, sizeof t->status_note, "Completed");
                    output_printf(s, "\x1b[32m[OK] %s completed.\x1b[0m\n", t->name);
                } else {
                    had_errors = true;
                    snprintf(t->status_note, sizeof t->status_note, "Exited with code %lu", (unsigned long)code);
                    output_printf(s, "\x1b[31m[ERR] %s exited with code %lu.\x1b[0m\n",
                                  t->name, (unsigned long)code);
                }
            }
        } else {
            uint64_t t_bytes = 0, t_files = 0, t_skipped = 0;
            uint64_t min_age = t->respect_recent_filter ? recent_sec : 0;
            for (size_t p = 0; p < t->path_count; ++p) {
                if (s->cancel_flag || s->shutdown) break;
                cleaner_dir_stats st;
                if (cleaner_clean_directory(t->paths[p],
                                            t->file_pattern[0] ? t->file_pattern : NULL,
                                            min_age, dry_run, &s->cancel_flag, &st)) {
                    t_bytes += st.bytes;
                    t_files += st.files;
                    t_skipped += st.skipped;
                }
            }
            char sz[32];
            cleaner_format_bytes(t_bytes, sz, sizeof sz);
            if (dry_run) {
                if (!t->available && t_files == 0 && t_skipped == 0) {
                    snprintf(t->status_note, sizeof t->status_note, "Not present on this PC");
                } else if (t_skipped > 0) {
                    snprintf(t->status_note, sizeof t->status_note,
                             "Dry run: would remove %llu file%s (%s, %llu skipped)",
                             (unsigned long long)t_files, t_files == 1 ? "" : "s", sz,
                             (unsigned long long)t_skipped);
                } else {
                    snprintf(t->status_note, sizeof t->status_note,
                             "Dry run: would remove %llu file%s (%s)",
                             (unsigned long long)t_files, t_files == 1 ? "" : "s", sz);
                }
                output_printf(s, "[DRY RUN] %s — would remove %llu files (%s)%s\n",
                              t->name, (unsigned long long)t_files, sz,
                              t_skipped > 0 ? " (some recent/skipped)" : "");
            } else {
                t->last_freed_bytes = t_bytes;
                t->last_deleted_files = t_files;
                t->last_skipped_files = t_skipped;
                if (t_skipped > 0) {
                    snprintf(t->status_note, sizeof t->status_note,
                             "Freed %s (%llu in-use/recent skipped)", sz, (unsigned long long)t_skipped);
                } else {
                    snprintf(t->status_note, sizeof t->status_note, "Freed %s", sz);
                }
                output_printf(s, "\x1b[32m[OK] %s — freed %s (%llu files, %llu skipped)\x1b[0m\n",
                              t->name, sz, (unsigned long long)t_files, (unsigned long long)t_skipped);
                /* Refresh remaining reclaimable size for this target */
                scan_single_target(t, recent_sec, &s->cancel_flag);
            }
            run_freed += t_bytes;
            run_deleted += t_files;
            run_skipped += t_skipped;
        }

        done++;
        lock_svc(s);
        s->clean_done_count = done;
        s->targets[i] = work[i];
        s->generation++;
        unlock_svc(s);
    }

    cleaner_disk_space drive;
    query_system_drive(&drive);

    char total_sz[32];
    cleaner_format_bytes(run_freed, total_sz, sizeof total_sz);

    lock_svc(s);
    bool cancelled = s->cancel_flag;
    if (!dry_run) {
        s->session_freed_bytes += run_freed;
        s->session_deleted_files += run_deleted;
        s->session_skipped_files += run_skipped;
    }
    s->sys_drive = drive;
    s->active_target_name[0] = '\0';
    s->generation++;

    cleaner_event ev;
    memset(&ev, 0, sizeof ev);
    ev.is_dry_run = dry_run;
    ev.cancelled = cancelled;
    ev.had_errors = had_errors;
    ev.freed_bytes = run_freed;
    ev.deleted_files = run_deleted;
    ev.skipped_files = run_skipped;
    if (cancelled) {
        snprintf(ev.summary, sizeof ev.summary, "Cleanup cancelled (%s freed before stop).", total_sz);
    } else if (dry_run) {
        snprintf(ev.summary, sizeof ev.summary,
                 "Dry run: %s across %llu files would be cleaned.",
                 total_sz, (unsigned long long)run_deleted);
    } else {
        snprintf(ev.summary, sizeof ev.summary,
                 "Cleaned %s (%llu files removed%s).",
                 total_sz, (unsigned long long)run_deleted,
                 run_skipped > 0 ? ", some locked files skipped" : "");
    }
    event_push_locked(s, &ev);
    unlock_svc(s);

    output_printf(s, "\x1b[36m==> %s\x1b[0m\n\n", ev.summary);
    app_log_info("Cleaner: %s", ev.summary);
    if (!dry_run) {
        winkit_history_record("Cleaner", "cleaner",
                              "Disk Cleanup",
                              ev.summary,
                              "Temporary files and caches are recreated automatically by apps.",
                              !cancelled && !had_errors);
    }
}

static DWORD WINAPI cleaner_worker_thread(LPVOID param) {
    cleaner_service *s = param;
    for (;;) {
        WaitForSingleObject(s->ev_work, INFINITE);

        for (;;) {
            lock_svc(s);
            if (s->shutdown) {
                unlock_svc(s);
                return 0;
            }

            if (s->clean_requested) {
                bool mask[CLEANER_MAX_TARGETS];
                memcpy(mask, s->clean_mask, sizeof mask);
                bool dry_run = s->clean_dry_run;
                bool skip_recent = s->clean_skip_recent;
                s->clean_requested = false;
                s->clean_busy = true;
                s->cancel_flag = false;
                unlock_svc(s);

                execute_clean(s, mask, dry_run, skip_recent);

                lock_svc(s);
                s->clean_busy = false;
                s->cancel_flag = false;
                unlock_svc(s);
                continue;
            }

            if (s->scan_requested) {
                bool skip_recent = s->scan_skip_recent;
                s->scan_requested = false;
                s->scan_busy = true;
                s->cancel_flag = false;
                unlock_svc(s);

                execute_scan(s, skip_recent);

                lock_svc(s);
                s->scan_busy = false;
                s->cancel_flag = false;
                unlock_svc(s);
                continue;
            }

            unlock_svc(s);
            break;
        }
    }
}

/* ---------------- Public API ---------------- */

cleaner_service *cleaner_service_create(void) {
    cleaner_service *s = calloc(1, sizeof *s);
    if (!s) return NULL;

    InitializeCriticalSection(&s->mu);
    s->is_admin = app_is_process_elevated();
    s->target_count = cleaner_build_default_targets(s->targets, CLEANER_MAX_TARGETS);
    query_system_drive(&s->sys_drive);
    s->generation = 1;

    s->ev_work = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!s->ev_work) {
        DeleteCriticalSection(&s->mu);
        free(s);
        return NULL;
    }

    s->th_worker = CreateThread(NULL, 0, cleaner_worker_thread, s, 0, NULL);
    if (!s->th_worker) {
        CloseHandle(s->ev_work);
        DeleteCriticalSection(&s->mu);
        free(s);
        return NULL;
    }
    return s;
}

void cleaner_service_destroy(cleaner_service *svc) {
    if (!svc) return;
    lock_svc(svc);
    svc->shutdown = true;
    svc->cancel_flag = true;
    HANDLE proc = svc->active_proc;
    unlock_svc(svc);

    if (proc) TerminateProcess(proc, 1);
    SetEvent(svc->ev_work);
    if (svc->th_worker) {
        WaitForSingleObject(svc->th_worker, 5000);
        CloseHandle(svc->th_worker);
    }
    if (svc->ev_work) CloseHandle(svc->ev_work);
    DeleteCriticalSection(&svc->mu);
    free(svc);
}

void cleaner_service_request_scan(cleaner_service *svc, bool skip_recent_24h) {
    if (!svc) return;
    lock_svc(svc);
    svc->scan_skip_recent = skip_recent_24h;
    svc->scan_requested = true;
    unlock_svc(svc);
    SetEvent(svc->ev_work);
}

bool cleaner_service_request_clean(cleaner_service *svc, const bool *selected_mask,
                                   size_t mask_count, bool dry_run, bool skip_recent_24h) {
    if (!svc || !selected_mask || mask_count == 0) return false;
    lock_svc(svc);
    if (svc->clean_busy || svc->clean_requested) {
        unlock_svc(svc);
        return false;
    }
    memset(svc->clean_mask, 0, sizeof svc->clean_mask);
    size_t n = mask_count < svc->target_count ? mask_count : svc->target_count;
    size_t any = 0;
    for (size_t i = 0; i < n; ++i) {
        svc->clean_mask[i] = selected_mask[i];
        if (selected_mask[i]) any++;
    }
    if (any == 0) {
        unlock_svc(svc);
        return false;
    }
    svc->clean_dry_run = dry_run;
    svc->clean_skip_recent = skip_recent_24h;
    svc->clean_requested = true;
    unlock_svc(svc);
    SetEvent(svc->ev_work);
    return true;
}

void cleaner_service_cancel(cleaner_service *svc) {
    if (!svc) return;
    lock_svc(svc);
    svc->cancel_flag = true;
    HANDLE proc = svc->active_proc;
    unlock_svc(svc);
    if (proc) TerminateProcess(proc, 1);
}

void cleaner_service_get_status(cleaner_service *svc, cleaner_service_status *out) {
    if (!svc || !out) return;
    memset(out, 0, sizeof *out);
    lock_svc(svc);
    out->is_admin = svc->is_admin;
    out->scan_busy = svc->scan_busy || svc->scan_requested;
    out->scan_loaded = svc->scan_loaded;
    out->clean_busy = svc->clean_busy || svc->clean_requested;
    out->clean_dry_run = svc->clean_dry_run;
    out->cancel_requested = svc->cancel_flag;
    out->generation = svc->generation;
    out->target_count = svc->target_count;
    for (size_t i = 0; i < svc->target_count; ++i) {
        out->total_reclaimable_bytes += svc->targets[i].reclaimable_bytes;
        out->total_files += svc->targets[i].file_count;
    }
    out->session_freed_bytes = svc->session_freed_bytes;
    out->session_deleted_files = svc->session_deleted_files;
    out->session_skipped_files = svc->session_skipped_files;
    snprintf(out->active_target_name, sizeof out->active_target_name, "%s", svc->active_target_name);
    out->clean_done_count = svc->clean_done_count;
    out->clean_total_count = svc->clean_total_count;
    out->sys_drive = svc->sys_drive;
    out->has_pending_output = svc->output_len > 0;
    unlock_svc(svc);
}

bool cleaner_service_is_busy(cleaner_service *svc) {
    if (!svc) return false;
    lock_svc(svc);
    bool busy = svc->scan_busy || svc->scan_requested ||
                svc->clean_busy || svc->clean_requested ||
                svc->output_len > 0 || svc->event_count > 0;
    unlock_svc(svc);
    return busy;
}

size_t cleaner_service_copy_targets(cleaner_service *svc, cleaner_target *out, size_t cap) {
    if (!svc || !out || cap == 0) return 0;
    lock_svc(svc);
    size_t n = svc->target_count < cap ? svc->target_count : cap;
    memcpy(out, svc->targets, n * sizeof(cleaner_target));
    unlock_svc(svc);
    return n;
}

size_t cleaner_service_drain_output(cleaner_service *svc, char *out, size_t cap) {
    if (!svc || !out || cap == 0) return 0;
    lock_svc(svc);
    size_t n = svc->output_len < cap ? svc->output_len : cap;
    if (n > 0) {
        size_t first = CLN_OUTPUT_RING_CAP - svc->output_head;
        if (first > n) first = n;
        memcpy(out, svc->output_buf + svc->output_head, first);
        if (n > first) {
            memcpy(out + first, svc->output_buf, n - first);
        }
        svc->output_head = (svc->output_head + n) % CLN_OUTPUT_RING_CAP;
        svc->output_len -= n;
    }
    unlock_svc(svc);
    return n;
}

bool cleaner_service_pop_event(cleaner_service *svc, cleaner_event *out) {
    if (!svc || !out) return false;
    lock_svc(svc);
    if (svc->event_count == 0) {
        unlock_svc(svc);
        return false;
    }
    *out = svc->events[svc->event_head];
    svc->event_head = (svc->event_head + 1) % CLN_EVENT_CAP;
    svc->event_count--;
    unlock_svc(svc);
    return true;
}
